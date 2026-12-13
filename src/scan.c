#include "oc/scan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oc/buildtag.h"
#include "oc/coverage.h"
#include "oc/discover.h"
#include "oc/dup.h"
#include "oc/finding.h"
#include "oc/graph.h"
#include "oc/imports.h"
#include "oc/pack.h"
#include "oc/parser.h"
#include "oc/pass.h"
#include "oc/sha256.h"
#include "oc/spine.h"
#include "oc/supply.h"
#include "oc/surface.h"
#include "oc/syn.h"
#include "oc/triage.h"
#if defined(OC_EMBED_OMNIDECIDE)
#include "oc/triage_embed.h"
#endif

/*
 * The full analysis pipeline, exactly as `oc check` ran it through
 * Sprint 3 (moved verbatim, Sprint 4). One scan, three consumers:
 * `oc check` renders it as JSON/human; `oc lsp` publishes diagnostics
 * and document symbols; `oc mcp` serves findings queries. The pipeline
 * is the single source of analysis truth (plan Ch4).
 */

typedef struct scan_impl {
    oc_parser *parser;
    oc_pack_set packs;
    oc_path_vec files;
    /* SPRINT-21: the routed pack per discovered file (parallel to
     * files.items; NULL where the file was skipped). The pass loop MUST
     * see the same routing the parse loop used -- re-matching by
     * extension would resurrect the .h ambiguity the routing resolved. */
    const oc_pack **routed;
    oc_import_vec imports;
    oc_bind_vec binds;
    oc_export_vec exports;
    oc_hint_vec hints;
    oc_coverage cov; /* loaded only when options carry coverage files */
    int have_cov;
    /* WBS 4.2: raw sources kept alive for OC011 (secret scanning), one
     * entry per DISCOVERED file (NULL when the file was skipped), freed
     * at cleanup. Also the parsed manifests + vendored OSV snapshot. */
    char **sources;
    size_t *source_lens;
    /* SPRINT-27 W2: the kept parse trees of the CLEANLY parsed files
     * (one per discovered file; NULL where the file was skipped or
     * parsed dirty), freed at cleanup. The syntax-fact channel's
     * backing store -- see oc/syn.h. */
    void **trees;
    oc_manifest_vec manifests;
    oc_manifest_skip_vec skips;
    oc_osv_snapshot osv;
    int have_osv;
} scan_impl;

/* Internal growable parse-error vec (BUG-1 fix, moved from cmd_check). */
typedef struct parse_err_rec {
    const char *file;
    size_t error_nodes;
    size_t first_line;
    size_t first_col;
} parse_err_rec;

typedef struct parse_err_vec {
    parse_err_rec *items;
    size_t n;
    size_t cap;
} parse_err_vec;

static int parse_err_push(parse_err_vec *v, const char *file, size_t error_nodes, size_t first_line,
                          size_t first_col) {
    if (v->n == v->cap) {
        size_t ncap = v->cap ? v->cap * 2 : 8;
        parse_err_rec *grown = (parse_err_rec *)realloc(v->items, ncap * sizeof(*grown));
        if (!grown)
            return 0;
        v->items = grown;
        v->cap = ncap;
    }
    v->items[v->n].file = file;
    v->items[v->n].error_nodes = error_nodes;
    v->items[v->n].first_line = first_line;
    v->items[v->n].first_col = first_col;
    v->n++;
    return 1;
}

/* Counts measurable functions for the coverage meta block. */
static void count_functions(const oc_graph *g, const oc_coverage *cov, size_t *total,
                            size_t *measured) {
    *total = 0;
    *measured = 0;
    for (size_t i = 0; i < g->n_nodes; i++) {
        const oc_node *n = &g->nodes[i];
        if (n->kind != OC_NODE_FUNCTION)
            continue;
        (*total)++;
        if (!cov)
            continue;
        size_t anchors = 0, covered = 0;
        if (oc_coverage_lookup(cov, n->path, n->def_start_line, n->def_end_line, &anchors,
                               &covered) &&
            anchors > 0)
            (*measured)++;
    }
}

/* (SPRINT-26) The measured-function test for the CRAP leaderboard: a
 * function node with nonzero complexity, coverage found, and at least
 * one coverage anchor. `anchors_out`/`covered_out` (nullable) receive
 * the coverage numbers for the caller's CRAP arithmetic. Shared by the
 * count and fill passes (the duplicated filter loops collapsed here). */
static int leaderboard_is_measured(const oc_node *nd, const oc_coverage *cov, size_t *anchors_out,
                                   size_t *covered_out) {
    size_t anchors = 0, covered = 0;
    if (nd->kind != OC_NODE_FUNCTION || nd->complexity == 0)
        return 0;
    if (!oc_coverage_lookup(cov, nd->path, nd->def_start_line, nd->def_end_line, &anchors,
                            &covered))
        return 0;
    if (anchors == 0)
        return 0;
    if (anchors_out)
        *anchors_out = anchors;
    if (covered_out)
        *covered_out = covered;
    return 1;
}

