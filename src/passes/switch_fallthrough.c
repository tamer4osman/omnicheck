/* OC039 switch-fallthrough (SPRINT-31 W3) -- a switch arm whose LAST
 * statement is a plain statement: completion is CERTAIN, so control
 * provably reaches the next arm. Sonar S131, cppcheck
 * switchCaseFallthrough, clang -Wimplicit-fallthrough. The tail
 * classification is the fact-only core:
 *   - a terminator tail (return/break/continue/goto/throw) exits --
 *     proven, silent;
 *   - a control-construct tail (the nests kinds plus the try shapes)
 *     completes only POSSIBLY, which the tree cannot prove -- the
 *     conservative silence;
 *   - an arm with no statements after its label is the stacked-case
 *     idiom -- silent;
 *   - a comment in the arm's span carrying the conventional marker
 *     (fall through / falls through / fallthrough / fall-through, the
 *     clang set, case-insensitive) is the DECLARED intent -- silent;
 *   - everything else completes certainly -- the finding.
 * The NULL rows are the documented absences: python's match wildcard,
 * rust's compiler-exhaustive match, kotlin's when-else, ruby's
 * case-else, swift's switch-entry default, scala's match, and go's
 * explicit `fallthrough` statement (the intent, spelled). */
#include "passes.h"

#include <ctype.h>
#include <string.h>

#include "syn_util.h"

/* The conventional fallthrough markers (the clang -Wimplicit-fallthrough
 * core set; the match is case-insensitive over the comment text). */
static const char *const FALL_MARKERS[] = {"fall through", "falls through", "fallthrough",
                                           "fall-through", NULL};

/* 1 when a comment in the arm's SUPPRESSION WINDOW declares the
 * fallthrough. The window is this arm's start line through the next
 * arm's start line: the conventional comment sits at the END of the
 * falling arm, just before the label it explains -- tree-sitter
 * attaches it to the space BETWEEN the arms, outside the arm node's
 * own span. The match is case-insensitive over the comment text. */
static int window_declares_fallthrough(const oc_pass_ctx *ctx, uint32_t arm_first,
                                       uint32_t next_first) {
    if (!ctx->doc)
        return 0;
    for (size_t i = 0; i < ctx->doc->n_comments; i++) {
        const oc_comment *c = &ctx->doc->comments[i];
        if (c->line < arm_first || (next_first && c->line >= next_first))
            continue;
        for (size_t m = 0; FALL_MARKERS[m]; m++) {
            const char *needle = FALL_MARKERS[m];
            size_t nl = strlen(needle);
            const char *hay = c->text;
            if (!hay)
                continue;
            for (const char *p = hay; *p; p++) {
                size_t j = 0;
                while (j < nl && tolower((unsigned char)p[j]) == tolower((unsigned char)needle[j]))
                    j++;
                if (j == nl)
                    return 1;
            }
        }
    }
    return 0;
}

/* The arm's effective tail: the last non-comment child, descended
 * while it is a bodies-kind statement container (the js consequent
 * block, the c family's braced tail). The invalid node when the arm
 * holds no statement of its own. */
static oc_syn_node arm_tail(const syn_lang *L, oc_syn_node arm, int depth) {
    oc_syn_node cur = arm;
    for (int d = 0; d < 4; d++) {
        uint32_t cnt = oc_syn_children(cur);
        oc_syn_node last = oc_syn_node_invalid();
        for (uint32_t i = 0; i < cnt; i++) {
            oc_syn_node c = oc_syn_child(cur, i);
            if (syn_is_comment(oc_syn_kind(c)))
                continue;
            last = c;
        }
        if (oc_syn_is_null(last))
            return oc_syn_node_invalid();
        if (depth < 3 && syn_kind_in(oc_syn_kind(last), L->bodies)) {
            cur = last;
            depth++;
            continue;
        }
        return last;
    }
    return oc_syn_node_invalid();
}

/* 1 when the tail's completion is only POSSIBLE (a control construct:
 * the nests ladder plus the try shapes) -- the conservative silence. */
static int tail_may_exit(const syn_lang *L, const char *k) {
    if (syn_kind_in(k, L->nests))
        return 1;
    return syn_kind_in(k, L->trycatch);
}

