/* OC034 shadowed-local (SPRINT-30 W4) -- a name declared inside a
 * nested block of a definition that is already declared in the same
 * definition's outer scope. Sonar S1117, tslint's no-shadowed-variable,
 * cppcheck's shadowVariable: the inner declaration makes the outer
 * name unreachable for the whole inner block, which is how a rename
 * silently changes nothing and a bug hides behind two spellings of one
 * intent.
 *
 * The same-definition boundary: a parameter shadowing a global, or two
 * sibling functions reusing a name, is the caller's idiom -- never
 * this rule. Same-block redeclaration is not shadowing (the ancestor
 * walk stops at the block itself). The collection rides the shared
 * scope walk (syn_scope_collect); the anchor is the INNER declaration's
 * name node, one finding per inner declaration. */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

/* 1 when `block` sits STRICTLY under `anc` in the container tree: the
 * walk starts at the PARENT (the same block is never its own ancestor
 * -- a same-block redeclaration is not shadowing; the js-fixture gate
 * caught the first draft counting sibling-block declarations as
 * shadows because the start block matched itself). UINT32_MAX is the
 * function root: nothing is its ancestor. */
static int block_under_ancestor(const syn_scope_fn *s, uint32_t block, uint32_t anc) {
    uint32_t b = block != UINT32_MAX ? s->parent[block] : UINT32_MAX;
    int guard = 0;
    while (b != UINT32_MAX && guard++ < SYN_SCOPE_MAX_BLOCKS) {
        if (b == anc)
            return 1;
        b = s->parent[b];
    }
    return 0;
}

static int visit_function_shadowed(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                   oc_syn_node fn, const syn_scope_fn *scope) {
    (void)L;
    (void)fn;
    for (size_t i = 0; i < scope->n_decls; i++) {
        const syn_scope_decl *inner = &scope->decls[i];
        int shadowed = 0;
        for (size_t j = 0; j < scope->n_decls && !shadowed; j++) {
            if (j == i)
                continue;
            const syn_scope_decl *outer = &scope->decls[j];
            if (strcmp(outer->text, inner->text) == 0 &&
                block_under_ancestor(scope, inner->block, outer->block))
                shadowed = 1;
        }
        if (!shadowed)
            continue;
        char *msg = oc_arena_sprintf(ctx->arena,
                                     "The local '%s' shadows a declaration in an "
                                     "enclosing block of the same definition",
                                     inner->text);
        if (!msg)
            return 0;
        if (!syn_finding(ctx, st, "OC034", "shadowed-local", inner->name, inner->text, msg))
            return 0;
    }
    return 1;
}

static oc_code run_shadowed_local(const oc_pass_ctx *ctx, oc_status *st) {
    return syn_run_scope(ctx, st, visit_function_shadowed);
}

const oc_pass oc_pass_shadowed_local = {
    "OC034",
    "shadowed-local",
    OC_SEV_WARN,
    "a name declared in a nested block is already declared in an "
    "enclosing block of the same definition (Sonar S1117; the "
    "parameter-vs-global idiom stays out)",
    run_shadowed_local,
};
