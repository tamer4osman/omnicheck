/* OC021 missing-doc-export (SPRINT-27 W5) -- an exported (surface)
 * function or method carries no doc comment in the gap above its
 * definition.
 *
 * The rule lives on three channels, each with a documented no-input
 * boundary: the SURFACE records (the export recs of the current file;
 * from_all records -- python's __all__ entries -- carry the LIST's
 * line, not the definition's, so they are skipped), the syn tree
 * (only cleanly parsed files carry one; a recovered tree is never
 * doc-audited), and the comment channel (a file without comments
 * claims nothing -- every pinned export is then genuinely
 * undocumented). A surface export counts as a pinned function when a
 * funcs-kind definition node starts on the export's recorded line --
 * the definition-kind table is the contract, so prototypes,
 * typedefs, struct specs and macros that the C surface also records
 * are outside the rule, and value-bound function literals (js arrow
 * consts, go func literals, rust closure consts) are not definition
 * kinds either (the table-purity rule in syn_tables.h).
 *
 * The doc claim is the shared gap walk (syn_util.h): the first
 * non-decorator line above the definition must END a comment; a blank
 * line breaks the claim. Dedupe is per definition line (a JS default
 * export and its named twin share the line; the first record wins --
 * the exports vector order is the parse order, deterministic). */
#include "passes.h"

#include <string.h>

#include "oc/surface.h"

#include "syn_util.h"

/* The emitted definition lines (the per-line dedupe); rows past the
 * budget stop deduping (deterministic: the vector order is fixed). */
#define OC021_EMIT_MAX 512

typedef struct oc021_emitted {
    uint32_t lines[OC021_EMIT_MAX];
    size_t n;
} oc021_emitted;

static int oc021_seen(oc021_emitted *e, uint32_t line) {
    for (size_t i = 0; i < e->n; i++)
        if (e->lines[i] == line)
            return 1;
    if (e->n < OC021_EMIT_MAX)
        e->lines[e->n++] = line;
    return 0;
}

/* The python doc-convention walk: the definition lines whose body
 * carries a docstring (the language documents INSIDE the definition,
 * so the doc claim holds without a comment in the gap). */
static int oc021_docstr_collect(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                oc_syn_node n, void *ud) {
    (void)ctx;
    (void)st;
    syn_def_map *d = ud;
    if (d->n_defs >= SYN_DEF_MAX || !syn_kind_in(oc_syn_kind(n), L->funcs))
        return 1;
    if (!oc_syn_is_null(syn_py_docstring(n)))
        d->lines[d->n_defs++] = oc_syn_finding_line(n);
    return 1;
}

/* The export loop: the per-record doc-claim checks and the emit.
 * Returns 0 on OOM (status set). */
static int oc021_scan_exports(const oc_pass_ctx *ctx, oc_status *st, const oc_node *file,
                              const syn_def_map *defs, const syn_def_map *docstr,
                              const syn_doc_index *ix) {
    oc021_emitted seen;
    memset(&seen, 0, sizeof(seen));
    for (size_t i = 0; i < ctx->surface->exports.n; i++) {
        const oc_export_rec *e = &ctx->surface->exports.items[i];
        if (strcmp(e->path, file->path) != 0 || e->from_all)
            continue; /* another file's record, or the __all__ list anchor */
        if (!syn_def_has_line(defs, e->line))
            continue; /* not a definition kind: outside the rule's contract */
        if (syn_doc_above(ctx, &defs->decors, ix, (uint32_t)e->line))
            continue; /* documented: the gap above ends a comment */
        if (syn_def_has_line(docstr, e->line))
            continue; /* documented: the python docstring (the language's own convention) */
        if (oc021_seen(&seen, (uint32_t)e->line))
            continue; /* the default/named twin already fired for this line */
        char *msg = oc_arena_sprintf(
            ctx->arena, "Exported function '%s' has no doc comment in the gap above its definition",
            e->name ? e->name : "?");
        if (!msg) {
            oc_status_set(st, OC_ERR_ALLOC, "out of memory formatting finding");
            return 0;
        }
        syn_loc at = {(size_t)e->line, 1, (size_t)e->line, e->name};
        if (!syn_finding_at(ctx, st, "OC021", "missing-doc-export", OC_SEV_WARN, &at, msg))
            return 0;
    }
    return 1;
}

static oc_code run_missing_doc_export(const oc_pass_ctx *ctx, oc_status *st) {
    if (!ctx->surface || !ctx->syn || !ctx->pack)
        return OC_OK; /* no exports, no tree, or no pack: no input, no guess */
    const syn_lang *L = syn_lang_for(ctx->pack->grammar);
    if (!L)
        return OC_OK;
    const oc_node *file = &ctx->graph->nodes[ctx->file_id];
    syn_def_map defs;
    memset(&defs, 0, sizeof(defs));
    if (!syn_walk(ctx, st, L, oc_syn_root(ctx->syn), syn_def_collect, &defs)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory collecting definitions");
        return OC_ERR_ALLOC;
    }
    syn_def_map docstr;
    memset(&docstr, 0, sizeof(docstr));
    if (strcmp(ctx->pack->grammar, "python") == 0 &&
        !syn_walk(ctx, st, L, oc_syn_root(ctx->syn), oc021_docstr_collect, &docstr)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory collecting docstrings");
        return OC_ERR_ALLOC;
    }
    syn_doc_index ix;
    syn_doc_index_build(ctx, ctx->arena, &ix);
    if (!oc021_scan_exports(ctx, st, file, &defs, &docstr, &ix))
        return OC_ERR_ALLOC;
    oc_status_clear(st);
    return OC_OK;
}

const oc_pass oc_pass_missing_doc_export = {
    "OC021",
    "missing-doc-export",
    OC_SEV_WARN,
    "an exported (surface) function or method carries no doc comment in the gap above its "
    "definition",
    run_missing_doc_export,
};
