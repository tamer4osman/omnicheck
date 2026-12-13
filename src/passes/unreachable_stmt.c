/* OC014 unreachable-statement (SPRINT-27 W2) -- a statement in a block
 * follows a terminator (return/break/continue/throw/panic/exit) in
 * the SAME block. The per-language tables (syn_tables.h, verified
 * against the vendored node-types.json) name the sequence containers,
 * the terminator kinds, and the jump-target labels.
 *
 * One terminator flags every subsequent sequence member of its block
 * (all of it is dead); the flag never crosses a block boundary, so a
 * `return` inside an if-body says nothing about the sibling statement
 * after the if. A jump-target label resets the flag -- everything
 * after `fail:` / `case X:` is reachable AGAIN (the C semantics; the
 * W2 gate caught the tail statements after a fail label firing as
 * dead). Files whose parse carried ERROR/MISSING nodes carry no tree
 * (the syn contract) -- recovered shapes are never analyzed. */
#include "passes.h"

#include <stdio.h>
#include <string.h>

#include "syn_util.h"

/* One block-sequence scan: flag every non-label member after the
 * first terminator. Returns 0 on OOM. */
static int scan_sequence(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                         oc_syn_node block) {
    int seen_term = 0;
    uint32_t cnt = oc_syn_children(block);
    for (uint32_t i = 0; i < cnt; i++) {
        oc_syn_node c = oc_syn_child(block, i);
        const char *k = oc_syn_kind(c);
        if (syn_kind_in(k, L->terms)) {
            seen_term = 1;
            continue;
        }
        if (syn_kind_in(k, L->labels)) {
            seen_term = 0; /* a jump target makes the tail reachable again */
            continue;
        }
        if (syn_is_comment(k))
            continue; /* comments are named sequence members, not statements */
        if (!seen_term)
            continue;
        char *msg = oc_arena_sprintf(
            ctx->arena, "Statement is unreachable: it follows a terminator in the same block");
        if (!msg)
            return 0;
        if (!syn_finding(ctx, st, "OC014", "unreachable-statement", c, NULL, msg))
            return 0;
    }
    return 1;
}

static int visit_unreachable(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                             oc_syn_node n, void *ud) {
    (void)ud;
    if (!syn_kind_in(oc_syn_kind(n), L->blocks))
        return 1;
    return scan_sequence(ctx, st, L, n);
}

static oc_code run_unreachable_stmt(const oc_pass_ctx *ctx, oc_status *st) {
    return syn_run_shape(ctx, st, ctx->pack ? ctx->pack->grammar : NULL, visit_unreachable, NULL);
}

const oc_pass oc_pass_unreachable_stmt = {
    "OC014",
    "unreachable-statement",
    OC_SEV_WARN,
    "a statement follows a terminator (return/break/continue/throw/"
    "panic/exit) in the same block; jump-target labels restart reachability",
    run_unreachable_stmt,
};
