/* OC025 identical-operands (SPRINT-30 W2, narrowed by the wave's own
 * survey) -- a RELATIONAL or LOGICAL operator whose two operands carry
 * identical normalized text (`x < x`, `x >= x`, `x && x`). cppcheck's
 * sameExpressionOnBothSides, clang-tidy's misc-redundant-expression,
 * Sonar S1764: the expression is constant AS WRITTEN, which is a parse
 * fact -- usually the copy-paste or leftover rename the two operands
 * hide.
 *
 * The equality spellings (==, !=) are EXCLUDED: OC015 self-reference
 * (SPRINT-27) already owns the identical-operand equality fact, with
 * its documented NaN boundary (`x != x`); firing here too would put
 * two findings on one construct. Arithmetic operators never fire
 * (doubling is meaningful: `x + x`). Chained python comparisons carry
 * a multi-operator span and never match the op set. */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

static const char *const OC025_OPS[] = {"<", "<=", ">", ">=", "&&", "||"};

static int visit_identical(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                           void *ud) {
    (void)ud;
    if (!syn_kind_in(oc_syn_kind(n), L->binops))
        return 1;
    char op[9];
    if (!syn_bin_op(n, ctx, op, sizeof(op)) ||
        !syn_op_in(op, OC025_OPS, sizeof(OC025_OPS) / sizeof(OC025_OPS[0])))
        return 1;
    oc_syn_node l, r;
    if (!syn_bin_operands(n, &l, &r))
        return 1;
    char *lt = syn_norm_text(l, ctx);
    char *rt = lt ? syn_norm_text(r, ctx) : NULL;
    if (!lt || !rt || strcmp(lt, rt) != 0)
        return 1;
    char *msg = oc_arena_sprintf(ctx->arena,
                                 "Identical operands around '%s': the expression "
                                 "is constant as written",
                                 op);
    if (!msg)
        return 0;
    if (!syn_finding(ctx, st, "OC025", "identical-operands", n, NULL, msg))
        return 0;
    return 1;
}

static oc_code run_identical_operands(const oc_pass_ctx *ctx, oc_status *st) {
    return syn_run_shape(ctx, st, ctx->pack ? ctx->pack->grammar : NULL, visit_identical, NULL);
}

const oc_pass oc_pass_identical_operands = {
    "OC025",
    "identical-operands",
    OC_SEV_WARN,
    "a comparison/logical operator carries identical operands (the "
    "expression is constant as written; cppcheck sameExpressionOnBothSides)",
    run_identical_operands,
};
