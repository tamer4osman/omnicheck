/* OC016 duplicate-condition (SPRINT-27 W2) -- an else-if chain that
 * repeats a syntactically identical condition text, or two case
 * labels with identical literal values in one switch.
 *
 * The chain walk (syn_tables.h): each link contributes its condition
 * text (the cond_field child; kotlin carries no field names, so the
 * FIRST named child answers); the next link is an own-condition
 * chain kind (elif/elsif/else_if_clause), or the else-channel child
 * unwrapped one level (else_clause { if ... }). Every condition equal
 * to an EARLIER condition of the SAME chain fires on the repeat.
 *
 * Case labels: the value is the case node's first named child (the
 * value expression; the label token is anonymous), compared pairwise
 * among siblings of one switch -- `case 1:` twice fires on the
 * second, never across nested switches (the DFS keeps levels apart). */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

/* The else-channel successor of `link` (the if behind an else), or
 * the invalid node. The own-condition elifs are NOT handled here --
 * scan_chain collects them from the link's children directly (the
 * python grammar keeps every elif as a SIBLING child of one
 * if_statement; the c-family nests them through else_clause). */
static oc_syn_node chain_else(const syn_lang *L, oc_syn_node link) {
    if (L->cond_field) {
        oc_syn_node alt = syn_child_field(link, "alternative");
        if (oc_syn_is_null(alt))
            return oc_syn_node_invalid(); /* no else: the chain ends */
        if (syn_kind_in(oc_syn_kind(alt), L->elifs))
            return oc_syn_node_invalid(); /* the children scan owns the elifs
                                             (python/php point `alternative`
                                             straight at the first elif) */
        if (syn_kind_in(oc_syn_kind(alt), L->ifs))
            return alt;
        uint32_t acnt = oc_syn_children(alt);
        for (uint32_t i = 0; i < acnt; i++) {
            oc_syn_node c = oc_syn_child(alt, i);
            if (syn_kind_in(oc_syn_kind(c), L->ifs) || syn_kind_in(oc_syn_kind(c), L->elifs))
                return c;
        }
        return oc_syn_node_invalid();
    }
    /* the field-less fallback (kotlin): the else branch is a bare
     * child of the if_expression (a braceless if-in-if is the
     * documented ambiguity) */
    uint32_t cnt = oc_syn_children(link);
    for (uint32_t i = 0; i < cnt; i++) {
        oc_syn_node c = oc_syn_child(link, i);
        if (syn_kind_in(oc_syn_kind(c), L->ifs))
            return c;
    }
    return oc_syn_node_invalid();
}

/* The condition text of one link, or NULL. */
static char *chain_cond_text(const syn_lang *L, const oc_pass_ctx *ctx, oc_syn_node link) {
    oc_syn_node cond =
        L->cond_field ? syn_child_field(link, L->cond_field)
                      : (oc_syn_children(link) ? oc_syn_child(link, 0) : oc_syn_node_invalid());
    if (oc_syn_is_null(cond))
        return NULL;
    return syn_norm_text(cond, ctx);
}

#define OC016_CHAIN_MAX 64

/* One duplicate emit of scan_chain. Returns 0 on OOM. */
static int emit_dup_cond(const oc_pass_ctx *ctx, oc_status *st, oc_syn_node link,
                         const char *cond) {
    char *msg =
        oc_arena_sprintf(ctx->arena, "else-if chain repeats an earlier condition: '%s'", cond);
    if (!msg)
        return 0;
    return syn_finding(ctx, st, "OC016", "duplicate-condition", link, NULL, msg);
}

/* One chain: a bounded FIFO over the chain members in document order
 * -- the if, its OWN-condition children (python flattens every elif
 * as a sibling of the if_statement), then the else-channel if, whose
 * own elifs and else follow. The W2 gate caught the first draft
 * walking the chain one-link-at-a-time: python's flattened elifs
 * never nested, so every chain of three stopped at two. */