/* (SPRINT-26) Insertion sort of the measured-function entries: crap
 * desc, then path asc, then line asc (deterministic ties). */
static void leaderboard_sort(oc_crap_entry *all, size_t n) {
    for (size_t i = 1; i < n; i++) {
        oc_crap_entry tmp = all[i];
        size_t j = i;
        while (j > 0 && (all[j - 1].crap < tmp.crap ||
                         (all[j - 1].crap == tmp.crap && (strcmp(all[j - 1].path, tmp.path) > 0 ||
                                                          (strcmp(all[j - 1].path, tmp.path) == 0 &&
                                                           all[j - 1].line > tmp.line))))) {
            all[j] = all[j - 1];
            j--;
        }
        all[j] = tmp;
    }
}

/* CRAP leaderboard (WBS 4.3, M4 criterion 1): every MEASURED function
 * with computed complexity ranked by CRAP desc, ties by (path asc, line
 * asc); top OC_CRAP_LEADERBOARD_TOP rows kept. Entries point into the
 * graph's arena strings -- no copying. Returns 0 on OOM. */
static int build_leaderboard(oc_scan_result *res, const oc_coverage *cov, oc_arena *a) {
    const oc_graph *g = &res->graph;
    size_t n = 0;
    for (size_t i = 0; i < g->n_nodes; i++) {
        if (leaderboard_is_measured(&g->nodes[i], cov, NULL, NULL))
            n++;
    }
    if (n == 0)
        return 1;
    oc_crap_entry *all = (oc_crap_entry *)malloc(n * sizeof(*all));
    if (!all)
        return 0;
    size_t w = 0;
    for (size_t i = 0; i < g->n_nodes; i++) {
        const oc_node *nd = &g->nodes[i];
        size_t anchors = 0, covered = 0;
        if (!leaderboard_is_measured(nd, cov, &anchors, &covered))
            continue;
        size_t pct = covered * 100 / anchors;
        oc_crap_entry *e = &all[w++];
        e->path = nd->path;
        e->line = nd->decl_line;
        e->symbol = nd->name;
        e->complexity = nd->complexity;
        e->cov_pct = pct;
        e->crap = nd->complexity * nd->complexity * (100 - pct) / 100 + nd->complexity;
    }
    /* crap desc, then path asc, then line asc (deterministic ties). */
    leaderboard_sort(all, w);
    size_t keep = w < OC_CRAP_LEADERBOARD_TOP ? w : OC_CRAP_LEADERBOARD_TOP;
    oc_crap_entry *lb = (oc_crap_entry *)oc_arena_alloc(a, keep * sizeof(*lb));
    if (!lb) {
        free(all);
        return 0;
    }
    memcpy(lb, all, keep * sizeof(*lb));
    free(all);
    res->leaderboard = lb;
    res->n_leaderboard = keep;
    return 1;
}

/* Files-vec index of a path (the vec is sorted+deduped): binary search;
 * (size_t)-1 when absent. */
static size_t files_index(const oc_path_vec *files, const char *path) {
    size_t lo = 0, hi = files->n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = strcmp(files->items[mid], path);
        if (c == 0)
            return mid;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return (size_t)-1;
}

/* (SPRINT-26) Heap-allocate + initialize the scan arena and publish it
 * on the result. Returns OC_ERR_ALLOC (st set) on failure; nothing else
 * exists yet, so the caller returns directly. */
static oc_code scan_arena_new(oc_scan_result *res, oc_status *st) {
    oc_arena *arena = (oc_arena *)malloc(sizeof(*arena));
    if (!arena) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory allocating scan arena");
        return OC_ERR_ALLOC;
    }
    oc_arena_init(arena);
    res->arena = arena;
    res->_impl = NULL;
    return OC_OK;
}

/* (SPRINT-26) Zero-allocate the scan_impl state. NULL on failure; the
 * caller performs the arena teardown and status set exactly as the
 * original inline branch did. */
static scan_impl *scan_impl_new(void) {
    return (scan_impl *)calloc(1, sizeof(scan_impl));
}

/* (SPRINT-26) Initialize the impl vecs and every result field the zeroed
 * memset cannot fully set up (graph/findings init, the triage / brain /
 * kernel placeholder strings). */
