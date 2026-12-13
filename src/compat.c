#include "oc/compat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oc/discover.h"
#include "oc/graph.h"
#include "oc/imports.h"
#include "oc/pack.h"
#include "oc/parser.h"
#include "oc/surface.h"

/* SPRINT-30 W4 dogfood: the repeated literals this file's gate named. */
static const char *const MSG_CHANGED_PARAM_COUNT = "changed-param-count";

/* One analyzed side of the diff: the file set, the parsed graph (for
 * function nodes) and the export records. All arena-owned. Paths are
 * compared RELATIVE to the side's analysis root, so v1/ and v2/ trees
 * diff by their contents, not by the root directory name. */
typedef struct compat_side {
    const char *root;
    size_t root_len;
    oc_graph graph;
    oc_path_vec files;
    oc_bind_vec binds;
    oc_export_vec exports;
    oc_hint_vec hints;
    /* SPRINT-17 (B3): grammar id per analyzed file (from the pack
     * match), driving the per-language signature policy. Heap arrays,
     * path strings point into s->files, grammar ids into the pack set
     * (both alive for the whole run). */
    const char **gram_paths;
    const char **gram_ids;
    size_t n_grams, cap_grams;
} compat_side;

static void side_init(compat_side *s) {
    memset(s, 0, sizeof(*s));
    /* graph is initialized in side_build, where the arena is known */
    oc_paths_init(&s->files);
    oc_surface_binds_init(&s->binds);
    oc_surface_exports_init(&s->exports);
    oc_surface_hints_init(&s->hints);
}

static void side_destroy(compat_side *s) {
    oc_surface_exports_destroy(&s->exports);
    oc_surface_binds_destroy(&s->binds);
    oc_surface_hints_destroy(&s->hints);
    oc_paths_destroy(&s->files);
    oc_graph_destroy(&s->graph);
    free(s->gram_paths);
    free(s->gram_ids);
    s->gram_paths = NULL;
    s->gram_ids = NULL;
    s->n_grams = s->cap_grams = 0;
}

static int side_record_grammar(compat_side *s, const char *path, const char *grammar) {
    if (s->n_grams == s->cap_grams) {
        size_t cap = s->cap_grams ? s->cap_grams * 2 : 8;
        const char **np = (const char **)realloc(s->gram_paths, cap * sizeof(*np));
        const char **ni = (const char **)realloc(s->gram_ids, cap * sizeof(*ni));
        if (!np || !ni) {
            free(np);
            free(ni);
            return 0;
        }
        s->gram_paths = np;
        s->gram_ids = ni;
        s->cap_grams = cap;
    }
    s->gram_paths[s->n_grams] = path;
    s->gram_ids[s->n_grams] = grammar;
    s->n_grams++;
    return 1;
}

/* (SPRINT-26) one discovered file of a side: the SPRINT-21 C/C++ header
 * routing (parse facts + root default) BEFORE the grammar is recorded,
 * so the side record and the parse see the same pack the scan would
 * route; then the parse into the side's graph + surface vecs. `data`
 * is this helper's scratch and is freed on every path. Not-routable
 * files are skipped silently (OC_OK), as before. */
static oc_code side_parse_file(compat_side *s, oc_pack_set *packs, oc_parser *parser,
                               const char *path, char *data, size_t len, oc_arena *a,
                               oc_status *st) {
    const oc_pack *pack = oc_packs_route_source(
        packs, path, data, len, (const char *const *)s->files.items, s->files.n, a, NULL);
    if (!pack) {
        free(data);
        return OC_OK;
    }
    if (!side_record_grammar(s, path, pack->grammar)) {
        free(data);
        oc_status_set(st, OC_ERR_ALLOC, "out of memory recording file grammar");
        return OC_ERR_ALLOC;
    }
    oc_parser_input in;
    memset(&in, 0, sizeof(in));
    in.path = path;
    in.source = data;
    in.len = len;
    in.grammar = pack->grammar;
    oc_parse_out out;
    memset(&out, 0, sizeof(out));
    out.binds = &s->binds;
    out.exports = &s->exports;
    out.hints = &s->hints;
    oc_code rc = oc_parser_parse_file(parser, &in, &s->graph, &out, st);
    free(data);
    return rc;
}

/* (SPRINT-26) the per-file parse loop of one side: route each
 * discovered file to its pack, record the grammar, parse into the
 * side's graph + surface vecs. The loop stops at the first hard error
 * and its code is returned (OC_OK otherwise, exactly as before). */
