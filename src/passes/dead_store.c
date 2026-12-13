/* OC038 dead-store (SPRINT-31 W2) -- a plain-assignment write (or a
 * declaration initializer) that a later plain-assignment write
 * overwrites with ZERO reads in between. Sonar S1854, clang's
 * dead-store family. The state machine (syn_flow) proves the claim:
 * the walk shows the read never happened -- every identifier
 * occurrence in between would have cleared the written-unread state,
 * and the compound shapes (`x += 1`, `&x`, `x++`) read too.
 *
 * The v1 scope is the overwrite core: the end-of-scope variant (a
 * final write never read) needs the scope-exit contract and stays
 * deferred, never guessed. Writes whose target is not a plain
 * identifier (`p->f = 1`, `a[i] = 2`) are walks, not writes. A
 * shadowing redeclaration in an inner block is a DIFFERENT variable
 * (the block frames pop on exit); a redeclaration at the same depth
 * is the same variable (the overwrite applies). */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

/* The dead-write callback: the earlier anchor was overwritten unread. */
static int flow_on_dead(const oc_pass_ctx *ctx, oc_status *st, oc_syn_node anchor, void *ud) {
    (void)ud;
    char name[SYN_FLOW_NAME_CAP];
    if (!syn_text_bounded(anchor, ctx, name, sizeof(name)))
        return 1;
    char *msg = oc_arena_sprintf(ctx->arena,
                                 "The value stored to '%s' here is overwritten "
                                 "before any read",
                                 name);
    if (!msg)
        return 0;
    /* the symbol rides the arena (the finding outlives this stack
     * frame; the W2 dogfood caught the dangling stack buffer) */
    char *sym = oc_arena_sprintf(ctx->arena, "%s", name);
    if (!sym)
        return 0;
    if (!syn_finding(ctx, st, "OC038", "dead-store", anchor, sym, msg))
        return 0;
    return 1;
}

static oc_code run_dead_store(const oc_pass_ctx *ctx, oc_status *st) {
    if (!ctx->syn || !ctx->pack)
        return OC_OK;
    const syn_lang *L = syn_lang_for(ctx->pack->grammar);
    if (!L)
        return OC_OK;
    syn_flow_ud ud;
    memset(&ud, 0, sizeof(ud));
    ud.flow.on_dead = flow_on_dead;
    return syn_flow_run(ctx, st, &ud);
}

const oc_pass oc_pass_dead_store = {
    "OC038",
    "dead-store",
    OC_SEV_WARN,
    "a stored value overwritten before any read (Sonar S1854; the "
    "straight-line proof; the end-of-scope variant stays deferred)",
    run_dead_store,
};