static void scan_state_reset(oc_scan_result *res, scan_impl *impl, oc_arena *arena) {
    oc_paths_init(&impl->files);
    oc_imports_init(&impl->imports);
    oc_surface_binds_init(&impl->binds);
    oc_surface_exports_init(&impl->exports);
    oc_surface_hints_init(&impl->hints);
    oc_coverage_init(&impl->cov);
    oc_packs_init(&impl->packs, arena);
    oc_manifests_init(&impl->manifests);
    oc_manifest_skips_init(&impl->skips);
    oc_osv_init(&impl->osv);

    oc_graph_init(&res->graph, arena);
    oc_findings_init(&res->findings);
    res->parse_errors = NULL;
    res->n_parse_errors = 0;
    res->files_analyzed = 0;
    res->files_skipped = 0;
    res->build_tag_excluded = 0;
    memset(&res->dstats, 0, sizeof(res->dstats));
    res->functions_total = 0;
    res->functions_measured = 0;
    memset(&res->triage, 0, sizeof(res->triage));
    snprintf(res->triage.provider, sizeof(res->triage.provider), "none");
    snprintf(res->triage.reason, sizeof(res->triage.reason), "triage not requested (--triage)");
    memset(&res->brain, 0, sizeof(res->brain));
    snprintf(res->brain.reason, sizeof(res->brain.reason), "brain not requested (--triage-brain)");
    res->brain.epoch = -1;
    memset(&res->kernel_files, 0, sizeof(res->kernel_files));
    snprintf(res->kernel_files.reason, sizeof(res->kernel_files.reason),
             "kernel files not requested (--triage-lexicon / --triage-model)");
    res->backend = "tree-sitter";
    res->packs = NULL;
    res->dup = NULL;
    res->cov = NULL;
    res->_impl = impl;
}

/* (SPRINT-26) Fold the header-routing reason into the report counters
 * (SPRINT-21: the routing is never silent). */
static void scan_route_reason_count(oc_scan_result *res, oc_route_reason reason) {
    switch (reason) {
    case OC_ROUTE_H_SNIFF_CPP:
        res->h_sniffed_cpp++;
        break;
    case OC_ROUTE_H_SNIFF_C:
        res->h_sniffed_c++;
        break;
    case OC_ROUTE_H_DEFAULT_CPP:
        res->h_default_cpp++;
        break;
    case OC_ROUTE_H_DEFAULT_C:
        res->h_default_c++;
        break;
    case OC_ROUTE_EXT:
        break;
    default:
        break; /* the recorded counters are exhaustive; unknown stays a no-op */
    }
}

/* (SPRINT-26) Per-file body of the parse loop: route the pack, apply
 * the Go build-constraint filter, store the raw source, parse, and
 * record (never abort on) parse diagnostics. `data` is helper-owned
 * until stored into impl->sources; the skip paths free it exactly as
 * the original inline body did. Returns the pipeline oc_code. */
/* (SPRINT-26) The parse call for one routed file: fills the parser
 * input/out, runs the parser, counts the analyzed file, and records
 * (never aborts on) the per-file parse diagnostics. Extracted verbatim
 * from scan_file_process; `st` carries the failure when OC_OK is not
 * returned. */
static oc_code scan_parse_one(scan_impl *impl, oc_scan_result *res, parse_err_vec *pev, size_t i,
                              const oc_pack *pack, size_t *analyzed, oc_status *st) {
    oc_parser_input in;
    memset(&in, 0, sizeof(in));
    in.path = impl->files.items[i];
    in.source = impl->sources[i];
    in.len = impl->source_lens[i];
    in.grammar = pack->grammar;
    oc_parse_out out;
    memset(&out, 0, sizeof(out));
    out.imports = &impl->imports;
    out.binds = &impl->binds;
    out.exports = &impl->exports;
    out.hints = &impl->hints;
    out.keep_tree_out = &impl->trees[i]; /* SPRINT-27: the syn channel */
    oc_code prc = oc_parser_parse_file(impl->parser, &in, &res->graph, &out, st);
    if (prc != OC_OK)
        return st->code;
    (*analyzed)++;
    if (out.diag.had_error && !parse_err_push(pev, impl->files.items[i], out.diag.error_nodes,
                                              out.diag.first_line, out.diag.first_col)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory recording parse errors");
        return OC_ERR_ALLOC;
    }
    return OC_OK;
}

static oc_code scan_file_process(scan_impl *impl, oc_scan_result *res, oc_arena *arena,
                                 parse_err_vec *pev, size_t i, size_t *analyzed, size_t *skipped,
                                 oc_status *st) {
    const oc_pack *pack = oc_packs_match_path(&impl->packs, impl->files.items[i]);
    if (!pack) {
        (*skipped)++;
        return OC_OK;
    }
    char *data = NULL;
    size_t len = 0;
    if (oc_read_file(impl->files.items[i], &data, &len, st) != OC_OK)
        return st->code;
    /* SPRINT-21: the C/C++ header routing. Cheap extension match ran
     * above; the .h overlap between the c and cpp packs re-routes
     * through the content sniff + project-root default, counted for the
     * report's header_routing meta block (never silent). */
    oc_route_reason reason = OC_ROUTE_EXT;
    pack = oc_packs_route_source(&impl->packs, impl->files.items[i], data, len,
                                 (const char *const *)impl->files.items, impl->files.n, arena,
                                 &reason);
    if (!pack) {
        free(data);
        (*skipped)++;
        return OC_OK;
    }
    impl->routed[i] = pack;
    scan_route_reason_count(res, reason);
    /* Go build-constraint filter (SPRINT-14, docs/LANGUAGES.md §Go.8):
     * a file whose pack-declared constraint evaluates false leaves the
     * analyzed set. Excluded, counted in the report meta -- never
     * silent. */
    if (pack->build_goos &&
        oc_go_buildtag_excluded(data, len, pack->build_goos, pack->build_goarch,
                                pack->build_compiler, pack->build_cgo,
                                (const char *const *)pack->build_tags, pack->n_build_tags)) {
        free(data);
        res->build_tag_excluded++;
        return OC_OK;
    }
    impl->sources[i] = data;
    impl->source_lens[i] = len;
    return scan_parse_one(impl, res, pev, i, pack, analyzed, st);
}