static oc_code side_parse_all(compat_side *s, oc_pack_set *packs, oc_parser *parser, oc_arena *a,
                              oc_status *st) {
    oc_code rc = OC_OK;
    for (size_t i = 0; i < s->files.n; i++) {
        const oc_pack *pack = oc_packs_match_path(packs, s->files.items[i]);
        if (!pack)
            continue;
        char *data = NULL;
        size_t len = 0;
        rc = oc_read_file(s->files.items[i], &data, &len, st);
        if (rc != OC_OK)
            break;
        rc = side_parse_file(s, packs, parser, s->files.items[i], data, len, a, st);
        if (rc != OC_OK)
            break;
    }
    return rc;
}

/* Import binding records are collected but never resolved here: the
 * compat gate is a pure surface diff (see compat.h). */
static oc_code side_build(compat_side *s, const char *root, const char *packs_dir, oc_arena *a,
                          oc_status *st) {
    oc_pack_set packs;
    oc_packs_init(&packs, a);
    oc_code rc = oc_packs_load_dir(&packs, packs_dir, st);
    if (rc != OC_OK) {
        oc_packs_destroy(&packs);
        return rc;
    }
    const char *roots[1] = {root};
    rc = oc_discover_files(roots, 1, &packs, a, &s->files, NULL, st);
    if (rc != OC_OK) {
        oc_packs_destroy(&packs);
        return rc;
    }
    oc_graph_init(&s->graph, a);
    oc_parser *parser = oc_parser_new(a, st);
    if (!parser) {
        oc_packs_destroy(&packs);
        return st->code;
    }
    rc = side_parse_all(s, &packs, parser, a, st);
    oc_packs_destroy(&packs);
    oc_parser_free(parser);
    return rc;
}

/* Baseline file path relative to the side's root: strips the root
 * prefix (and the separator); paths outside the root pass through. */
static const char *rel_path(const compat_side *s, const char *path) {
    if (s->root_len > 0 && strncmp(path, s->root, s->root_len) == 0) {
        const char *rest = path + s->root_len;
        if (*rest == '/')
            rest++;
        return rest;
    }
    return path;
}

static int export_present(const compat_side *s, const char *path, const char *name) {
    for (size_t i = 0; i < s->exports.n; i++) {
        if (strcmp(rel_path(s, s->exports.items[i].path), path) == 0 &&
            strcmp(s->exports.items[i].name, name) == 0)
            return 1;
    }
    return 0;
}

static int file_present(const compat_side *s, const char *path) {
    for (size_t i = 0; i < s->files.n; i++)
        if (strcmp(rel_path(s, s->files.items[i]), path) == 0)
            return 1;
    return 0;
}

static int function_present(const compat_side *s, const char *path, const char *name) {
    for (size_t i = 0; i < s->graph.n_nodes; i++) {
        const oc_node *n = &s->graph.nodes[i];
        if (n->kind == OC_NODE_FUNCTION && strcmp(rel_path(s, n->path), path) == 0 &&
            strcmp(n->name, name) == 0)
            return 1;
    }
    return 0;
}

static int path_has_exports(const compat_side *s, const char *path) {
    for (size_t i = 0; i < s->exports.n; i++)
        if (strcmp(rel_path(s, s->exports.items[i].path), path) == 0)
            return 1;
    return 0;
}

/* Change record for the report. detail is NULL for the v0 kinds and a
 * one-line old -> new summary for the SPRINT-17 signature kinds. */
typedef struct change {
    const char *kind;
    const char *path;
    const char *symbol; /* NULL for removed-module */
    const char *detail; /* NULL for v0 kinds */
} change;

static int change_cmp(const void *pa, const void *pb) {
    const change *a = (const change *)pa, *b = (const change *)pb;
    int c = strcmp(a->kind, b->kind);
    if (c)
        return c;
    c = strcmp(a->path, b->path);
    if (c)
        return c;
    const char *sa = a->symbol ? a->symbol : "";
    const char *sb = b->symbol ? b->symbol : "";
    c = strcmp(sa, sb);
    if (c)
        return c;
    const char *da = a->detail ? a->detail : "";
    const char *db = b->detail ? b->detail : "";
    return strcmp(da, db);
}

static void write_json_str(FILE *out, const char *s) {
    fputc('"', out);
    if (s) {
        for (const char *p = s; *p; p++) {
            if (*p == '"' || *p == '\\')
                fputc('\\', out);
            fputc(*p, out);
        }
    }
    fputc('"', out);
}

/* ---- SPRINT-17 (B3): signature policy + diff -------------------------
 * Binding scope: docs/SPRINT-17.md sections 2-3 and the decision record
 * in docs/B3_COMPAT_SIGNATURE_DIFFS.md section 7 (Option B, typed-
 * where-declared). Raw type text only; NULL on either side is "not
 * comparable", never "equal". */

