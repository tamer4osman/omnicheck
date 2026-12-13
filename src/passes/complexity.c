/* OC004 complex-function -- CRAP-lite scaffold (plan Table 1 v1.1 and
 * WBS 2.x). Cyclomatic complexity is computed at parse time by the
 * tree-sitter backend and stored on function nodes; this pass reports
 * functions above a configurable threshold and exposes the no-coverage
 * CRAP proxy comp^2 + comp (CRAP(m) = comp^2 * (1 - cov/100) + comp at
 * cov = 0). It is deliberately NOT the flagship CRAP-ms: coverage data
 * arrives via composition (WBS 3.x); nothing here claims verdict power.
 */
#include "passes.h"

#include <stdio.h>

/* (SPRINT-26) the function-finding tail shared by the OC004 and OC007
 * passes: fill the spec for one function node (WARN severity, the file
 * path, the declaration anchor, the definition span, the symbol) with
 * the rule fields and message text the caller chose, then push the
 * finding. Shared across the two files by design -- the spec/push shape
 * is byte-identical there. Returns OC_OK or OC_ERR_ALLOC (status set). */
oc_code oc_pass_emit_function_finding(const oc_pass_ctx *ctx, oc_status *st, const oc_node *file,
                                      const oc_node *n, const char *rule_id, const char *rule_name,
                                      const char *msg);

/* The shared emit of the function-anchored passes (OC001/OC004): one warn finding at the
 * declaration line spanning the definition. */
oc_code oc_pass_emit_function_finding(const oc_pass_ctx *ctx, oc_status *st, const oc_node *file,
                                      const oc_node *n, const char *rule_id, const char *rule_name,
                                      const char *msg) {
    oc_finding_spec spec;
    memset(&spec, 0, sizeof(spec));
    spec.rule_id = rule_id;
    spec.rule_name = rule_name;
    spec.severity = OC_SEV_WARN;
    spec.file = file->path;
    spec.line = n->decl_line;
    spec.col = 1;
    spec.end_line = n->def_end_line;
    spec.symbol = n->name;
    spec.message = msg;
    if (!oc_findings_push(ctx->out, ctx->arena, &spec)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory appending finding");
        return OC_ERR_ALLOC;
    }
    return OC_OK;
}

/* Formats and pushes one OC004 finding for a function node, folding
 * the no-coverage CRAP proxy into the message text. (SPRINT-26) */
static oc_code emit_complexity_finding(const oc_pass_ctx *ctx, oc_status *st, const oc_node *file,
                                       const oc_node *n, long long max_comp) {
    size_t crap = n->complexity * n->complexity + n->complexity;
    char *msg = oc_arena_sprintf(ctx->arena,
                                 "Function '%s' has cyclomatic complexity %zu "
                                 "(threshold %lld); no-coverage CRAP proxy "
                                 "comp^2+comp = %zu",
                                 n->name, n->complexity, max_comp, crap);
    if (!msg) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory formatting finding");
        return OC_ERR_ALLOC;
    }
    return oc_pass_emit_function_finding(ctx, st, file, n, "OC004", "complex-function", msg);
}

static oc_code run_complexity(const oc_pass_ctx *ctx, oc_status *st) {
    long long max_comp = oc_config_get_int(ctx->config, "OC004.max_complexity", 15);
    const oc_node *file = &ctx->graph->nodes[ctx->file_id];

    for (size_t i = 0; i < ctx->graph->n_nodes; i++) {
        const oc_node *n = &ctx->graph->nodes[i];
        if (n->kind != OC_NODE_FUNCTION)
            continue;
        if (strcmp(n->path, file->path) != 0)
            continue;
        if (n->complexity == 0 || (long long)n->complexity <= max_comp)
            continue;

        oc_code rc = emit_complexity_finding(ctx, st, file, n, max_comp);
        if (rc != OC_OK)
            return rc;
    }
    oc_status_clear(st);
    return OC_OK;
}

const oc_pass oc_pass_complexity = {
    "OC004",
    "complex-function",
    OC_SEV_WARN,
    "Cyclomatic complexity above OC004.max_complexity (default 15); CRAP-lite "
    "scaffold pending coverage composition",
    run_complexity,
};