/* (SPRINT-26) Pipeline phase 1: packs -> discover -> parse. Fills the
 * file list, routed-pack table, raw sources, and the graph's parse
 * products; records (never aborts on) per-file parse diagnostics in
 * pev. Returns the pipeline oc_code (st set on failure). */
static oc_code scan_parse_all(const oc_scan_options *opt, scan_impl *impl, oc_scan_result *res,
                              oc_arena *arena, parse_err_vec *pev, oc_status *st) {
    if (oc_packs_load_dir(&impl->packs, opt->packs_dir, st) != OC_OK)
        return st->code;
    res->packs = &impl->packs;
    if (oc_discover_files(opt->paths, opt->n_paths, &impl->packs, arena, &impl->files, &res->dstats,
                          st) != OC_OK)
        return st->code;
    impl->parser = oc_parser_new(arena, st);
    if (!impl->parser)
        return st->code;
    size_t analyzed = 0, skipped = 0;
    /* Raw sources stay alive for OC011 (one entry per discovered file;
     * NULL where the file was skipped). Freed after the pass loop. */
    impl->sources = (char **)calloc(impl->files.n ? impl->files.n : 1, sizeof(char *));
    impl->source_lens = (size_t *)calloc(impl->files.n ? impl->files.n : 1, sizeof(size_t));
    impl->routed = (const oc_pack **)calloc(impl->files.n ? impl->files.n : 1, sizeof(oc_pack *));
    impl->trees = (void **)calloc(impl->files.n ? impl->files.n : 1, sizeof(void *));
    if (!impl->sources || !impl->source_lens || !impl->routed || !impl->trees) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory tracking file sources");
        return OC_ERR_ALLOC;
    }
    for (size_t i = 0; i < impl->files.n; i++) {
        oc_code rc = scan_file_process(impl, res, arena, pev, i, &analyzed, &skipped, st);
        if (rc != OC_OK)
            return rc;
    }
    res->files_analyzed = analyzed;
    res->files_skipped = skipped;
    return OC_OK;
}

/* (SPRINT-26) Coverage composition (CRAP-ms): fail loud on unusable
 * input. OC_OK when no coverage files were requested. */
static oc_code scan_coverage_load(const oc_scan_options *opt, scan_impl *impl, oc_scan_result *res,
                                  oc_arena *arena, oc_status *st) {
    if (opt->n_coverage == 0)
        return OC_OK;
    if (oc_coverage_load(&impl->cov, opt->coverage, opt->n_coverage, arena, st) != OC_OK)
        return st->code;
    impl->have_cov = 1;
    res->cov = &impl->cov;
    return OC_OK;
}

/* (SPRINT-26) Mark coverage matches on the graph (runs right after the
 * surface build, the original ordering). */
static void scan_coverage_mark(scan_impl *impl, const oc_graph *g) {
    if (impl->have_cov)
        oc_coverage_mark_matches(&impl->cov, g);
}

/* (SPRINT-26) Pipeline phase: run the enabled passes per analyzed file
 * node (union resolution happens via pack ids). */