typedef enum cgram { CG_UNKNOWN = 0, CG_JS, CG_PY, CG_GO, CG_JAVA, CG_CS, CG_RUST, CG_RUBY } cgram;

static cgram grammar_family(const char *g) {
    if (!g)
        return CG_UNKNOWN;
    if (strcmp(g, "javascript") == 0 || strcmp(g, "typescript") == 0 || strcmp(g, "tsx") == 0)
        return CG_JS;
    if (strcmp(g, "python") == 0)
        return CG_PY;
    if (strcmp(g, "go") == 0)
        return CG_GO;
    if (strcmp(g, "java") == 0)
        return CG_JAVA;
    if (strcmp(g, "csharp") == 0)
        return CG_CS;
    if (strcmp(g, "rust") == 0)
        return CG_RUST;
    if (strcmp(g, "ruby") == 0)
        return CG_RUBY;
    return CG_UNKNOWN;
}

static const char *gram_of(const compat_side *s, const char *abs_path) {
    for (size_t i = 0; i < s->n_grams; i++)
        if (strcmp(s->gram_paths[i], abs_path) == 0)
            return s->gram_ids[i];
    return NULL;
}

/* The binding policy table. */
static int fam_has_defaults(cgram f) {
    return f == CG_JS || f == CG_PY || f == CG_RUBY || f == CG_CS;
}
static int fam_named_args(cgram f) {
    return f == CG_PY || f == CG_CS;
}
static int fam_overloads(cgram f) {
    return f == CG_JAVA || f == CG_CS;
}

/* NULL-safe equality (NULL == NULL is "same unknown"). */
static int type_same(const char *a, const char *b) {
    if (a == b)
        return 1;
    if (!a || !b)
        return 0;
    return strcmp(a, b) == 0;
}
/* Comparable difference: BOTH sides declared, text differs. */
static int type_comparable_diff(const char *a, const char *b) {
    return a && b && strcmp(a, b) != 0;
}
static int param_same(const oc_param *x, const oc_param *y) {
    const char *xn = x->name ? x->name : "";
    const char *yn = y->name ? y->name : "";
    return strcmp(xn, yn) == 0 && type_same(x->type, y->type);
}

/* Canonical identity text: "name:type,name:type" (defaults excluded --
 * they are policy, not identity). */
static char *sig_render(oc_arena *a, const oc_node *n) {
    size_t need = 2;
    for (size_t i = 0; i < n->n_params; i++) {
        need += strlen(n->params[i].name) + 4;
        if (n->params[i].type)
            need += strlen(n->params[i].type);
    }
    char *buf = (char *)oc_arena_alloc(a, need);
    if (!buf)
        return NULL;
    size_t off = 0;
    for (size_t i = 0; i < n->n_params; i++) {
        int w = snprintf(buf + off, need - off, "%s%s%s%s", i ? "," : "", n->params[i].name,
                         n->params[i].type ? ":" : "", n->params[i].type ? n->params[i].type : "");
        if (w < 0 || (size_t)w >= need - off)
            return NULL;
        off += (size_t)w;
    }
    return buf;
}

typedef struct rendered_sig {
    const oc_node *n;
    const char *text;
} rendered_sig;

static int rendered_sig_cmp(const void *pa, const void *pb) {
    const rendered_sig *x = (const rendered_sig *)pa, *y = (const rendered_sig *)pb;
    return strcmp(x->text, y->text);
}

/* (SPRINT-26) 1 when both signatures carry the identical (name,type)
 * parameter sequence (arity already known equal). */
static int sig_identical(const oc_node *b, const oc_node *c) {
    for (size_t i = 0; i < b->n_params; i++)
        if (!param_same(&b->params[i], &c->params[i]))
            return 0;
    return 1;
}

/* (SPRINT-26) the reorder arm: 1 when every baseline param has a
 * same-shape match on the current side (the (name,type) multisets are
 * equal, the order is not). */
static int sig_multiset_eq(const oc_node *b, const oc_node *c) {
    for (size_t i = 0; i < b->n_params; i++) {
        int hit = 0;
        for (size_t j = 0; j < c->n_params; j++)
            if (param_same(&b->params[i], &c->params[j])) {
                hit = 1;
                break;
            }
        if (!hit)
            return 0;
    }
    return 1;
}

/* Compares two KNOWN same-length signatures. Returns 1 with a finding
 * (kind/detail/breaking), 0 when identical or not comparable. Kind
 * precedence per the contract: reorder > type > rename. */
