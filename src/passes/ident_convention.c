/* OC041 identifier-convention (SPRINT-32 W2) -- a function-definition
 * name whose character shape contradicts the grammar's declared
 * convention. Sonar S100's surface, the deterministic difference: the
 * shape is a five-test char-class function of the name text (snake,
 * lower, camel, pascal, upper), never a regex engine, and the
 * convention is the grammar row's ACCEPTED shape set -- a TABLE fact
 * carrying the ecosystem norm with its idioms (the go exported symbol
 * rides upper-first, the java/c-sharp constructor rides the class
 * name, the React function component is the js pascal idiom).
 *
 * A name that is not a pure identifier is the language's own spelling
 * (the operator overloads, the ~Destructor, the conversion operators)
 * and stays out -- the check runs only where the classifier can
 * answer. The anchor rides the pack's own symbol discipline: the
 * graph's function nodes, the same surface OC007's coverage
 * composition consumes. The OC041.function_shape budget replaces the
 * row's accepted set with the named convention's standard set
 * (snake|camel|pascal|upper|any). */
#include "passes.h"

#include <stdio.h>
#include <string.h>

#include "oc/graph.h"
#include "syn_util.h"

static const char *const MSG_CONVENTION = "Function name '%s' does not comply with the "
                                          "%s convention (Sonar S100)";

/* The identifier flags: 0 when the name is not a pure identifier (the
 * language's own spellings stay out of the check). */
static int name_flags(const char *name, int *has_upper, int *has_lower, int *has_underscore,
                      int *leading_upper) {
    size_t len = strlen(name);
    if (len == 0)
        return 0;
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') {
            *has_upper = 1;
            if (i == 0)
                *leading_upper = 1;
        } else if (c >= 'a' && c <= 'z') {
            *has_lower = 1;
        } else if (c == '_') {
            *has_underscore = 1;
        } else if (c < '0' || c > '9') {
            return 0; /* not a pure identifier: the language's own spelling */
        }
    }
    return 1;
}

/* The named shape of one identifier: pure char classes, no pattern
 * engine. Writes "snake", "lower", "camel", "pascal", "upper" or
 * "mixed" into out; 0 when the name is not a pure identifier. */
static int name_shape(const char *name, char *out, size_t cap) {
    if (strlen(name) >= cap)
        return 0;
    int has_upper = 0, has_lower = 0, has_underscore = 0, leading_upper = 0;
    if (!name_flags(name, &has_upper, &has_lower, &has_underscore, &leading_upper))
        return 0;
    if (has_upper && has_underscore)
        snprintf(out, cap, "mixed");
    else if (has_upper && leading_upper && has_lower)
        snprintf(out, cap, "pascal");
    else if (has_upper && has_lower)
        snprintf(out, cap, "camel");
    else if (has_upper)
        snprintf(out, cap, "upper"); /* SCREAMING, no lowercase */
    else if (has_underscore)
        snprintf(out, cap, "snake");
    else
        snprintf(out, cap, "lower");
    return 1;
}

/* 1 when the NULL-terminated accepted set contains the shape. */
static int shape_accepted(const char *shape, const char *const *accepted) {
    for (size_t i = 0; i < OC_SYN_TABLE_MAX && accepted[i]; i++)
        if (strcmp(shape, accepted[i]) == 0)
            return 1;
    return 0;
}

/* The budget override: the named convention's standard set. */
static int budget_shape(const char *budget, const char *shape) {
    if (strcmp(budget, "any") == 0)
        return 1;
    if (strcmp(budget, "snake") == 0)
        return strcmp(shape, "snake") == 0 || strcmp(shape, "lower") == 0;
    if (strcmp(budget, "camel") == 0)
        return strcmp(shape, "camel") == 0 || strcmp(shape, "lower") == 0;
    if (strcmp(budget, "pascal") == 0)
        return strcmp(shape, "pascal") == 0;
    if (strcmp(budget, "upper") == 0)
        return strcmp(shape, "upper") == 0;
    return 1; /* an unknown value cannot happen (the validator knows
                 the budget, the value semantics fail open to any) */
}

/* One function node's convention verdict: 1 from the callback stops
 * the run (OOM, the status carries the message); 0 = continue. */
static int check_function_name(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                               const char *budget, const oc_node *file, const oc_node *n) {
    char shape[16];
    if (!name_shape(n->name, shape, sizeof(shape)))
        return 0; /* the language's own spelling */
    int ok = budget[0] ? budget_shape(budget, shape) : shape_accepted(shape, L->fncshapes);
    if (ok)
        return 0;
    char *msg = oc_arena_sprintf(ctx->arena, MSG_CONVENTION, n->name, L->fncshapes[0]);
    if (!msg) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory formatting finding");
        return 1;
    }
    oc_finding_spec spec;
    memset(&spec, 0, sizeof(spec));
    spec.rule_id = "OC041";
    spec.rule_name = "identifier-convention";
    spec.severity = OC_SEV_WARN;
    spec.file = file->path;
    spec.line = n->decl_line ? n->decl_line : 1;
    spec.col = 1;
    spec.end_line = spec.line;
    spec.symbol = n->name;
    spec.message = msg;
    if (!oc_findings_push(ctx->out, ctx->arena, &spec)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory appending finding");
        return 1;
    }
    return 0;
}

/* The budget override lookup: OC041.function_shape when set. */
static void read_shape_budget(const oc_pass_ctx *ctx, char *budget, size_t cap) {
    budget[0] = '\0';
    if (!ctx->config)
        return;
    for (size_t i = 0; i < ctx->config->n; i++) {
        if (strcmp(ctx->config->keys[i], "OC041.function_shape") == 0) {
            snprintf(budget, cap, "%s", ctx->config->vals[i]);
            return;
        }
    }
}

static oc_code run_ident_convention(const oc_pass_ctx *ctx, oc_status *st) {
    if (!ctx->pack || !ctx->graph)
        return OC_OK;
    const syn_lang *L = syn_lang_for(ctx->pack->grammar);
    if (!L || !L->fncshapes[0])
        return OC_OK; /* no declared convention: the rule stays silent */
    char budget[64];
    read_shape_budget(ctx, budget, sizeof(budget));
    const oc_node *file = &ctx->graph->nodes[ctx->file_id];
    for (size_t i = 0; i < ctx->graph->n_nodes; i++) {
        const oc_node *n = &ctx->graph->nodes[i];
        if (n->kind != OC_NODE_FUNCTION)
            continue;
        if (!n->name || strcmp(n->path, file->path) != 0)
            continue;
        if (check_function_name(ctx, st, L, budget, file, n))
            return st->code ? OC_ERR_ALLOC : OC_OK;
    }
    oc_status_clear(st);
    return OC_OK;
}

const oc_pass oc_pass_ident_convention = {
    "OC041",
    "identifier-convention",
    OC_SEV_WARN,
    "a function name whose character shape contradicts the grammar's "
    "declared convention (Sonar S100; the char-class classifier, the "
    "constructor/export idioms ride the accepted set)",
    run_ident_convention,
};