static oc_code scan_run_passes(const oc_scan_options *opt, scan_impl *impl, oc_scan_result *res,
                               oc_arena *arena, const oc_surface *surface, const oc_dup_index *dup,
                               oc_status *st) {
    for (size_t i = 0; i < res->graph.n_nodes; i++) {
        if (res->graph.nodes[i].kind != OC_NODE_FILE)
            continue;
        size_t fi = files_index(&impl->files, res->graph.nodes[i].path);
        /* SPRINT-21: the pass loop sees the ROUTED pack (the parse
         * loop's decision), never a fresh extension match -- the .h
         * routing must be one decision per file for the whole scan. */
        const oc_pack *pack = (fi != (size_t)-1 && impl->routed)
                                  ? impl->routed[fi]
                                  : oc_packs_match_path(&impl->packs, res->graph.nodes[i].path);
        if (!pack)
            continue;
        oc_doc *doc = oc_graph_doc(&res->graph, (oc_node_id)i);
        oc_pass_ctx ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.graph = &res->graph;
        ctx.file_id = (oc_node_id)i;
        ctx.doc = doc;
        ctx.pack = pack;
        ctx.config = opt->cfg;
        ctx.arena = arena;
        ctx.out = &res->findings;
        ctx.surface = surface;
        ctx.coverage = impl->have_cov ? &impl->cov : NULL;
        ctx.dup = dup;
        if (fi != (size_t)-1) {
            ctx.source = impl->sources[fi];
            ctx.source_len = impl->source_lens[fi];
            ctx.syn = impl->trees[fi]; /* SPRINT-27: the syn channel */
        }
        for (size_t j = 0; j < pack->n_passes; j++) {
            const oc_pass *pass = oc_pass_lookup(pack->passes[j]);
            if (!pass) {
                fprintf(stderr,
                        "omnicheck: warning: pack '%s' enables unknown pass "
                        "'%s' (ignored)\n",
                        pack->id, pack->passes[j]);
                continue;
            }
            oc_code prc = pass->run(&ctx, st);
            if (prc != OC_OK)
                return st->code;
        }
    }
    return OC_OK;
}

/* (SPRINT-26) Supply tier load (WBS 4.2): vendored OSV snapshot +
 * manifests found in the analyzed tree + the named manifest skips.
 * Fail loud on unusable input. Returns the pipeline oc_code. */
static oc_code scan_supply_load(const oc_scan_options *opt, scan_impl *impl, oc_scan_result *res,
                                oc_arena *arena, oc_status *st) {
    if (opt->osv_snapshot) {
        if (oc_osv_load(&impl->osv, opt->osv_snapshot, arena, st) != OC_OK)
            return st->code;
        impl->have_osv = 1;
        res->osv_snapshot_date = impl->osv.snapshot_date;
    }
    if (oc_supply_load_manifests_ex(&impl->manifests, &impl->skips,
                                    (const char *const *)impl->files.items, impl->files.n, arena,
                                    st) != OC_OK)
        return st->code;
    res->manifests_scanned = impl->manifests.n;
    /* BUGFIX N-2: expose the recorded manifest skips (named, never
     * silent) to the report meta. Arena-owned parallel arrays. */
    res->manifests_skipped = impl->skips.n;
    if (impl->skips.n > 0) {
        const char **sf = (const char **)oc_arena_alloc(arena, impl->skips.n * sizeof(*sf));
        const char **sr = (const char **)oc_arena_alloc(arena, impl->skips.n * sizeof(*sr));
        if (!sf || !sr) {
            oc_status_set(st, OC_ERR_ALLOC, "out of memory recording manifest skips");
            return OC_ERR_ALLOC;
        }
        for (size_t s = 0; s < impl->skips.n; s++) {
            sf[s] = impl->skips.items[s].path;
            sr[s] = impl->skips.items[s].reason;
        }
        res->manifest_skip_files = sf;
        res->manifest_skip_reasons = sr;
    }
    return OC_OK;
}

/* (SPRINT-27) the manifest-tier owner pack for an ecosystem: the pack
 * that supplies the manifest-pass enablement (OC009/OC010/OC012/OC013
 * are gated by the OWNER pack's enabled_passes). crates -> rust and
 * packagist -> php join in SPRINT-27 -- the OC009/OC010 behavior is
 * unchanged (the passes key on the manifest's own ecosystem, and
 * every owner pack enables them). */
static const char *manifest_owner_pack(oc_ecosystem eco) {
    switch (eco) {
    case OC_ECO_NPM:
        return "ts-js";
    case OC_ECO_MAVEN:
        return "java";
    case OC_ECO_RUBYGEMS:
        return "ruby";
    case OC_ECO_CRATES:
        return "rust";
    case OC_ECO_PACKAGIST:
        return "php";
    default:
        return "python";
    }
}

/* The manifest-tier filter: OC009/OC010 (the supply tier) and, from
 * SPRINT-27, OC012/OC013 (the dependency-usage tier). Every other
 * pass stays out of the manifest tier (per-file passes run in
 * scan_run_passes). */
static int pass_is_manifest_tier(const char *id) {
    return strcmp(id, "OC009") == 0 || strcmp(id, "OC010") == 0 || strcmp(id, "OC012") == 0 ||
           strcmp(id, "OC013") == 0;
}

/* (SPRINT-26) Pipeline phase: manifest passes. Manifests run through
 * the pack that owns their ecosystem; the pack supplies the
 * manifest-tier enablement. Returns the pipeline oc_code. */