static int sig_compare(oc_arena *a, cgram fam, const oc_node *b, const oc_node *c,
                       const char **kind, const char **detail, int *breaking) {
    size_t bn = b->n_params, cn = c->n_params;
    if (bn != cn) { /* unreachable for the single-signature caller; kept total */
        *kind = MSG_CHANGED_PARAM_COUNT;
        *detail = oc_arena_sprintf(a, "arity %zu -> %zu", bn, cn);
        *breaking = 1;
        return *detail != NULL;
    }
    if (sig_identical(b, c))
        return 0;
    /* reorder: same (name,type) multiset, different order */
    if (sig_multiset_eq(b, c)) {
        *kind = "param-reordered";
        *detail = oc_arena_sprintf(a, "parameter order changed");
        *breaking = 1;
        return *detail != NULL;
    }
    for (size_t i = 0; i < bn; i++) {
        if (type_comparable_diff(b->params[i].type, c->params[i].type)) {
            *kind = "changed-param-type";
            *detail = oc_arena_sprintf(a, "param %zu type: %s -> %s", i + 1, b->params[i].type,
                                       c->params[i].type);
            *breaking = 1;
            return *detail != NULL;
        }
    }
    for (size_t i = 0; i < bn; i++) {
        const char *bnm = b->params[i].name ? b->params[i].name : "";
        const char *cnm = c->params[i].name ? c->params[i].name : "";
        if (strcmp(bnm, cnm) != 0) {
            *kind = "param-renamed";
            *detail = oc_arena_sprintf(a, "param %zu name: %s -> %s", i + 1, bnm, cnm);
            *breaking = fam_named_args(fam);
            return *detail != NULL;
        }
    }
    /* Incomparable shift (e.g. declared type dropped): outside the
     * pre-committed policy -- no finding, honestly. */
    return 0;
}

/* (SPRINT-26) one dynamically grown change list (the SPRINT-17
 * signature findings are not bounded by either side alone). */
typedef struct change_list {
    change *items;
    size_t n, cap;
} change_list;

static int push_change(change_list *l, const char *kind, const char *path, const char *symbol,
                       const char *detail) {
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 16;
        change *na = (change *)realloc(l->items, nc * sizeof(change));
        if (!na)
            return 0;
        l->items = na;
        l->cap = nc;
    }
    l->items[l->n].kind = kind;
    l->items[l->n].path = path;
    l->items[l->n].symbol = symbol;
    l->items[l->n].detail = detail;
    l->n++;
    return 1;
}

/* (SPRINT-26) one change appended to the breaking list when
 * `is_breaking`, the informational list otherwise (the classified
 * push shared by every signature finding). */
static int push_classified(change_list *breaking, change_list *info, int is_breaking,
                           const char *kind, const char *path, const char *name,
                           const char *detail) {
    return push_change(is_breaking ? breaking : info, kind, path, name, detail);
}

/* Collects the function nodes of side `s` at rel path `path` with name
 * `name` (arena-allocated array of node pointers). */
static int collect_group(const compat_side *s, const char *path, const char *name,
                         const oc_node ***out, size_t *out_n, oc_arena *a) {
    size_t cnt = 0;
    for (size_t i = 0; i < s->graph.n_nodes; i++) {
        const oc_node *n = &s->graph.nodes[i];
        if (n->kind != OC_NODE_FUNCTION)
            continue;
        if (strcmp(rel_path(s, n->path), path) != 0 || strcmp(n->name, name) != 0)
            continue;
        cnt++;
    }
    const oc_node **items = NULL;
    if (cnt) {
        items = (const oc_node **)oc_arena_alloc(a, cnt * sizeof(*items));
        if (!items)
            return 0;
        size_t k = 0;
        for (size_t i = 0; i < s->graph.n_nodes; i++) {
            const oc_node *n = &s->graph.nodes[i];
            if (n->kind != OC_NODE_FUNCTION)
                continue;
            if (strcmp(rel_path(s, n->path), path) != 0 || strcmp(n->name, name) != 0)
                continue;
            items[k++] = n;
        }
    }
    *out = items;
    *out_n = cnt;
    return 1;
}

static int sig_has_arity(const oc_node *n, size_t arity) {
    return n->params != NULL && n->n_params == arity;
}

/* (SPRINT-26) 1 when an earlier group entry already carried this arity
 * (with a known signature): the distinct-arity loop processes each
 * arity once. */
static int arity_seen_before(const oc_node **group, size_t i, size_t A) {
    for (size_t j = 0; j < i; j++)
        if (group[j]->params && group[j]->n_params == A)
            return 1;
    return 0;
}

/* (SPRINT-26) the number of group nodes whose signature is known and
 * has arity A. */
