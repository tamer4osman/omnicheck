/* OC027 literal-condition (SPRINT-30 W2) -- an if (or elif) condition
 * that is a BARE literal (`if (1)`, `if (true)`, `if (0)`, `if ("x")`):
 * the branch is decided at parse time, so the untaken side is dead as
 * written. Sonar S2529 (conditions should not unconditionally evaluate
 * to true/false), cppcheck's sameCondition family. The fact is the
 * condition node's kind being a literal kind of the grammar row.
 *
 * Boundaries that keep the rule free of idioms:
 *   - while/do/for conditions NEVER fire: `while (true)` is the event-
 *     loop idiom and `do {...} while (0)` is THE C macro discipline;
 *   - ternaries never fire (macro parameter spelling);
 *   - every parenthesized wrapper is stripped (the if's own parens and
 *     any extra pairs are syntax -- the literal sits underneath).
 * Only the if-chain constructs of the row (ifs + elifs) are scanned. */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

static int visit_litcond(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                         void *ud) {
    (void)ud;
    const char *k = oc_syn_kind(n);
    if (!syn_kind_in(k, L->ifs) && !syn_kind_in(k, L->elifs))
        return 1;
    oc_syn_node cond = syn_cond_node(L, n);
    if (oc_syn_is_null(cond) || !syn_kind_in(oc_syn_kind(cond), L->literals))
        return 1;
    char *text = syn_norm_text(cond, ctx);
    char *msg = text ? oc_arena_sprintf(ctx->arena,
                                        "The if-condition is the bare literal '%s': "
                                        "the branch is decided at parse time",
                                        text)
                     : NULL;
    if (!msg)
        return 0;
    if (!syn_finding(ctx, st, "OC027", "literal-condition", n, NULL, msg))
        return 0;
    return 1;
}

static oc_code run_literal_condition(const oc_pass_ctx *ctx, oc_status *st) {
    return syn_run_shape(ctx, st, ctx->pack ? ctx->pack->grammar : NULL, visit_litcond, NULL);
}

const oc_pass oc_pass_literal_condition = {
    "OC027",
    "literal-condition",
    OC_SEV_WARN,
    "an if/elif condition is a bare literal (the branch is decided at "
    "parse time; Sonar S2529; the while(true) and do-while(0) idioms "
    "never fire)",
    run_literal_condition,
};
