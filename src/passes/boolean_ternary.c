/* OC026 boolean-ternary (SPRINT-30 W2) -- a ternary whose two RESULT
 * branches are both boolean literals (`c ? true : false`,
 * `c ? false : true`). ESLint's no-unneeded-ternary, Sonar S1940: the
 * ternary spells out a conversion the condition already is -- the
 * expression IS the condition (or its negation), a parse fact from the
 * two branch kinds.
 *
 * The dedicated ternary kinds of the row (the `ternaries` column; go,
 * rust, ruby, kotlin and scala express the ternary as an if-expression
 * -- the documented table absence). The branch ladder handles the
 * grammar facts: consequence/alternative (c, cpp, the js family, java,
 * php, c-sharp), if_true/if_false (swift), and the field-less python
 * source order [consequence, condition, alternative]. Both branches
 * are paren-unwrapped before the boolean-kind check, and the fire
 * precondition is BOTH branches boolean -- `c ? 1 : 0` never fires
 * (the C pointer/bitmap idiom).
 *
 * The if-statement shape is OC027's business (the condition side);
 * this rule reads only the branches, so no construct double-fires. */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

static int visit_booltern(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                          void *ud) {
    (void)ud;
    if (!syn_kind_in(oc_syn_kind(n), L->ternaries))
        return 1;
    oc_syn_node t, f;
    if (!syn_tern_branches(n, &t, &f))
        return 1;
    t = syn_unwrap_parens(t);
    f = syn_unwrap_parens(f);
    if (!syn_kind_in(oc_syn_kind(t), L->bools) || !syn_kind_in(oc_syn_kind(f), L->bools))
        return 1;
    char *tt = syn_norm_text(t, ctx);
    char *ft = tt ? syn_norm_text(f, ctx) : NULL;
    if (!tt || !ft)
        return 1;
    char *msg = oc_arena_sprintf(ctx->arena,
                                 "The ternary returns boolean literals ('%s : %s'): "
                                 "the expression IS the condition (or its negation)",
                                 tt, ft);
    if (!msg)
        return 0;
    if (!syn_finding(ctx, st, "OC026", "boolean-ternary", n, NULL, msg))
        return 0;
    return 1;
}

static oc_code run_bool_ternary(const oc_pass_ctx *ctx, oc_status *st) {
    return syn_run_shape(ctx, st, ctx->pack ? ctx->pack->grammar : NULL, visit_booltern, NULL);
}

const oc_pass oc_pass_bool_ternary = {
    "OC026",
    "boolean-ternary",
    OC_SEV_WARN,
    "a ternary returns boolean literals on both branches (the "
    "expression is the condition; ESLint no-unneeded-ternary; "
    "1/0 branches stay out)",
    run_bool_ternary,
};
