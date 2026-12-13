/* OC031 identical-branches (SPRINT-30 W3) -- an if whose then and else
 * branches carry identical normalized body text. Sonar S1871: two
 * branches with the same implementation make the condition look like
 * it selects -- but it does not, which usually marks a copy-paste of
 * one branch and an unedited twin.
 *
 * The branch read is field-driven where the grammar names fields
 * (consequence/alternative on c, cpp, the js family, go, java, python,
 * ruby's conditional, php's body, rust, scala; swift's if_statement
 * names only condition -- its branch read would be positional, which
 * is guess-adjacent, so swift stays out of this rule this wave, the
 * documented absence). The else branch unwraps one level: c's
 * else_clause holds the container, python's else_clause holds the
 * body field, an else-if CHAIN link (elif_clause / an alternative that
 * is itself an if) is not a branch fact and never fires -- the chain
 * duplicate-condition fact is OC016's.
 *
 * The comparison is the container's own text, whitespace-trimmed, one
 * outer paren pair stripped (the same normalization every shape rule
 * uses). One finding per if, anchored at the if. */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

/* The branch CONTAINER of an if node: the consequence (php: body)
 * field's node. The invalid node when the grammar names no fields. */
static oc_syn_node then_container(oc_syn_node n) {
    oc_syn_node t = syn_child_field(n, "consequence");
    if (oc_syn_is_null(t))
        t = syn_child_field(n, "body");
    return t;
}

/* The else CONTAINER: the alternative field unwrapped one level -- an
 * else_clause holds the container as its own child (a container-kind
 * child or the first statement), an elif/if link is not a branch. */
static oc_syn_node else_container(const syn_lang *L, oc_syn_node alt) {
    if (oc_syn_is_null(alt))
        return alt;
    const char *k = oc_syn_kind(alt);
    if (syn_kind_in(k, L->elifs) || syn_kind_in(k, L->ifs))
        return oc_syn_node_invalid(); /* the else-if chain: OC016's fact */
    if (strcmp(k, "else_clause") == 0) {
        uint32_t cnt = oc_syn_children(alt);
        for (uint32_t i = 0; i < cnt; i++) {
            oc_syn_node c = oc_syn_child(alt, i);
            if (syn_kind_in(oc_syn_kind(c), L->bodies))
                return c;
        }
        return oc_syn_children(alt) ? oc_syn_child(alt, 0) : oc_syn_node_invalid();
    }
    return alt; /* java/c-sharp: the alternative IS the container */
}

static int visit_identical_branches(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                    oc_syn_node n, void *ud) {
    (void)ud;
    if (!syn_kind_in(oc_syn_kind(n), L->ifs))
        return 1;
    oc_syn_node t = then_container(n);
    oc_syn_node e = else_container(L, syn_child_field(n, "alternative"));
    if (oc_syn_is_null(t) || oc_syn_is_null(e))
        return 1;
    char *tt = syn_norm_text(t, ctx);
    char *et = tt ? syn_norm_text(e, ctx) : NULL;
    if (!tt || !et || strlen(tt) == 0 || strcmp(tt, et) != 0)
        return 1;
    char *msg = oc_arena_sprintf(ctx->arena,
                                 "The if and else branches are identical "
                                 "(%zu characters): the condition selects nothing",
                                 strlen(tt));
    if (!msg)
        return 0;
    if (!syn_finding(ctx, st, "OC031", "identical-branches", n, NULL, msg))
        return 0;
    return 1;
}

static oc_code run_identical_branches(const oc_pass_ctx *ctx, oc_status *st) {
    return syn_run_shape(ctx, st, ctx->pack ? ctx->pack->grammar : NULL, visit_identical_branches,
                         NULL);
}

const oc_pass oc_pass_identical_branches = {
    "OC031",
    "identical-branches",
    OC_SEV_WARN,
    "an if and its else branch carry identical body text (the "
    "condition selects nothing; Sonar S1871; the else-if chain is "
    "OC016's fact)",
    run_identical_branches,
};
