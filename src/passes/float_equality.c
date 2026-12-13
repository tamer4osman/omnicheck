/* OC029 float-equality (SPRINT-30 W2) -- an equality comparison whose
 * one side is a float literal (`d == 1.5`, `s != 0.0`). Sonar S1244
 * (floating point numbers should not be tested for equality): binary
 * floating point rounds, so the literal usually names a value the type
 * cannot hold exactly -- the comparison is a latent mismatch. The FACT
 * is the literal's shape (kind + text), not a guess about intent.
 *
 * The float side rides the double gate: the operand's kind must be the
 * row's float kind AND its text must classify as a float ('.', a
 * hex-float p exponent, a decimal exponent, or an f/F suffix after a
 * digit). The shared number kinds (c/cpp's number_literal, the js
 * family's number) hold integers too -- `x == 100` never fires because
 * the integer text classifies as int. Only `==`/`!=` fire; the
 * relational forms (`<`, `>=`) are legitimate range checks. */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

static int visit_floateq(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                         void *ud) {
    (void)ud;
    if (!syn_kind_in(oc_syn_kind(n), L->binops))
        return 1;
    char op[9];
    if (!syn_bin_op(n, ctx, op, sizeof(op)))
        return 1;
    if (strcmp(op, "==") != 0 && strcmp(op, "!=") != 0)
        return 1;
    oc_syn_node l, r;
    if (!syn_bin_operands(n, &l, &r))
        return 1;
    int lf = syn_is_float_operand(l, L, ctx);
    int rf = lf ? 0 : syn_is_float_operand(r, L, ctx);
    if (!lf && !rf)
        return 1;
    char *ft = syn_norm_text(lf ? l : r, ctx);
    char *msg = ft ? oc_arena_sprintf(ctx->arena,
                                      "Equality comparison against the float literal "
                                      "'%s': binary floating point rounds, test a "
                                      "range instead",
                                      ft)
                   : NULL;
    if (!msg)
        return 0;
    if (!syn_finding(ctx, st, "OC029", "float-equality", n, NULL, msg))
        return 0;
    return 1;
}

static oc_code run_float_equality(const oc_pass_ctx *ctx, oc_status *st) {
    return syn_run_shape(ctx, st, ctx->pack ? ctx->pack->grammar : NULL, visit_floateq, NULL);
}

const oc_pass oc_pass_float_equality = {
    "OC029",
    "float-equality",
    OC_SEV_WARN,
    "an equality test against a float literal (binary floating point "
    "rounds; Sonar S1244; integers never fire)",
    run_float_equality,
};