static size_t arity_count(const oc_node **group, size_t n, size_t A) {
    size_t cnt = 0;
    for (size_t j = 0; j < n; j++)
        if (sig_has_arity(group[j], A))
            cnt++;
    return cnt;
}

/* (SPRINT-26) the arity-A signatures of one group rendered, in group
 * order, into `out` (already sized by arity_count). Returns 0 on OOM. */
static int render_arity_sigs(oc_arena *a, const oc_node **group, size_t n, size_t A,
                             rendered_sig *out) {
    size_t k = 0;
    for (size_t j = 0; j < n; j++)
        if (sig_has_arity(group[j], A)) {
            out[k].n = group[j];
            out[k].text = sig_render(a, group[j]);
            if (!out[k].text)
                return 0;
            k++;
        }
    return 1;
}

/* (SPRINT-27 W6) the signature-diff context, one struct instead of the
 * ten threaded parameters (the OC023 self-scan finding): the engine
 * handles (arena, family, the two change lists) and the per-group
 * frame (both sides' node groups and the (path, name) identity). The
 * group frame is refreshed by diff_signatures before each
 * sig_diff_group call; everything below reads the struct. */
typedef struct sig_ctx {
    oc_arena *a;
    cgram fam;
    change_list *breaking, *info;
    const oc_node **bgroup, **cgroup;
    size_t bn_group, cn_group;
    const char *path, *name;
} sig_ctx;

/* (SPRINT-26) the same-arity overload arm: both sides' arity-A
 * signatures rendered, canonically sorted, compared pairwise. */
static int sig_overload_set_pair(sig_ctx *cx, size_t A, size_t b_cnt, size_t c_cnt) {
    rendered_sig *bs = (rendered_sig *)oc_arena_alloc(cx->a, b_cnt * sizeof(*bs));
    rendered_sig *cs = (rendered_sig *)oc_arena_alloc(cx->a, c_cnt * sizeof(*cs));
    if (!bs || !cs)
        return 0;
    if (!render_arity_sigs(cx->a, cx->bgroup, cx->bn_group, A, bs) ||
        !render_arity_sigs(cx->a, cx->cgroup, cx->cn_group, A, cs))
        return 0;
    qsort(bs, b_cnt, sizeof(*bs), rendered_sig_cmp);
    qsort(cs, c_cnt, sizeof(*cs), rendered_sig_cmp);
    for (size_t j = 0; j < b_cnt; j++) {
        const char *kind = NULL, *detail = NULL;
        int is_breaking = 0;
        if (sig_compare(cx->a, cx->fam, bs[j].n, cs[j].n, &kind, &detail, &is_breaking) &&
            !push_classified(cx->breaking, cx->info, is_breaking, kind, cx->path, cx->name, detail))
            return 0;
    }
    return 1;
}

/* (SPRINT-26) one baseline arity A of an overload family: the counts
 * decide -- the whole arity set removed (breaking), the overload count
 * changed (informational), or the same count paired by canonical text. */
static int sig_diff_one_arity(sig_ctx *cx, size_t A, size_t b_cnt, size_t c_cnt) {
    if (c_cnt == 0) {
        char *d = oc_arena_sprintf(cx->a, "arity %zu signature set removed", A);
        if (!d)
            return 0;
        return push_change(cx->breaking, MSG_CHANGED_PARAM_COUNT, cx->path, cx->name, d);
    }
    if (c_cnt != b_cnt) {
        char *d = oc_arena_sprintf(cx->a, "arity %zu overloads %zu -> %zu", A, b_cnt, c_cnt);
        if (!d)
            return 0;
        return push_change(cx->info, c_cnt < b_cnt ? "removed-overload" : "added-overload",
                           cx->path, cx->name, d);
    }
    /* same arity, same count: pair by canonical text */
    return sig_overload_set_pair(cx, A, b_cnt, c_cnt);
}

/* (SPRINT-26) the brand-new arities of the current side: every arity
 * with no baseline counterpart and not already processed. */
static int sig_overload_added_arities(sig_ctx *cx) {
    for (size_t i = 0; i < cx->cn_group; i++) {
        const oc_node *c = cx->cgroup[i];
        if (c->params == NULL)
            continue;
        size_t A = c->n_params;
        if (arity_count(cx->bgroup, cx->bn_group, A) > 0 || arity_seen_before(cx->cgroup, i, A))
            continue;
        char *d = oc_arena_sprintf(cx->a, "arity %zu added", A);
        if (!d)
            return 0;
        if (!push_change(cx->info, "added-overload", cx->path, cx->name, d))
            return 0;
    }
    return 1;
}

