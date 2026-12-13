/* OC022 deep-nesting (SPRINT-27 W6) -- control-flow nesting depth
 * exceeding OC022.max_depth (default 4) inside one function.
 *
 * The walk is the shared depth walk (syn_util.h): each funcs-kind
 * definition is the root of its own walk at depth 0; every `nests`-kind
 * container opens one level for what it wraps, and the finding fires on
 * a container sitting at depth >= max (its own level d+1 exceeds the
 * maximum). Case/when ARMS are not ladder steps -- their switch/match
 * container is the step (the spec's fixed increment list never counts
 * an arm twice); a nested named definition stops the outer walk (its
 * own walk owns the inside); closure bodies count inward (the
 * Ruby-blocks precedent); a container outside any definition is
 * nobody's function body and never fires (the spec's fire condition is
 * INSIDE one function). No tree, no pack, or a grammar whose row
 * carries no nests kinds produces nothing -- no input, no guess.
 *
 * One finding per offending container, anchored at the construct, in
 * source order (the walk order is the parse order, deterministic). */
#include "passes.h"

#include <stdio.h>

#include "syn_util.h"

typedef struct oc022_state {
    long long max;
} oc022_state;

/* The depth visitor: one nests-kind container at depth >= max. */
static int oc022_depth_visit(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                             oc_syn_node n, uint32_t depth, const char *seq_op, void *ud) {
    (void)L;
    (void)seq_op;
    oc022_state *S = ud;
    if (!syn_kind_in(oc_syn_kind(n), L->nests) || S->max > (long long)depth)
        return 1; /* not a container, or the opened level still fits */
    uint32_t level = depth + 1;
    char *msg = oc_arena_sprintf(
        ctx->arena, "Control-flow nesting depth %u exceeds the maximum %lld", level, S->max);
    if (!msg) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory formatting finding");
        return 0;
    }
    return syn_finding(ctx, st, "OC022", "deep-nesting", n, NULL, msg);
}

/* The outer visitor: every definition root gets its own depth walk. */
static int oc022_fn_visit(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                          void *ud) {
    if (!syn_kind_in(oc_syn_kind(n), L->funcs))
        return 1;
    return syn_walk_depth(ctx, st, L, n, 0, 0, "", oc022_depth_visit, ud);
}

static oc_code run_deep_nesting(const oc_pass_ctx *ctx, oc_status *st) {
    if (!ctx->syn || !ctx->pack)
        return OC_OK; /* no tree or no pack: no input, no guess */
    const syn_lang *L = syn_lang_for(ctx->pack->grammar);
    if (!L || !L->nests[0])
        return OC_OK; /* the grammar names no nesting containers */
    oc022_state S;
    S.max = oc_config_get_int(ctx->config, "OC022.max_depth", 4);
    /* one walk per definition (the shared walk's nested-def stop keeps
     * every construct inside exactly one sub-walk) */
    if (!syn_walk(ctx, st, L, oc_syn_root(ctx->syn), oc022_fn_visit, &S)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory appending finding");
        return OC_ERR_ALLOC;
    }
    oc_status_clear(st);
    return OC_OK;
}

const oc_pass oc_pass_deep_nesting = {
    "OC022",
    "deep-nesting",
    OC_SEV_WARN,
    "control-flow nesting depth exceeds OC022.max_depth (default 4) inside one function",
    run_deep_nesting,
};