static oc_code scan_run_manifest_passes(const oc_scan_options *opt, scan_impl *impl,
                                        oc_scan_result *res, oc_arena *arena, oc_status *st) {
    for (size_t m = 0; m < impl->manifests.n; m++) {
        oc_manifest *man = &impl->manifests.items[m];
        const oc_pack *mp = oc_packs_find(&impl->packs, manifest_owner_pack(man->eco));
        if (!mp)
            continue;
        for (size_t j = 0; j < mp->n_passes; j++) {
            const oc_pass *pass = oc_pass_lookup(mp->passes[j]);
            if (!pass || !pass_is_manifest_tier(pass->id))
                continue;
            if (strcmp(pass->id, "OC009") == 0 && !impl->have_osv)
                continue; /* no snapshot: never guess, meta reports it */
            oc_pass_ctx mctx;
            memset(&mctx, 0, sizeof(mctx));
            mctx.graph = &res->graph;
            mctx.file_id = OC_NODE_INVALID;
            mctx.pack = mp;
            mctx.config = opt->cfg;
            mctx.arena = arena;
            mctx.out = &res->findings;
            mctx.manifest = man;
            mctx.osv = impl->have_osv ? &impl->osv : NULL;
            /* SPRINT-27: the raw import records (OC012/OC013 input). */
            mctx.imports = &impl->imports;
            oc_code prc = pass->run(&mctx, st);
            if (prc != OC_OK)
                return st->code;
        }
    }
    return OC_OK;
}

/* (SPRINT-26) T7: record the requested kernel resources' provenance
 * (path + content sha256) BEFORE the scan runs; a kernel refusal fails
 * loud inside triage (exit 2). Read failures are tolerated here (the
 * sha256 stays empty, as before). */
static void scan_kernel_files_record(const oc_scan_options *opt, oc_scan_result *res) {
    if (opt->n_triage_lexicons == 0 && (!opt->triage_model || !opt->triage_model[0]))
        return;
    memset(&res->kernel_files, 0, sizeof(res->kernel_files));
    res->kernel_files.requested = 1;
    size_t nl =
        opt->n_triage_lexicons < OC_MAX_KERNEL_FILES ? opt->n_triage_lexicons : OC_MAX_KERNEL_FILES;
    res->kernel_files.n_lexicons = nl;
    for (size_t i = 0; i < nl; i++) {
        snprintf(res->kernel_files.lexicons[i].path, sizeof(res->kernel_files.lexicons[i].path),
                 "%s", opt->triage_lexicons[i]);
        char *data = NULL;
        size_t dlen = 0;
        oc_status hst;
        oc_status_clear(&hst);
        if (oc_read_file(opt->triage_lexicons[i], &data, &dlen, &hst) == OC_OK) {
            oc_sha256_hex((const unsigned char *)data, dlen, res->kernel_files.lexicons[i].sha256);
        }
        free(data);
    }
    if (opt->triage_model && opt->triage_model[0]) {
        res->kernel_files.model_requested = 1;
        snprintf(res->kernel_files.model.path, sizeof(res->kernel_files.model.path), "%s",
                 opt->triage_model);
        char *data = NULL;
        size_t dlen = 0;
        oc_status hst;
        oc_status_clear(&hst);
        if (oc_read_file(opt->triage_model, &data, &dlen, &hst) == OC_OK) {
            oc_sha256_hex((const unsigned char *)data, dlen, res->kernel_files.model.sha256);
        }
        free(data);
    }
#if defined(OC_EMBED_OMNIDECIDE)
    oc_triage_embed_set_kernel_files(opt->triage_lexicons, nl, opt->triage_model);
#endif
}

/* (SPRINT-26) Triage (T1/T2/T4): rank the findings, then attach the
 * explain channels and consult the brain memory, each advisory step
 * after ranking so it can only annotate, never re-rank. Returns the
 * pipeline oc_code. */
static oc_code scan_triage_run(const oc_scan_options *opt, oc_scan_result *res, oc_status *st) {
    if (!opt->want_triage)
        return OC_OK;
    oc_code trc = opt->want_triage_embedded
                      ? oc_triage_rank_findings_mode(&res->findings, &res->triage, st,
                                                     OC_TRIAGE_MODE_EMBEDDED)
                      : oc_triage_rank_findings(&res->findings, &res->triage, st);
    if (trc != OC_OK)
        return st->code;
    /* T1: attach the 9 rationale channels (fail-open; after ranking
     * so the explain pass can never touch rank arithmetic). */
    if (opt->want_triage_explain) {
        oc_code exc = oc_triage_explain_attach(&res->findings, &res->triage, st);
        if (exc != OC_OK)
            return st->code;
    }
    /* T4: consult the brain memory (advisory, fail-open; after
     * ranking so it can only annotate, never re-rank the kernel's
     * own triage_rank). */
    if (opt->want_triage_brain) {
        memset(&res->brain, 0, sizeof(res->brain));
        snprintf(res->brain.reason, sizeof(res->brain.reason),
                 "brain not requested (--triage-brain)");
        res->brain.epoch = -1;
        oc_code brc = oc_brain_adjust_findings(&res->findings, &res->brain, st);
        if (brc != OC_OK)
            return st->code;
    }
    return OC_OK;
}

