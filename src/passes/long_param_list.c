/* OC023 long-parameter-list (SPRINT-27 W6) -- a function/method
 * declaring more than OC023.max_params parameters (default 5).
 *
 * The parameter shape is the per-grammar table row: the wrapper kind
 * whose named children ARE the parameters (c/cpp parameter_list,
 * python parameters, js family formal_parameters, java
 * formal_parameters, php formal_parameters, go parameter_list, c-sharp
 * parameter_list, rust parameters -- self_parameter counts, it is
 * declared in the list --, ruby method_parameters, kotlin
 * function_value_parameters, scala parameters) -- or, for swift (whose
 * grammar wraps no list, probed), the DIRECT parameter-kind children of
 * the definition itself (paramkind). The list node is the one with the
 * smallest start byte in the definition's subtree: the signature
 * precedes the body, and a function-pointer-return declarator's
 * return-type list sits later in the source (the c_own_param_list
 * discipline of the signature channel, expressed in syn terms).
 *
 * Commas and parens are anonymous tokens (invisible to the named walk)
 * and comments are skipped, so the named-child count is the parameter
 * count. No tree, no pack, or a definition without the grammar's
 * parameter shape (an empty ruby method, a K&R-era declaration the
 * grammar never wrapped) produces nothing -- no input, no guess. One
 * finding per offending definition, anchored at the definition. */
#include "passes.h"

#include <stdio.h>

#include "syn_util.h"

typedef struct oc023_state {
    long long max;
} oc023_state;

/* The direct-children parameter count (the swift shape). */
static uint32_t oc023_count_direct(oc_syn_node fn, const char *kind) {
    uint32_t cnt = oc_syn_children(fn);
    uint32_t n = 0;
    for (uint32_t i = 0; i < cnt; i++) {
        oc_syn_node c = oc_syn_child(fn, i);
        const char *k = oc_syn_kind(c);
        if (k && strcmp(k, kind) == 0 && !syn_is_comment(k))
            n++;
    }
    return n;
}

static int oc023_fn_visit(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                          void *ud) {
    if (!syn_kind_in(oc_syn_kind(n), L->funcs))
        return 1;
    oc023_state *S = ud;
    uint32_t n_params = 0;
    if (L->paramlist) {
        oc_syn_node list = syn_own_paramlist(n, L->paramlist);
        if (oc_syn_is_null(list))
            return 1; /* the grammar wrapped no list: nothing to count */
        n_params = syn_param_count(list);
        if (n_params == 1) {
            /* C's f(void): the lone parameter_declaration spells the
             * void keyword, not a parameter (the text check is exact) */
            char *t = oc_syn_text(oc_syn_child(list, 0), ctx->arena, ctx->source, ctx->source_len);
            if (t && strcmp(t, "void") == 0)
                n_params = 0;
        }
    } else if (L->paramkind) {
        n_params = oc023_count_direct(n, L->paramkind);
        if (n_params == 0)
            return 1; /* no parameters declared: never a finding */
    } else {
        return 1; /* the row carries no parameter shape: not enabled */
    }
    if ((long long)n_params <= S->max)
        return 1;
    char *msg = oc_arena_sprintf(ctx->arena,
                                 "Function declares %u parameter(s), more than the maximum %lld",
                                 n_params, S->max);
    if (!msg) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory formatting finding");
        return 0;
    }
    oc_syn_node name = syn_child_field(n, "name");
    char *sym =
        oc_syn_is_null(name) ? NULL : oc_syn_text(name, ctx->arena, ctx->source, ctx->source_len);
    return syn_finding(ctx, st, "OC023", "long-parameter-list", n, sym, msg);
}

static oc_code run_long_param_list(const oc_pass_ctx *ctx, oc_status *st) {
    if (!ctx->syn || !ctx->pack)
        return OC_OK; /* no tree or no pack: no input, no guess */
    const syn_lang *L = syn_lang_for(ctx->pack->grammar);
    if (!L)
        return OC_OK;
    oc023_state S;
    S.max = oc_config_get_int(ctx->config, "OC023.max_params", 5);
    if (!syn_walk(ctx, st, L, oc_syn_root(ctx->syn), oc023_fn_visit, &S)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory appending finding");
        return OC_ERR_ALLOC;
    }
    oc_status_clear(st);
    return OC_OK;
}

const oc_pass oc_pass_long_param_list = {
    "OC023",
    "long-parameter-list",
    OC_SEV_WARN,
    "a function/method declares more than OC023.max_params parameters (default 5)",
    run_long_param_list,
};