/* (SPRINT-26) the overload-family diff (Java, C#): each distinct
 * baseline arity is diffed as a signature SET, then brand-new arities
 * on the current side are reported as additions. */
static int sig_diff_overloads(sig_ctx *cx) {
    /* distinct baseline arities */
    for (size_t i = 0; i < cx->bn_group; i++) {
        const oc_node *b = cx->bgroup[i];
        if (b->params == NULL)
            continue;
        size_t A = b->n_params;
        if (arity_seen_before(cx->bgroup, i, A))
            continue; /* arity already processed */
        size_t b_cnt = arity_count(cx->bgroup, cx->bn_group, A);
        size_t c_cnt = arity_count(cx->cgroup, cx->cn_group, A);
        if (!sig_diff_one_arity(cx, A, b_cnt, c_cnt))
            return 0;
    }
    return sig_overload_added_arities(cx);
}

/* (SPRINT-26) the first group node whose signature is known (params
 * non-NULL), or NULL when the whole group is unknown. */
static const oc_node *first_known(const oc_node **group, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (group[i]->params)
            return group[i];
    return NULL;
}

/* (SPRINT-26) the single-signature arity-change arm: defaults-aware per
 * family policy -- added params that all carry defaults are only
 * informational ("added-param-default"), every other arity change is
 * breaking (MSG_CHANGED_PARAM_COUNT). */
static int sig_single_arity_change(sig_ctx *cx, const oc_node *b, const oc_node *c) {
    int is_breaking = 1;
    const char *kind = MSG_CHANGED_PARAM_COUNT;
    if (c->n_params > b->n_params && fam_has_defaults(cx->fam)) {
        int all_def = 1;
        for (size_t i = b->n_params; i < c->n_params; i++)
            if (!c->params[i].has_default) {
                all_def = 0;
                break;
            }
        if (all_def) {
            kind = "added-param-default";
            is_breaking = 0;
        }
    }
    char *d = oc_arena_sprintf(cx->a, "arity %zu -> %zu", b->n_params, c->n_params);
    if (!d)
        return 0;
    return push_classified(cx->breaking, cx->info, is_breaking, kind, cx->path, cx->name, d);
}

/* (SPRINT-26) the single-signature family diff: first KNOWN node on
 * each side, then the arity change or the sig_compare finding. */
static int sig_diff_single(sig_ctx *cx) {
    const oc_node *b = first_known(cx->bgroup, cx->bn_group);
    const oc_node *c = first_known(cx->cgroup, cx->cn_group);
    if (!b || !c)
        return 1; /* signature unknown on one side: honestly not comparable */
    if (b->n_params != c->n_params)
        return sig_single_arity_change(cx, b, c);
    const char *kind = NULL, *detail = NULL;
    int is_breaking = 0;
    if (sig_compare(cx->a, cx->fam, b, c, &kind, &detail, &is_breaking))
        return push_classified(cx->breaking, cx->info, is_breaking, kind, cx->path, cx->name,
                               detail);
    return 1;
}

/* Emits the signature findings for one (path, name) group. Overload
 * families (Java, C#) compare per arity as a signature SET; every other
 * family pairs the first known baseline node with the first known
 * current node. Returns 0 on allocation failure. */
static int sig_diff_group(sig_ctx *cx, const compat_side *base, const compat_side *cur) {
    if (!collect_group(base, cx->path, cx->name, &cx->bgroup, &cx->bn_group, cx->a))
        return 0;
    if (!collect_group(cur, cx->path, cx->name, &cx->cgroup, &cx->cn_group, cx->a))
        return 0;
    if (cx->bn_group == 0 || cx->cn_group == 0)
        return 1; /* removal/addition handled by the v0 kinds */
    if (fam_overloads(cx->fam))
        return sig_diff_overloads(cx);
    return sig_diff_single(cx);
}

/* (SPRINT-26) Baseline files absent from the current tree: a public
 * module's removal is breaking, a private one informational. */
static int diff_removed_modules(const compat_side *base, const compat_side *cur,
                                change_list *breaking, change_list *info) {
    for (size_t i = 0; i < base->files.n; i++) {
        const char *path = rel_path(base, base->files.items[i]);
        if (file_present(cur, path))
            continue;
        if (!push_change(path_has_exports(base, path) ? breaking : info, "removed-module", path,
                         NULL, NULL))
            return 0;
    }
    return 1;
}

/* (SPRINT-26) Baseline exports absent from the current tree (the module
 * itself still present on the path). */