/* (SPRINT-26) T7: honest applied counters from the embedded responder. */
static void scan_kernel_files_apply(oc_scan_result *res) {
    if (!res->kernel_files.requested)
        return;
#if defined(OC_EMBED_OMNIDECIDE)
    res->kernel_files.lexicons_applied = oc_triage_embed_lexicons_applied();
    res->kernel_files.model_applied = oc_triage_embed_model_applied();
#endif
    snprintf(res->kernel_files.reason, sizeof(res->kernel_files.reason), "ok");
}

/* (SPRINT-26) CRAP leaderboard composition (only when coverage was
 * composed). Returns the pipeline oc_code. */
static oc_code scan_leaderboard_build(const scan_impl *impl, oc_scan_result *res, oc_arena *arena,
                                      oc_status *st) {
    if (impl->have_cov && !build_leaderboard(res, &impl->cov, arena)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory building CRAP leaderboard");
        return OC_ERR_ALLOC;
    }
    return OC_OK;
}

/* (SPRINT-26) Publish the named parse-error records. */
static oc_code scan_publish_parse_errors(oc_scan_result *res, const parse_err_vec *pev,
                                         oc_status *st) {
    if (pev->n == 0)
        return OC_OK;
    res->parse_errors = (oc_scan_parse_error *)malloc(pev->n * sizeof(oc_scan_parse_error));
    if (!res->parse_errors) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory publishing parse errors");
        return OC_ERR_ALLOC;
    }
    res->n_parse_errors = pev->n;
    for (size_t i = 0; i < pev->n; i++) {
        res->parse_errors[i].file = pev->items[i].file;
        res->parse_errors[i].error_nodes = pev->items[i].error_nodes;
        res->parse_errors[i].first_line = pev->items[i].first_line;
        res->parse_errors[i].first_column = pev->items[i].first_col;
    }
    return OC_OK;
}

/* (SPRINT-26) Pipeline phase 2: everything derived from the fully
 * parsed graph, in the original order -- import-edge resolution, the
 * coverage load + marking, the module surface (usage marking + entry
 * classification, OC005/006), the duplication index (OC008, WBS 2.4; a
 * build failure is a hard tool error -- never silence), the
 * function-count mirrors, and the pass registry run. Extracted verbatim
 * from oc_scan_run; the surface and dup products ride on res->_impl's
 * scan_impl so the cleanup path stays the caller's. */
static oc_code scan_graph_products(const oc_scan_options *opt, scan_impl *impl, oc_scan_result *res,
                                   oc_arena *arena, oc_status *st) {
    oc_code rc;
    /* Resolve import records into edges now that every file is a node:
     * an edge therefore always means "target is part of this analysis".
     * Roots bound the tsconfig alias search and the Python
     * absolute-import search; the hints carry the Kotlin declared
     * facts (SPRINT-22). */
    long n_edges = oc_imports_resolve_ex_hints(&res->graph, &impl->imports, arena, opt->paths,
                                               opt->n_paths, &impl->hints);
    if (n_edges < 0) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory resolving imports");
        return OC_ERR_ALLOC;
    }

    rc = scan_coverage_load(opt, impl, res, arena, st);
    if (rc != OC_OK)
        return rc;

    /* Module surface: usage marking + entry classification (OC005/006). */
    oc_surface *surface =
        oc_surface_build(arena, &res->graph, &impl->binds, &impl->exports, &impl->hints, opt->paths,
                         opt->n_paths, &impl->packs, st);
    if (!surface)
        return st->code;
    scan_coverage_mark(impl, &res->graph);

    /* Duplication index (OC008, WBS 2.4): built once from the analyzed
     * file set, attached to the pass context like surface/coverage. A
     * build failure is a hard tool error -- never silence. */
    oc_dup_index *dup = oc_dup_build(&res->graph, opt->cfg, arena, st);
    if (!dup)
        return st->code;
    res->dup = dup;

    /* res->cov mirrors have_cov (set by scan_coverage_load), i.e. the
     * same pointer the original ternary produced. */
    count_functions(&res->graph, res->cov, &res->functions_total, &res->functions_measured);

    return scan_run_passes(opt, impl, res, arena, surface, dup, st);
}

/* (SPRINT-26) Pipeline phase 3, the report-facing tail in the original
 * order: the supply tier (vendored OSV snapshot + manifests), the
 * manifest passes (OC009/OC010), the CRAP leaderboard, the kernel-file
 * mirroring around triage, and the deterministic findings sort.
 * Extracted verbatim from oc_scan_run; state rides on impl/res so the
 * cleanup path stays the caller's. */
