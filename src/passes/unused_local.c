/* OC033 unused-local (SPRINT-30 W4) -- a local declaration whose name
 * is never mentioned again inside its enclosing definition. Sonar
 * S1481, cppcheck's unusedVariable. The FACT is the strongest form:
 * ZERO later occurrences of the name (never a guess about reads vs
 * writes -- a mention anywhere after the declaration's end byte counts
 * as a use, which keeps the false-positive direction safe).
 *
 * The name extraction is per-grammar-fact (syn_decl_names): the `name`
 * field grammars, the c/cpp declarator descent to the bottom
 * identifier (the pack's own symbol discipline), the assignment-left
 * rules (an attribute/subscript target is a WRITE, not a declaration),
 * the pattern-field grammars, kotlin's binding-kind position. The
 * walk excludes nested named definitions (their scopes are their own)
 * and parameters (they are OC023's neighbor, not this rule). An
 * overflow function (the bounded vectors) is skipped whole: the
 * fail-safe direction is a missed finding, never a wrong one. */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

static int visit_function_unused(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                 oc_syn_node fn, const syn_scope_fn *scope) {
    (void)L;
    (void)fn;
    for (size_t i = 0; i < scope->n_decls; i++) {
        const syn_scope_decl *d = &scope->decls[i];
        int mentioned = 0;
        for (size_t j = 0; j < scope->n_idents && !mentioned; j++)
            if (scope->idents[j].start_byte > d->end_byte &&
                strcmp(scope->idents[j].text, d->text) == 0)
                mentioned = 1;
        if (mentioned)
            continue;
        char *msg = oc_arena_sprintf(ctx->arena,
                                     "The local '%s' is never mentioned after its "
                                     "declaration",
                                     d->text);
        if (!msg)
            return 0;
        if (!syn_finding(ctx, st, "OC033", "unused-local", d->name, d->text, msg))
            return 0;
    }
    return 1;
}

static oc_code run_unused_local(const oc_pass_ctx *ctx, oc_status *st) {
    return syn_run_scope(ctx, st, visit_function_unused);
}

const oc_pass oc_pass_unused_local = {
    "OC033",
    "unused-local",
    OC_SEV_WARN,
    "a local declaration whose name is never mentioned again inside its "
    "enclosing definition (zero later occurrences; Sonar S1481; "
    "parameters are OC023's neighbor)",
    run_unused_local,
};