/* The switch's arm set: the fallarm-kind nodes among the switch's
 * direct children, plus one wrapper level down (the c family wraps
 * its arms in a compound_statement, java in a switch_block, js in a
 * switch_body -- the wrappers are never fallarms). */
#define OC039_MAX_ARMS 128
static size_t switch_arms(const syn_lang *L, oc_syn_node sw, oc_syn_node *out) {
    size_t cnt = 0;
    uint32_t ch = oc_syn_children(sw);
    for (uint32_t i = 0; i < ch && cnt < OC039_MAX_ARMS; i++) {
        oc_syn_node c = oc_syn_child(sw, i);
        if (syn_kind_in(oc_syn_kind(c), L->fallarms)) {
            out[cnt++] = c;
            continue;
        }
        uint32_t ch2 = oc_syn_children(c);
        for (uint32_t j = 0; j < ch2 && cnt < OC039_MAX_ARMS; j++) {
            oc_syn_node g = oc_syn_child(c, j);
            if (syn_kind_in(oc_syn_kind(g), L->fallarms))
                out[cnt++] = g;
        }
    }
    return cnt;
}

/* The switch-level visit: the arm set carries the sibling context the
 * suppression window needs (the c grammar NESTS stacked labels --
 * `case 5: case 6:` -- so the arm's last child being itself a fallarm
 * is the stacked idiom, silent). */
static int visit_fallthrough(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                             oc_syn_node n, void *ud) {
    (void)ud;
    if (!syn_kind_in(oc_syn_kind(n), L->switches))
        return 1;
    oc_syn_node arms[OC039_MAX_ARMS];
    size_t n_arms = switch_arms(L, n, arms);
    for (size_t i = 0; i < n_arms; i++) {
        oc_syn_node arm = arms[i];
        uint32_t next_first = 0;
        for (size_t j = i + 1; j < n_arms && !next_first; j++)
            next_first = oc_syn_line(arms[j]) + 1;
        if (window_declares_fallthrough(ctx, oc_syn_line(arm) + 1, next_first))
            continue;
        oc_syn_node tail = arm_tail(L, arm, 0);
        if (oc_syn_is_null(tail))
            continue; /* no statement of its own */
        /* the stacked-case idiom: the arm's own children are just the
         * label value (case 5: case 6: body...) -- the label chain is
         * the C family's shared-body spelling */
        uint32_t own = 0;
        {
            uint32_t acnt = oc_syn_children(arm);
            for (uint32_t j = 0; j < acnt; j++)
                if (!syn_is_comment(oc_syn_kind(oc_syn_child(arm, j))))
                    own++;
        }
        if (own <= 1)
            continue;
        if (syn_kind_in(oc_syn_kind(tail), L->fallarms))
            continue; /* the stacked case: the label chains */
        if (syn_kind_in(oc_syn_kind(tail), L->terms))
            continue; /* the proven exit */
        if (tail_may_exit(L, oc_syn_kind(tail)))
            continue; /* possible completion: the conservative silence */
        char *msg = oc_arena_sprintf(ctx->arena, "This arm ends without a break or a declared "
                                                 "fallthrough -- control reaches the next arm");
        if (!msg)
            return 0;
        if (!syn_finding(ctx, st, "OC039", "switch-fallthrough", tail, NULL, msg))
            return 0;
    }
    return 1;
}

static oc_code run_switch_fallthrough(const oc_pass_ctx *ctx, oc_status *st) {
    if (!ctx->syn || !ctx->pack)
        return OC_OK;
    const syn_lang *L = syn_lang_for(ctx->pack->grammar);
    if (!L || !L->fallarms[0] || !L->switches[0])
        return OC_OK; /* the grammar cannot express fallthrough: the documented absence */
    return syn_run_shape(ctx, st, ctx->pack ? ctx->pack->grammar : NULL, visit_fallthrough, NULL);
}

const oc_pass oc_pass_switch_fallthrough = {
    "OC039",
    "switch-fallthrough",
    OC_SEV_WARN,
    "a switch arm whose last statement is a plain statement -- control "
    "provably reaches the next arm (Sonar S131; the stacked-case idiom "
    "and the fallthrough doc-comment stay silent)",
    run_switch_fallthrough,
};
