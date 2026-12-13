/* OC017 unparenthesized-assignment-condition (SPRINT-27 W2) -- an
 * if/while condition contains a plain assignment node NOT wrapped in
 * parentheses. The gcc -Wparentheses discipline: a parenthesized
 * assignment is the DECLARED intent and never fires
 * (`if ((x = f()) != y)` is clean); the bare form
 * (`if (x = f()) ...`) is the classic typo for `==`.
 *
 * The wrapper discipline: the condition's OWN wrapper (the c-family
 * parenthesized_expression of the condition field, or the cpp
 * condition_clause) is syntax, not intent -- exactly one layer is
 * stripped before the scan, so every parenthesized_expression BELOW
 * that layer protects an assignment. Nine packs (c, cpp, javascript,
 * typescript, tsx, go, java, php, c-sharp); python (the walrus is
 * intentional), ruby (idiomatic) and rust/kotlin/swift/scala (the
 * construct is a compile error) carry empty scan sets in the table.
 * Only the plain `=` fires (compound forms are different intents). */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

/* SPRINT-30 W4 dogfood: the repeated literals this file's gate named. */
static const char *const KIND_PARENTHESIZED_EXPRESSION = "parenthesized_expression";

/* 1 when the subtree of `n` contains a plain assignment not under a
 * parenthesized_expression (relative to `n` -- the caller has already
 * stripped the condition's own wrapper). */
static int bare_assign(oc_syn_node n, const syn_lang *L, const oc_pass_ctx *ctx, int under_paren) {
    if (oc_syn_is_null(n))
        return 0;
    const char *k = oc_syn_kind(n);
    if (!under_paren && syn_kind_in(k, L->assigns)) {
        char op[9];
        if (syn_infix_op(n, ctx, op, sizeof(op)) > 0 && strcmp(op, "=") == 0)
            return 1;
    }
    int deeper = under_paren || strcmp(k, KIND_PARENTHESIZED_EXPRESSION) == 0;
    uint32_t cnt = oc_syn_children(n);
    for (uint32_t i = 0; i < cnt; i++)
        if (bare_assign(oc_syn_child(n, i), L, ctx, deeper))
            return 1;
    return 0;
}

/* The condition expression of one if/while node, with its OWN wrapper
 * stripped (the if's parens are syntax, not intent). */
static oc_syn_node cond_expr(const syn_lang *L, oc_syn_node stmt) {
    oc_syn_node cond =
        L->cond_field ? syn_child_field(stmt, L->cond_field)
                      : (oc_syn_children(stmt) ? oc_syn_child(stmt, 0) : oc_syn_node_invalid());
    if (oc_syn_is_null(cond))
        return cond;
    const char *k = oc_syn_kind(cond);
    /* cpp: condition_clause { value } -- the clause is the if's own */
    if (strcmp(k, "condition_clause") == 0)
        return syn_child_field(cond, "value");
    /* c-family: the condition field IS the if's parenthesized
     * expression -- scan its children directly (one layer stripped) */
    if (strcmp(k, KIND_PARENTHESIZED_EXPRESSION) == 0)
        return cond; /* the scanner strips this layer via under_paren=0 below */
    return cond;
}

static int scan_cond(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node stmt) {
    oc_syn_node cond = cond_expr(L, stmt);
    if (oc_syn_is_null(cond))
        return 1;
    const char *k = oc_syn_kind(cond);
    /* strip the if's own wrapper before the protected-ancestor scan */
    int hit = 0;
    if (strcmp(k, KIND_PARENTHESIZED_EXPRESSION) == 0 || strcmp(k, "condition_clause") == 0) {
        uint32_t cnt = oc_syn_children(cond);
        for (uint32_t i = 0; i < cnt && !hit; i++)
            hit = bare_assign(oc_syn_child(cond, i), L, ctx, 0);
    } else {
        hit = bare_assign(cond, L, ctx, 0);
    }
    if (!hit)
        return 1;
    char *msg =
        oc_arena_sprintf(ctx->arena, "Condition contains an unparenthesized assignment "
                                     "(operator '='); parenthesize the assignment or use '=='");
    if (!msg)
        return 0;
    if (!syn_finding(ctx, st, "OC017", "unparenthesized-assignment-condition", cond, NULL, msg))
        return 0;
    return 1;
}

static int visit_unparen(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                         void *ud) {
    (void)ud;
    if (!syn_kind_in(oc_syn_kind(n), L->cond_scan))
        return 1;
    return scan_cond(ctx, st, L, n);
}

static oc_code run_unparen_assign_cond(const oc_pass_ctx *ctx, oc_status *st) {
    return syn_run_shape(ctx, st, ctx->pack ? ctx->pack->grammar : NULL, visit_unparen, NULL);
}

const oc_pass oc_pass_unparen_assign_cond = {
    "OC017",
    "unparenthesized-assignment-condition",
    OC_SEV_WARN,
    "an if/while condition holds an assignment not wrapped in "
    "parentheses (the gcc -Wparentheses discipline; nine packs)",
    run_unparen_assign_cond,
};
