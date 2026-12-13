/* OC024 cognitive-complexity (SPRINT-27 W6) -- a function's cognitive
 * complexity (the spec's Sonar increments) exceeding
 * OC024.max_complexity (default 15, the OC004 symmetry).
 *
 * The score is the spec's fixed contract, computed on the shared depth
 * walk (syn_util.h):
 *   +1 base, per function;
 *   +1 + depth, per `nests`-kind container (the nesting increment: the
 *      construct is scored at the depth it SITS AT);
 *   +1, per `breaks` kind (the flat chain break: else / elif / catch /
 *      else if -- the per-grammar spellings are the parse facts);
 *   +1, per SEQUENCE of `logicals`-kind nodes spelling the same counted
 *      operator (&&, ||, and, or): `a && b && c` is ONE chain break (the
 *      spec's "chain break" wording, Sonar's sequence semantics); an
 *      operator change or a step through a non-logical node opens the
 *      next sequence. The sequence context rides the shared walk.
 * Case/when ARMS are not scored apart from their switch/match/match
 * container (the spec's fixed increment list never counts an arm
 * twice; the arm-level decisions stay OC004's domain, a documented
 * boundary). A nested named definition stops the walk and is scored by
 * its own walk (the named-def boundary); closure bodies count inward.
 *
 * No tree, no pack, or a grammar whose row carries none of the three
 * kind sets produces nothing -- no input, no guess. One finding per
 * offending function, anchored at the definition, symbol = the
 * grammar's name field when it has one (NULL otherwise -- the line
 * anchor carries the identification). */
#include "passes.h"

#include <stdio.h>
#include <string.h>

#include "syn_util.h"

typedef struct oc024_state {
    long long max;
    unsigned score;
} oc024_state;

/* One scored node of the function's subtree. */
/* The counted operator spellings (the spec's fixed set). */
static int oc024_counted_op(const char *op) {
    return strcmp(op, "&&") == 0 || strcmp(op, "||") == 0 || strcmp(op, "and") == 0 ||
           strcmp(op, "or") == 0;
}

/* One scored node of the function's subtree: `seq_op` names the
 * enclosing logical run's operator ("" outside any), so a run of the
 * same operator scores once and the change opens the next sequence. */
static int oc024_depth_visit(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                             oc_syn_node n, uint32_t depth, const char *seq_op, void *ud) {
    (void)st;
    oc024_state *S = ud;
    const char *k = oc_syn_kind(n);
    if (syn_kind_in(k, L->nests))
        S->score += 1 + depth; /* the nesting increment */
    if (syn_kind_in(k, L->breaks))
        S->score += 1; /* the flat chain break */
    if (syn_kind_in(k, L->logicals)) {
        char op[9];
        if (syn_log_op(n, ctx, op, sizeof(op)) && oc024_counted_op(op) && strcmp(op, seq_op) != 0)
            S->score += 1; /* a new sequence of a different operator */
    }
    return 1;
}

static int oc024_fn_visit(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                          void *ud) {
    if (!syn_kind_in(oc_syn_kind(n), L->funcs))
        return 1;
    oc024_state *S = ud;
    S->score = 1; /* the base */
    if (!syn_walk_depth(ctx, st, L, n, 0, 0, "", oc024_depth_visit, S))
        return 0;
    if ((long long)S->score <= S->max)
        return 1;
    char *msg = oc_arena_sprintf(
        ctx->arena, "Function has cognitive complexity %u (threshold %lld)", S->score, S->max);
    if (!msg) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory formatting finding");
        return 0;
    }
    oc_syn_node name = syn_child_field(n, "name");
    char *sym =
        oc_syn_is_null(name) ? NULL : oc_syn_text(name, ctx->arena, ctx->source, ctx->source_len);
    return syn_finding(ctx, st, "OC024", "cognitive-complexity", n, sym, msg);
}

static oc_code run_cognitive_complexity(const oc_pass_ctx *ctx, oc_status *st) {
    if (!ctx->syn || !ctx->pack)
        return OC_OK; /* no tree or no pack: no input, no guess */
    const syn_lang *L = syn_lang_for(ctx->pack->grammar);
    if (!L || (!L->nests[0] && !L->breaks[0] && !L->logicals[0]))
        return OC_OK; /* the grammar carries none of the increment kinds */
    oc024_state S;
    S.max = oc_config_get_int(ctx->config, "OC024.max_complexity", 15);
    S.score = 0;
    if (!syn_walk(ctx, st, L, oc_syn_root(ctx->syn), oc024_fn_visit, &S)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory appending finding");
        return OC_ERR_ALLOC;
    }
    oc_status_clear(st);
    return OC_OK;
}

const oc_pass oc_pass_cognitive_complexity = {
    "OC024",
    "cognitive-complexity",
    OC_SEV_WARN,
    "cognitive complexity above OC024.max_complexity (default 15): the Sonar increments on the "
    "syntax-fact channel",
    run_cognitive_complexity,
};