static int diff_removed_exports(const compat_side *base, const compat_side *cur,
                                change_list *breaking) {
    for (size_t i = 0; i < base->exports.n; i++) {
        const oc_export_rec *e = &base->exports.items[i];
        const char *path = rel_path(base, e->path);
        if (file_present(cur, path) && !export_present(cur, path, e->name)) {
            if (!push_change(breaking, "removed-export", path, e->name, NULL))
                return 0;
        }
    }
    return 1;
}

/* (SPRINT-26) Function nodes gone from public modules that still
 * exist. */
static int diff_removed_functions(const compat_side *base, const compat_side *cur,
                                  change_list *breaking) {
    for (size_t i = 0; i < base->graph.n_nodes; i++) {
        const oc_node *n = &base->graph.nodes[i];
        if (n->kind != OC_NODE_FUNCTION)
            continue;
        const char *path = rel_path(base, n->path);
        if (!file_present(cur, path))
            continue; /* module removal is reported once, above */
        if (!path_has_exports(base, path))
            continue; /* private module: internal refactor */
        if (!function_present(cur, path, n->name)) {
            if (!push_change(breaking, "removed-function", path, n->name, NULL))
                return 0;
        }
    }
    return 1;
}

/* (SPRINT-26) Informational additions (bounded: current side only). */
static int diff_added_exports(const compat_side *cur, const compat_side *base, change_list *info) {
    for (size_t i = 0; i < cur->exports.n; i++) {
        const oc_export_rec *e = &cur->exports.items[i];
        const char *path = rel_path(cur, e->path);
        if (!file_present(base, path) || !export_present(base, path, e->name)) {
            if (!push_change(info, "added-export", path, e->name, NULL))
                return 0;
        }
    }
    return 1;
}

/* (SPRINT-26) Functions added to files present in both trees. */
static int diff_added_functions(const compat_side *base, const compat_side *cur,
                                change_list *info) {
    for (size_t i = 0; i < base->files.n; i++) {
        const char *bpath = rel_path(base, base->files.items[i]);
        if (!file_present(cur, bpath))
            continue;
        /* functions added to files present in both */
        for (size_t j = 0; j < cur->graph.n_nodes; j++) {
            const oc_node *n = &cur->graph.nodes[j];
            if (n->kind != OC_NODE_FUNCTION || strcmp(rel_path(cur, n->path), bpath) != 0)
                continue;
            if (!function_present(base, bpath, n->name)) {
                if (!push_change(info, "added-function", bpath, n->name, NULL))
                    return 0;
            }
        }
    }
    return 1;
}

/* (SPRINT-26) Modules added by the current tree. */
static int diff_added_modules(const compat_side *cur, const compat_side *base, change_list *info) {
    for (size_t i = 0; i < cur->files.n; i++) {
        const char *path = rel_path(cur, cur->files.items[i]);
        if (!file_present(base, path)) {
            if (!push_change(info, "added-module", path, NULL, NULL))
                return 0;
        }
    }
    return 1;
}

/* (SPRINT-26) 1 when an earlier baseline node already carried the same
 * (path, name) group: sig_diff_group runs once per group. */
static int group_seen_before(const compat_side *s, size_t i, const char *path, const char *name) {
    for (size_t j = 0; j < i; j++) {
        const oc_node *m = &s->graph.nodes[j];
        if (m->kind == OC_NODE_FUNCTION && strcmp(rel_path(s, m->path), path) == 0 &&
            strcmp(m->name, name) == 0)
            return 1;
    }
    return 0;
}

/* (SPRINT-26) the SPRINT-17 signature diff: the public surface present
 * on both sides (file present in both, baseline side carries exports),
 * one sig_diff_group per (path, name) group, the baseline grammar
 * family driving the policy. */
static int diff_signatures(oc_arena *a, const compat_side *base, const compat_side *cur,
                           change_list *breaking, change_list *info) {
    sig_ctx cx = {a, CG_UNKNOWN, breaking, info, NULL, NULL, 0, 0, NULL, NULL};
    for (size_t i = 0; i < base->graph.n_nodes; i++) {
        const oc_node *n = &base->graph.nodes[i];
        if (n->kind != OC_NODE_FUNCTION)
            continue;
        cx.path = rel_path(base, n->path);
        if (!file_present(cur, cx.path))
            continue;
        if (!path_has_exports(base, cx.path))
            continue;
        if (!function_present(cur, cx.path, n->name))
            continue;
        if (group_seen_before(base, i, cx.path, n->name))
            continue;
        cx.fam = grammar_family(gram_of(base, n->path));
        if (cx.fam == CG_UNKNOWN)
            continue;
        cx.name = n->name;
        if (!sig_diff_group(&cx, base, cur))
            return 0;
    }
    return 1;
}

