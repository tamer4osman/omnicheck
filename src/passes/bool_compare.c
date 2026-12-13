/* OC028 boolean-literal-comparison (SPRINT-30 W2) -- a comparison whose
 * one side is the boolean literal `true`/`false` (`x == true`,
 * `x != false`, `===`/`!==` included). Sonar S1125, ESLint's
 * no-boolean-literal-comparisons: the literal side decides nothing the
 * expression does not already decide -- `x == true` IS `x`.
 *
 * Boundaries:
 *   - identical normalized operands (`true == true`) stay silent: that
 *     fact is OC025's (identical-operands), one finding per defect
 *     class;
 *   - `0`/`1` never fire (the C pointer/bitmap idiom);
 *   - the boolean spellings come from the row's bools column (the
 *     grammar's own literal kinds: c's true/false nodes, php's boolean,
 *     rust/kotlin/swift/scala's boolean_literal).
 */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

static const char *const OC028_OPS[] = {"==", "!=", "===", "!=="};

static int visit_boolcmp(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                         void *ud) {
    (void)ud;
    if (!syn_kind_in(oc_syn_kind(n), L->binops))
        return 1;
    char op[9];
    if (!syn_bin_op(n, ctx, op, sizeof(op)))
        return 1;
    if (!syn_op_in(op, OC028_OPS, sizeof(OC028_OPS) / sizeof(OC028_OPS[0])))
        return 1;
    oc_syn_node l, r;
    if (!syn_bin_operands(n, &l, &r))
        return 1;
    int lb = syn_kind_in(oc_syn_kind(l), L->bools);
    int rb = syn_kind_in(oc_syn_kind(r), L->bools);
    if (!lb && !rb)
        return 1;
    char *lt = syn_norm_text(l, ctx);
    char *rt = lt ? syn_norm_text(r, ctx) : NULL;
    if (!lt || !rt)
        return 1;
    if (strcmp(lt, rt) == 0)
        return 1; /* the identical-operand fact is OC025's */
    char *msg = oc_arena_sprintf(ctx->arena,
                                 "Comparison against the boolean literal on the %s side "
                                 "('%s %s %s'): the literal decides nothing",
                                 lb ? "left" : "right", lt, op, rt);
    if (!msg)
        return 0;
    if (!syn_finding(ctx, st, "OC028", "boolean-literal-comparison", n, NULL, msg))
        return 0;
    return 1;
}

static oc_code run_bool_compare(const oc_pass_ctx *ctx, oc_status *st) {
    return syn_run_shape(ctx, st, ctx->pack ? ctx->pack->grammar : NULL, visit_boolcmp, NULL);
}

const oc_pass oc_pass_bool_compare = {
    "OC028",
    "boolean-literal-comparison",
    OC_SEV_WARN,
    "a comparison tests against the true/false literal (the literal "
    "side decides nothing; Sonar S1125; 0/1 and the identical-operand "
    "case stay out)",
    run_bool_compare,
};
