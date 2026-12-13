/* OC030 empty-block (SPRINT-30 W3) -- a control-construct body whose
 * statement container holds no statement AND no comment. Sonar S108,
 * cppcheck's elseBranchEmpty: an empty if/else/loop body is either a
 * leftover stub or a missing implementation -- and an EMPTY else is
 * indistinguishable from a missing else at the call site.
 *
 * The comment boundary: a container whose byte span carries a comment
 * is a DECLARED intent (the `// deliberately empty` discipline) and
 * stays silent -- the check is line-granular over the container's span
 * (a comment on any line the container covers counts as content; the
 * conservative direction is a missed finding, never a false one). The
 * switch arms are never bodied constructs: the empty-case fallthrough
 * idiom is the C family's own, and OC032 owns the switch surface. The
 * python block cannot be empty without a pass/ellipsis statement (the
 * parser refuses), so python rows fire only on declared-empty shapes
 * the grammar can actually express.
 *
 * The constructs ride the row's `bodied` kinds; the containers are the
 * direct named children whose kind is in the row's `bodies` column (a
 * SEPARATE column from blocks -- OC014's verified semantics must never
 * move, and swift's if/loop bodies are the `statements` kind OC014
 * must not see). */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

/* 1 when the container's span carries a comment (the shared span test
 * in syn_util.h). */
static int container_has_comment(const oc_pass_ctx *ctx, oc_syn_node n) {
    if (!ctx->doc)
        return 0;
    for (size_t i = 0; i < ctx->doc->n_comments; i++)
        if (syn_span_covers_line(ctx, n, (uint32_t)ctx->doc->comments[i].line))
            return 1;
    return 0;
}

static int visit_empty_block(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                             oc_syn_node n, void *ud) {
    (void)ud;
    if (!syn_kind_in(oc_syn_kind(n), L->bodied))
        return 1;
    uint32_t cnt = oc_syn_children(n);
    for (uint32_t i = 0; i < cnt; i++) {
        oc_syn_node body = oc_syn_child(n, i);
        if (!syn_kind_in(oc_syn_kind(body), L->bodies))
            continue;
        if (oc_syn_children(body) || container_has_comment(ctx, body))
            continue;
        char *msg = oc_arena_sprintf(ctx->arena,
                                     "Empty %s body: the container holds no "
                                     "statement and no comment",
                                     oc_syn_kind(body));
        if (!msg)
            return 0;
        if (!syn_finding(ctx, st, "OC030", "empty-block", body, NULL, msg))
            return 0;
    }
    return 1;
}

static oc_code run_empty_block(const oc_pass_ctx *ctx, oc_status *st) {
    return syn_run_shape(ctx, st, ctx->pack ? ctx->pack->grammar : NULL, visit_empty_block, NULL);
}

const oc_pass oc_pass_empty_block = {
    "OC030",
    "empty-block",
    OC_SEV_WARN,
    "a control-construct body holds no statement and no comment (Sonar "
    "S108; the declared-empty comment keeps it silent; switch arms are "
    "the fallthrough idiom and stay out)",
    run_empty_block,
};
