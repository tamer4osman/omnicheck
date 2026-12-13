/* OC037 proven-null-dereference (SPRINT-31 W2) -- a local's LAST plain
 * write in the straight-line walk is the null fact, and a later
 * member/subscript/deref shape reads it with nothing in between that
 * voids the proof. The Infer null-deref family, cppcheck's
 * nullPointer. The state machine (syn_flow) shows every transition:
 * the write, the reads (which never change the value -- the proof
 * survives them), the voiding writes (any other assignment, compound
 * assignment, `&addr`, `++/--`), and the deref itself.
 *
 * The null fact is the grammar's null-literal kind; the C family
 * additionally accepts the NULL/nullptr identifier spellings (ISO C
 * 7.19: NULL is the implementation's null pointer constant -- the
 * same treatment cppcheck and Infer give it). The deref gates are
 * per grammar: the C family fires on `->` and `*` only (a '.' on a
 * null pointer does not compile, so the tree never proves it), and
 * the js optional chain is null-safe by design. rust has no null
 * fact (Option/None); kotlin/swift carry the null/nil literal as an
 * UNNAMED token (no named anchor) -- the documented absences. */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

/* The deref callback: the receiver's last write is provably null. */
static int flow_on_deref(const oc_pass_ctx *ctx, oc_status *st, oc_syn_node member,
                         oc_syn_node recv, void *ud) {
    (void)ud;
    char name[SYN_FLOW_NAME_CAP];
    if (!syn_text_bounded(recv, ctx, name, sizeof(name)))
        return 1;
    char *msg = oc_arena_sprintf(ctx->arena,
                                 "'%s' is provably null here (its last write in this "
                                 "scope is the null literal)",
                                 name);
    if (!msg)
        return 0;
    if (!syn_finding(ctx, st, "OC037", "proven-null-deref", member, NULL, msg))
        return 0;
    return 1;
}

static oc_code run_proven_null(const oc_pass_ctx *ctx, oc_status *st) {

    if (!ctx->syn || !ctx->pack)
        return OC_OK;
    const syn_lang *L = syn_lang_for(ctx->pack->grammar);
    if (!L || !L->nulls[0])
        return OC_OK; /* no null fact in this grammar: the documented absence */
    syn_flow_ud ud;
    memset(&ud, 0, sizeof(ud));
    ud.flow.on_deref = flow_on_deref;
    return syn_flow_run(ctx, st, &ud);
}

const oc_pass oc_pass_proven_null = {
    "OC037",
    "proven-null-deref",
    OC_SEV_WARN,
    "a dereference of a local whose last straight-line write is the null "
    "fact (the Infer null-deref family; the proof survives reads and dies "
    "on any other write)",
    run_proven_null,
};
