/* OC040 assignment-in-call-argument (SPRINT-31 W3) -- a plain
 * assignment whose LHS is a plain identifier, nested anywhere inside
 * a call's argument subtree. MISRA C 2012 Rule 13.4, Sonar S1121: the
 * assignment's result is consumed by the call, the value the reader
 * sees at the call site is not the variable's value after it. The
 * fact is syntactic: the assignment node sits under the call's
 * argument-list child, and the operator text is the plain `=`.
 *
 * The documented absences: python's call arguments are the keyword
 * shape (a different node kind) and the walrus (intentional, the
 * OC017 boundary) -- the python row carries no calls; ruby's pack
 * disables the rule (the assignment-in-argument is the recorded ruby
 * local-assignment idiom, the pack decides). */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

static const char *const MSG_IN_ARG = "The assignment inside this call argument obscures the "
                                      "value the reader sees (MISRA C 2012 Rule 13.4)";

/* The recursive walk with the in-argument flag: a call's
 * argument-list children descend flagged, everything else descends
 * with the flag unchanged (nested calls stay inside the argument
 * context their parent carries). */
static int visit_arg_walk(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                          int in_arg, void *ud) {
    (void)ud;
    const char *k = oc_syn_kind(n);
    if (syn_is_comment(k))
        return 1;
    int flagged = in_arg;
    if (in_arg && syn_kind_in(k, L->assigns)) {
        char op[8];
        syn_assign_op(n, ctx, op, sizeof(op));
        oc_syn_node left = syn_child_field(n, "left");
        if (!oc_syn_is_null(left) && syn_kind_in(oc_syn_kind(left), L->idents) &&
            strcmp(op, "=") == 0) {
            char *msg = oc_arena_sprintf(ctx->arena, "%s", MSG_IN_ARG);
            if (!msg)
                return 0;
            if (!syn_finding(ctx, st, "OC040", "assignment-in-call-arg", n, NULL, msg))
                return 0;
        }
    }
    int call_here = syn_kind_in(k, L->calls);
    uint32_t cnt = oc_syn_children(n);
    for (uint32_t i = 0; i < cnt; i++) {
        oc_syn_node c = oc_syn_child(n, i);
        int child_flag = in_arg;
        if (call_here && syn_kind_in(oc_syn_kind(c), L->arglists))
            child_flag = 1;
        if (!visit_arg_walk(ctx, st, L, c, child_flag, ud))
            return 0;
    }
    (void)flagged;
    return 1;
}

static oc_code run_assign_in_arg(const oc_pass_ctx *ctx, oc_status *st) {
    if (!ctx->syn || !ctx->pack)
        return OC_OK;
    const syn_lang *L = syn_lang_for(ctx->pack->grammar);
    if (!L || !L->calls[0])
        return OC_OK; /* no call surface: the documented absence */
    /* ONE rooted walk: a syn_run_shape visit would re-walk the whole
     * subtree from every node (each ancestor would re-report every
     * argument fact under it) */
    if (!visit_arg_walk(ctx, st, L, oc_syn_root(ctx->syn), 0, NULL))
        return OC_ERR_ALLOC;
    oc_status_clear(st);
    return OC_OK;
}

const oc_pass oc_pass_assign_in_arg = {
    "OC040",
    "assignment-in-call-arg",
    OC_SEV_WARN,
    "a plain assignment nested in a call's argument subtree (MISRA C "
    "2012 Rule 13.4, Sonar S1121; the python kwarg/walrus shapes are "
    "the documented absence)",
    run_assign_in_arg,
};