/* (SPRINT-26) the whole diff in the original loop order: removals
 * (modules, exports, functions), informational additions, then the
 * signature diff. Short-circuits on the first allocation failure. */
static int compat_diff_all(oc_arena *a, const compat_side *base, const compat_side *cur,
                           change_list *breaking, change_list *info) {
    return diff_removed_modules(base, cur, breaking, info) &&
           diff_removed_exports(base, cur, breaking) &&
           diff_removed_functions(base, cur, breaking) && diff_added_exports(cur, base, info) &&
           diff_added_functions(base, cur, info) && diff_added_modules(cur, base, info) &&
           diff_signatures(a, base, cur, breaking, info);
}

/* (SPRINT-26) one change object of the compat report: kind, path,
 * symbol, optional detail. */
static void write_change_item(FILE *out, const change *c) {
    fprintf(out, "\n    {\"kind\": \"%s\", \"path\": ", c->kind);
    write_json_str(out, c->path);
    fprintf(out, ", \"symbol\": ");
    write_json_str(out, c->symbol);
    if (c->detail) {
        fprintf(out, ", \"detail\": ");
        write_json_str(out, c->detail);
    }
    fputc('}', out);
}

/* (SPRINT-26) one change array of the compat report (items are
 * pre-sorted; the comma separators match the original byte-for-byte). */
static void write_change_list(FILE *out, const change *arr, size_t n) {
    for (size_t i = 0; i < n; i++) {
        fprintf(out, "%s", i ? "," : "");
        write_change_item(out, &arr[i]);
    }
}

/* (SPRINT-26) the omnicheck.compat_report/v1 body, byte-identical to
 * the original inline writer. */
static void compat_write_report(FILE *out, const char *baseline_root, const char *current_root,
                                const change *breaking, size_t n_breaking, const change *info,
                                size_t n_info) {
    fprintf(out, "{\n  \"schema\": \"omnicheck.compat_report/v1\",\n  \"baseline\": ");
    write_json_str(out, baseline_root);
    fprintf(out, ",\n  \"current\": ");
    write_json_str(out, current_root);
    fprintf(out, ",\n  \"verdict\": \"%s\",\n  \"breaking\": [",
            n_breaking > 0 ? "BREAKING" : "SAFE");
    write_change_list(out, breaking, n_breaking);
    fprintf(out, "\n  ],\n  \"informational\": [");
    write_change_list(out, info, n_info);
    fprintf(out, "\n  ],\n  \"counts\": {\"breaking\": %zu, \"informational\": %zu}\n}\n",
            n_breaking, n_info);
}

/* Runs the compatibility check: builds both sides' signatures, diffs them into breaking/info
 * changes and writes the report; every failure path frees through one label. */
oc_code oc_compat_run(const char *baseline_root, const char *current_root, const char *packs_dir,
                      FILE *out, oc_status *st) {
    oc_arena arena;
    oc_arena_init(&arena);
    compat_side base, cur;
    side_init(&base);
    side_init(&cur);
    /* Declared BEFORE any goto: the early-failure paths reach `done:`
     * and must see these initialized (GCC maybe-uninitialized). */
    change_list breaking = {NULL, 0, 0}, info = {NULL, 0, 0};
    oc_code rc; /* every path to `done:` assigns rc first (the OC038
                 * dead-store gate proved the OC_OK init unread) */

    rc = side_build(&base, baseline_root, packs_dir, &arena, st);
    if (rc != OC_OK)
        goto done;
    base.root = baseline_root;
    base.root_len = strlen(baseline_root);
    rc = side_build(&cur, current_root, packs_dir, &arena, st);
    if (rc != OC_OK)
        goto done;
    cur.root = current_root;
    cur.root_len = strlen(current_root);

    /* Build the change lists (dynamically grown: the SPRINT-17
     * signature findings are not bounded by either side alone). All
     * report paths are baseline-root-relative (see rel_path). */
    if (!compat_diff_all(&arena, &base, &cur, &breaking, &info)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory building compat diff");
        rc = OC_ERR_ALLOC;
        goto done;
    }

    qsort(breaking.items, breaking.n, sizeof(change), change_cmp);
    qsort(info.items, info.n, sizeof(change), change_cmp);
    compat_write_report(out, baseline_root, current_root, breaking.items, breaking.n, info.items,
                        info.n);
    rc = breaking.n > 0 ? 1 : 0;
    oc_status_clear(st);

done:
    free(breaking.items);
    free(info.items);
    side_destroy(&base);
    side_destroy(&cur);
    oc_arena_destroy(&arena);
    return rc;
}
