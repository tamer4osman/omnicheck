/* OC019 commented-out-code (SPRINT-27 W4) -- a comment's body, with
 * the delimiters and line prefixes stripped, trial-parses CLEAN under
 * the pack grammar AND carries >= 2 statement-kind nodes or >= 1
 * declaration-kind node. Real commented-out code, never prose.
 *
 * The architecture is the spec's parser-seam pick: the PARSE LOOP
 * computes the verdict (oc_parser_trial_parse, the sibling of
 * oc_parser_sniff_header -- a fresh standalone parser over the
 * stripped body; the analysis tree is never touched) and the verdict
 * rides the comment into the doc (graph.h's oc_comment trial fields).
 * This pass is the DECISION only: the thresholds (2 statements or 1
 * declaration), the finding, the anchor at the comment's line/column.
 * A comment whose trial is not-clean (every prose comment parses
 * dirty) never fires; a hand-built doc without verdicts (library
 * callers, tests) carries clean=0 -- no input, no guess.
 *
 * Budgets (the bounded-reader discipline, recorded at parse time):
 * at most 128 trial parses per file, at most 8192 chars per comment.
 * html_comment (js/ts/tsx) and rust's doc-marker kinds never reach
 * the comment channel by construction (the q_comments contract). */
#include "passes.h"

#include <stdio.h>

#include "syn_util.h"

static oc_code run_commented_out_code(const oc_pass_ctx *ctx, oc_status *st) {
    if (!ctx->doc)
        return OC_OK; /* a file without comments */
    const oc_doc *doc = ctx->doc;
    for (size_t i = 0; i < doc->n_comments; i++) {
        const oc_comment *c = &doc->comments[i];
        if (!c->trial_clean)
            continue; /* prose parses dirty: not commented-out code */
        if (c->trial_stmt < 2 && c->trial_decl < 1)
            continue; /* too small to be a code block */
        char *msg =
            oc_arena_sprintf(ctx->arena,
                             "Commented-out code: the comment body parses clean and carries %u "
                             "statement(s) and %u declaration(s)",
                             c->trial_stmt, c->trial_decl);
        if (!msg) {
            oc_status_set(st, OC_ERR_ALLOC, "out of memory formatting finding");
            return OC_ERR_ALLOC;
        }
        syn_loc at = {c->line, c->col, c->line + 1, NULL};
        if (!syn_finding_at(ctx, st, "OC019", "commented-out-code", OC_SEV_WARN, &at, msg))
            return OC_ERR_ALLOC;
    }
    oc_status_clear(st);
    return OC_OK;
}

const oc_pass oc_pass_commented_out_code = {
    "OC019",
    "commented-out-code",
    OC_SEV_WARN,
    "a comment's stripped body trial-parses clean and carries code-shaped "
    "nodes (>= 2 statements or >= 1 declaration; the trial-parse seam "
    "records the verdict at parse time)",
    run_commented_out_code,
};
