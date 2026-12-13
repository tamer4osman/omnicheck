/* OC015 self-reference (SPRINT-27 W2) -- a plain self-assignment
 * (`x = x`, normalized operand text) and a self-equality comparison
 * (`x == x`, always true, pointless). `x != x` is EXCLUDED -- the C
 * NaN idiom (comparing a value against itself to detect a
 * not-a-number) is the documented boundary, exactly as the spec
 * fixes it.
 *
 * The operator is read from the source text BETWEEN the first two
 * named children (every infix grammar keeps the operator adjacent;
 * anonymous tokens are invisible to the named walk). Only the plain
 * `=` (and go's `:=`) fires on assignments -- compound forms (`+=`)
 * are different intents, not self-references. The operand
 * normalization trims whitespace and strips ONE matching outer paren
 * pair (`x = (x)` fires; nested parens stay distinct). */
#include "passes.h"

#include <stdio.h>
#include <string.h>

#include "syn_util.h"

/* The shared emit: one self-reference finding for identical operand
 * texts. Returns 0 on OOM. */
static int emit_self(const oc_pass_ctx *ctx, oc_status *st, oc_syn_node n, const char *la,
                     const char *op, int is_assign) {
    char *msg = oc_arena_sprintf(ctx->arena, "'%s' %s (operator '%s'): %s", la,
                                 is_assign ? "is assigned to itself" : "is compared to itself", op,
                                 is_assign ? "the self-assignment changes nothing"
                                           : "the self-comparison is always true");
    if (!msg)
        return 0;
    return syn_finding(ctx, st, "OC015", "self-reference", n, la, msg);
}

/* One assignment node: 0 OOM, 1 continue. */
static int scan_assign(const oc_pass_ctx *ctx, oc_status *st, oc_syn_node n) {
    char op[9];
    if (syn_infix_op(n, ctx, op, sizeof(op)) == 0 ||
        (strcmp(op, "=") != 0 && strcmp(op, ":=") != 0))
        return 1;
    oc_syn_node a = oc_syn_child(n, 0), b = oc_syn_child(n, 1);
    char *la = syn_norm_text(a, ctx), *lb = syn_norm_text(b, ctx);
    if (!la || !lb || strcmp(la, lb) != 0)
        return 1;
    return emit_self(ctx, st, n, la, op, 1);
}

/* One equality node: 0 OOM, 1 continue. */
static int scan_eq(const oc_pass_ctx *ctx, oc_status *st, oc_syn_node n) {
    char op[9];
    if (syn_infix_op(n, ctx, op, sizeof(op)) == 0 ||
        (strcmp(op, "==") != 0 && strcmp(op, "===") != 0))
        return 1;
    oc_syn_node a = oc_syn_child(n, 0), b = oc_syn_child(n, 1);
    char *la = syn_norm_text(a, ctx), *lb = syn_norm_text(b, ctx);
    if (!la || !lb || strcmp(la, lb) != 0)
        return 1;
    return emit_self(ctx, st, n, la, op, 0);
}

static int visit_self(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                      void *ud) {
    (void)ud;
    const char *k = oc_syn_kind(n);
    if (syn_kind_in(k, L->assigns))
        return scan_assign(ctx, st, n);
    if (syn_kind_in(k, L->eqs))
        return scan_eq(ctx, st, n);
    return 1;
}

static oc_code run_self_reference(const oc_pass_ctx *ctx, oc_status *st) {
    return syn_run_shape(ctx, st, ctx->pack ? ctx->pack->grammar : NULL, visit_self, NULL);
}

const oc_pass oc_pass_self_reference = {
    "OC015",
    "self-reference",
    OC_SEV_WARN,
    "self-assignment (x = x) or self-equality (x == x); the x != x NaN "
    "idiom is the documented boundary",
    run_self_reference,
};