static oc_code scan_report_phase(const oc_scan_options *opt, scan_impl *impl, oc_scan_result *res,
                                 oc_arena *arena, oc_status *st) {
    oc_code rc = scan_supply_load(opt, impl, res, arena, st);
    if (rc != OC_OK)
        return rc;
    rc = scan_run_manifest_passes(opt, impl, res, arena, st);
    if (rc != OC_OK)
        return rc;
    rc = scan_leaderboard_build(impl, res, arena, st);
    if (rc != OC_OK)
        return rc;
    scan_kernel_files_record(opt, res);
    rc = scan_triage_run(opt, res, st);
    if (rc != OC_OK)
        return rc;
    /* SPRINT-28: the spine gate (dismiss receipts; independent of
     * triage -- annotations only, before the deterministic sort). */
    if (opt->want_spine_gate) {
        oc_code grc = oc_spine_gate_apply(opt->spine_file, &res->findings, &res->spine, st);
        if (grc != OC_OK)
            return st->code;
    }
    /* SPRINT-29 D: the baseline ratchet (fail-closed; annotations only,
     * before the deterministic sort). */
    if (opt->baseline_file) {
        oc_code brc =
            oc_scan_baseline_apply(opt->baseline_file, &res->findings, &res->baseline, st);
        if (brc != OC_OK)
            return st->code;
    }
    scan_kernel_files_apply(res);
    /* Guardrail: sort AFTER triage so report order stays deterministic. */
    oc_findings_sort(&res->findings);
    return OC_OK;
}

/* The scan pipeline: discover, parse, resolve, surface, coverage, passes, triage -- everything
 * zeroed first so two in-process scans produce identical bytes. */
oc_code oc_scan_run(const oc_scan_options *opt, oc_scan_result *res, oc_status *st) {
    /* Initialize EVERYTHING zeroed first, then run the per-field inits
     * that need real work. Field-by-field init alone missed every field
     * added after Sprint 4 -- the fuzz harness caught report bytes
     * differing between two in-process scans (Sprint 0 BUG-1 lesson). */
    memset(res, 0, sizeof(*res));
    parse_err_vec pev;
    memset(&pev, 0, sizeof(pev));
    oc_code rc = scan_arena_new(res, st);
    if (rc != OC_OK)
        return rc;
    scan_impl *impl = scan_impl_new();
    if (!impl) {
        oc_arena_destroy(res->arena);
        free(res->arena);
        res->arena = NULL; /* destroy stays safe */
        oc_status_set(st, OC_ERR_ALLOC, "out of memory allocating scan state");
        return OC_ERR_ALLOC;
    }
    scan_state_reset(res, impl, res->arena);

    rc = scan_parse_all(opt, impl, res, res->arena, &pev, st);
    if (rc != OC_OK)
        goto cleanup;

    rc = scan_graph_products(opt, impl, res, res->arena, st);
    if (rc != OC_OK)
        goto cleanup;

    rc = scan_report_phase(opt, impl, res, res->arena, st);
    if (rc != OC_OK)
        goto cleanup;

    rc = scan_publish_parse_errors(res, &pev, st);
    if (rc != OC_OK)
        goto cleanup;

cleanup:
    free(pev.items);
    if (rc != OC_OK)
        oc_scan_result_destroy(res);
    return rc;
}

/* Releases every resource a scan run owns (sources, packs, coverage, imports, surface, the dup
 * index and the arena). */
void oc_scan_result_destroy(oc_scan_result *res) {
    if (!res)
        return;
    scan_impl *impl = (scan_impl *)res->_impl;
    if (impl) {
        oc_surface_exports_destroy(&impl->exports);
        oc_surface_binds_destroy(&impl->binds);
        oc_surface_hints_destroy(&impl->hints);
        oc_coverage_destroy(&impl->cov);
        oc_imports_destroy(&impl->imports);
        oc_packs_destroy(&impl->packs);
        free(impl->routed);
        if (impl->sources) {
            /* BEFORE paths_destroy: files.n is the length of the source
             * parallel arrays and paths_destroy resets it to zero. */
            for (size_t i = 0; i < impl->files.n; i++)
                free(impl->sources[i]);
            free(impl->sources);
            free(impl->source_lens);
        }
        if (impl->trees) {
            /* the kept parse trees (the SPRINT-27 syn channel); the
             * same files.n-length parallel discipline as sources */
            for (size_t i = 0; i < impl->files.n; i++) {
                if (impl->trees[i])
                    oc_syn_tree_free(impl->trees[i]);
            }
            free(impl->trees);
        }
        oc_paths_destroy(&impl->files);
        oc_manifests_destroy(&impl->manifests);
        oc_manifest_skips_destroy(&impl->skips);
        oc_osv_destroy(&impl->osv);
        oc_parser_free(impl->parser);
        free(impl);
    }
    free(res->parse_errors);
    res->parse_errors = NULL;
    res->n_parse_errors = 0;
    oc_findings_destroy(&res->findings);
    oc_graph_destroy(&res->graph);
    if (res->arena) {
        oc_arena_destroy(res->arena); /* LAST: holds strings freed above */
        free(res->arena);
        res->arena = NULL;
    }
    res->packs = NULL;
    res->dup = NULL;
    res->cov = NULL;
    res->_impl = NULL;
}