static int scan_chain(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node first) {
    oc_syn_node work[OC016_CHAIN_MAX];
    char *seen[OC016_CHAIN_MAX];
    size_t head = 0, tail = 0, n_seen = 0;
    int ok = 1;
    work[tail++] = first;
    while (head < tail && head < OC016_CHAIN_MAX) {
        oc_syn_node link = work[head++];
        char *cond = chain_cond_text(L, ctx, link);
        if (cond) {
            for (size_t i = 0; i < n_seen && ok; i++) {
                if (strcmp(seen[i], cond) == 0) {
                    ok = emit_dup_cond(ctx, st, link, cond);
                    break;
                }
            }
            if (n_seen < OC016_CHAIN_MAX)
                seen[n_seen++] = cond;
        }
        uint32_t cnt = oc_syn_children(link);
        for (uint32_t i = 0; i < cnt; i++) {
            oc_syn_node c = oc_syn_child(link, i);
            if (syn_kind_in(oc_syn_kind(c), L->elifs) && tail < OC016_CHAIN_MAX)
                work[tail++] = c;
        }
        oc_syn_node nxt = chain_else(L, link);
        if (!oc_syn_is_null(nxt) && tail < OC016_CHAIN_MAX)
            work[tail++] = nxt;
    }
    return ok;
}

/* The first named child's normalized text (the case-value slot: the
 * label token is anonymous). NULL when the node carries no value. */
static char *case_value_text(oc_syn_node ci, const oc_pass_ctx *ctx) {
    oc_syn_node v = oc_syn_children(ci) ? oc_syn_child(ci, 0) : oc_syn_node_invalid();
    return oc_syn_is_null(v) ? NULL : syn_norm_text(v, ctx);
}

/* One duplicate emit of scan_cases. Returns 0 on OOM. */
static int emit_dup_case(const oc_pass_ctx *ctx, oc_status *st, oc_syn_node ci, const char *text) {
    char *msg = oc_arena_sprintf(
        ctx->arena, "case label '%s' repeats an earlier case of the same switch", text);
    if (!msg)
        return 0;
    return syn_finding(ctx, st, "OC016", "duplicate-condition", ci, NULL, msg);
}

/* The case-label duplicate scan over one node's direct children. */
static int scan_cases(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n) {
    uint32_t cnt = oc_syn_children(n);
    for (uint32_t i = 0; i < cnt; i++) {
        oc_syn_node ci = oc_syn_child(n, i);
        if (!syn_kind_in(oc_syn_kind(ci), L->cases))
            continue;
        char *ti = case_value_text(ci, ctx);
        if (!ti)
            continue;
        for (uint32_t j = 0; j < i; j++) {
            oc_syn_node cj = oc_syn_child(n, j);
            if (!syn_kind_in(oc_syn_kind(cj), L->cases))
                continue;
            char *tj = case_value_text(cj, ctx);
            if (!tj)
                continue;
            int dup = strcmp(ti, tj) == 0;
            if (dup && !emit_dup_case(ctx, st, ci, ti))
                return 0;
            if (dup)
                break;
        }
    }
    return 1;
}

static int visit_dup_cond(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                          void *ud) {
    (void)ud;
    const char *k = oc_syn_kind(n);
    if (syn_kind_in(k, L->ifs) && !scan_chain(ctx, st, L, n))
        return 0;
    if (!scan_cases(ctx, st, L, n))
        return 0;
    return 1;
}

static oc_code run_duplicate_condition(const oc_pass_ctx *ctx, oc_status *st) {
    return syn_run_shape(ctx, st, ctx->pack ? ctx->pack->grammar : NULL, visit_dup_cond, NULL);
}

const oc_pass oc_pass_duplicate_condition = {
    "OC016",
    "duplicate-condition",
    OC_SEV_WARN,
    "an else-if chain repeats a condition text, or one switch carries two "
    "identical case-label literals",
    run_duplicate_condition,
};
