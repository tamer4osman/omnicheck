#include "oc/reportdiff.h"

#include "oc/json.h"
#include "oc/str.h"
#include "oc/triage_embed.h"

#include <stdlib.h>
#include <string.h>

/*
 * T3 implementation. All comparisons are fingerprint multiset
 * comparisons (see the header for the contract); line numbers and
 * messages are carried for human-readable output only; the KERNEL never
 * decides identity. Every qsort below is guarded for NULL/empty inputs
 * (the M-10 hygiene rule), every growable is bounded by
 * OC_REPORTDIFF_MAX_FINDINGS, and the document is byte-deterministic:
 * fixed field order, fingerprint-asc ordering, no timestamps.
 */

/* Hostile-input budget: reports beyond this size refuse loudly. */
#define OC_REPORTDIFF_MAX_FINDINGS 200000u

typedef struct {
    const char *fp; /* fingerprint (arena-owned, borrowed) */
    const char *rule;
    const char *file;
    long line;
    const char *message;
    size_t occ;   /* k-th occurrence of this fp on this side */
    size_t count; /* total occurrences of this fp on this side */
} rd_entry;

/* Sorted view over the entries: (fp asc, occ asc) — (fp, occ) is unique. */
typedef struct {
    rd_entry *e;
    size_t n;
} rd_side;

static int rd_cmp_entry(const void *pa, const void *pb) {
    const rd_entry *a = (const rd_entry *)pa;
    const rd_entry *b = (const rd_entry *)pb;
    int c = strcmp(a->fp, b->fp);
    if (c != 0)
        return c;
    return (a->occ < b->occ) ? -1 : (a->occ > b->occ) ? 1 : 0;
}

/* ------------------------------------------------------- side loading -- */

/* (SPRINT-26) reads and parses one report document: the raw bytes are
 * read whole, parsed in the caller's arena, and freed before any gate
 * runs. Returns OC_OK with the object root, or the read error, or
 * OC_ERR_PARSE (not valid JSON) with `st` set. */
static oc_code rd_read_report(const char *path, oc_arena *a, oc_json **out_root, oc_status *st) {
    char *data = NULL;
    size_t len = 0;
    oc_code rc = oc_read_file(path, &data, &len, st);
    if (rc != OC_OK)
        return rc;

    oc_status pst;
    oc_status_clear(&pst);
    *out_root = oc_json_parse(a, data, len, &pst);
    free(data); /* parsed or not, the raw bytes are no longer needed */
    if (!*out_root || (*out_root)->type != OC_JSON_OBJ) {
        *out_root = NULL;
        oc_status_set(st, OC_ERR_PARSE, "'%s' is not valid JSON", path);
        return OC_ERR_PARSE;
    }
    return OC_OK;
}

/* (SPRINT-26) the document gates: the omnicheck.report/v0 schema and a
 * findings array, then the hostile-input budget (refuse loud). Returns
 * OC_OK with the findings array, or OC_ERR_PARSE / OC_ERR_USAGE with
 * `st` set. */
static oc_code rd_findings_of(const oc_json *root, const char *path, const oc_json **out_findings,
                              oc_status *st) {
    const oc_json *meta = oc_json_get(root, "meta");
    const char *schema = oc_json_as_str(oc_json_get(meta, "schema"), NULL);
    if (!schema || strcmp(schema, "omnicheck.report/v0") != 0) {
        oc_status_set(st, OC_ERR_PARSE,
                      "'%s' is not an omnicheck.report/v0 document; oc diff "
                      "compares OmniCheck reports",
                      path);
        return OC_ERR_PARSE;
    }
    const oc_json *findings = oc_json_get(root, "findings");
    if (!findings || findings->type != OC_JSON_ARR) {
        oc_status_set(st, OC_ERR_PARSE, "'%s' has no findings array", path);
        return OC_ERR_PARSE;
    }
    if (findings->n_items > OC_REPORTDIFF_MAX_FINDINGS) {
        oc_status_set(st, OC_ERR_USAGE,
                      "'%s' exceeds the diff budget (%u findings); refusing "
                      "loudly",
                      path, (unsigned)OC_REPORTDIFF_MAX_FINDINGS);
        return OC_ERR_USAGE;
    }
    *out_findings = findings;
    return OC_OK;
}

/* (SPRINT-26) collects the comparable entries of one findings array
 * into `e` (capacity == the item count, calloc-zeroed by the caller):
 * unusable shapes (non-object items, missing fingerprint) are skipped.
 * Returns the filled count. */
static size_t rd_collect_entries(const oc_json *findings, rd_entry *e) {
    size_t m = 0;
    for (size_t i = 0; i < findings->n_items; i++) {
        const oc_json *f = findings->items[i];
        if (!f || f->type != OC_JSON_OBJ)
            continue;
        const char *fp = oc_json_as_str(oc_json_get(f, "fingerprint"), NULL);
        if (!fp)
            continue; /* unusable finding: not comparable, skipped */
        e[m].fp = fp;
        e[m].rule = oc_json_as_str(oc_json_get(f, "rule"), "");
        e[m].file = oc_json_as_str(oc_json_get(f, "file"), "");
        e[m].line = (long)oc_json_as_num(oc_json_get(f, "line"), 0.0);
        e[m].message = oc_json_as_str(oc_json_get(f, "message"), "");
        m++;
    }
    return m;
}

/* (SPRINT-26) the (occ, count) run bookkeeping: occ holds the original
 * position first, then the array sorts by (fp, occ) -- the tie-break
 * preserves first-occurrence order within each fp -- and finally occ is
 * rewritten as the k-th occurrence within the fp run while recording
 * the run count. */
static void rd_assign_runs(rd_entry *e, size_t m) {
    if (m == 0)
        return;
    for (size_t i = 0; i < m; i++)
        e[i].occ = i; /* original order, temporarily */
    qsort(e, m, sizeof(*e), rd_cmp_entry);
    size_t i = 0;
    while (i < m) {
        size_t j = i;
        while (j < m && strcmp(e[j].fp, e[i].fp) == 0)
            j++;
        for (size_t k = i; k < j; k++) {
            e[k].occ = k - i;
            e[k].count = j - i;
        }
        i = j;
    }
}

/* Loads one side: parse, schema-gate, collect entries, assign occ/count.
 * The entries array and the arena are owned by the caller. */
static oc_code rd_load_side(const char *path, oc_arena *a, rd_entry **out_e, size_t *out_n,
                            size_t *out_finding_count, oc_status *st) {
    oc_json *root = NULL;
    oc_code rc = rd_read_report(path, a, &root, st);
    if (rc != OC_OK)
        return rc;
    const oc_json *findings = NULL;
    rc = rd_findings_of(root, path, &findings, st);
    if (rc != OC_OK)
        return rc;
    size_t n = findings->n_items;
    *out_finding_count = n;

    rd_entry *e = (rd_entry *)calloc(n > 0 ? n : 1, sizeof(*e));
    if (!e) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory loading '%s'", path);
        return OC_ERR_ALLOC;
    }
    *out_n = rd_collect_entries(findings, e);
    rd_assign_runs(e, *out_n);
    *out_e = e;
    return OC_OK;
}

/* ------------------------------------------------- advisory (--semantic) */

#if defined(OC_EMBED_OMNIDECIDE)
/* (SPRINT-26) the advisory rank/confidence arrays: zero-filled, ranks
 * preset to -1 ("no rank seen"). Either allocation failure is a fail-
 * loud OC_ERR_ALLOC with `st` set; both pointers come back NULL then. */
static oc_code rd_score_arrays(size_t nc, long **out_rank, double **out_conf, oc_status *st) {
    long *rank = (long *)calloc(nc > 0 ? nc : 1, sizeof(*rank));
    double *conf = (double *)calloc(nc > 0 ? nc : 1, sizeof(*conf));
    if (!rank || !conf) {
        free(rank);
        free(conf);
        *out_rank = NULL;
        *out_conf = NULL;
        oc_status_set(st, OC_ERR_ALLOC, "out of memory preparing the advisory scores");
        return OC_ERR_ALLOC;
    }
    for (size_t i = 0; i < nc; i++)
        rank[i] = -1;
    *out_rank = rank;
    *out_conf = conf;
    return OC_OK;
}

/* (SPRINT-26) builds the protocol-v0 advisory request: texts become
 * rank options (prose only), ids are fingerprints. Duplicate
 * fingerprints (identical siblings) appear once per occurrence; the
 * first response hit wins (deterministic). Returns 1 when the jsonw
 * buffer materialized, 0 when it did not (the caller fails loud). */
static int rd_score_request(const rd_entry *ec, size_t nc, oc_strbuf *req) {
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_jsonw_obj_begin(&w);
    oc_jsonw_key(&w, "op");
    oc_jsonw_str(&w, "rank");
    oc_jsonw_key(&w, "items");
    oc_jsonw_arr_begin(&w);
    for (size_t i = 0; i < nc; i++) {
        oc_jsonw_obj_begin(&w);
        oc_jsonw_key(&w, "id");
        oc_jsonw_str(&w, ec[i].fp);
        oc_jsonw_key(&w, "text");
        oc_jsonw_str(&w, ec[i].message);
        oc_jsonw_obj_end(&w);
    }
    oc_jsonw_arr_end(&w);
    oc_jsonw_obj_end(&w);
    oc_strbuf_appends(req, w.buf.data ? w.buf.data : "");
    int ok = w.buf.data != NULL;
    oc_jsonw_destroy(&w);
    return ok;
}

/* (SPRINT-26) the FIRST entry with fingerprint `id` in the (fp, occ)
 * sorted array -- the classic lower bound; `nc` when absent. */
static size_t rd_lower_bound(const rd_entry *ec, size_t nc, const char *id) {
    size_t lo = 0, hi = nc;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(ec[mid].fp, id) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/* (SPRINT-26) maps the advisory response onto the entries: the response
 * walks the ranked order and emits {id, rank, confidence}; binary
 * search finds the FIRST entry with the id (ec is sorted by (fp, occ))
 * and the first hit wins (rank >= 0 already recorded). A missing or
 * malformed ranks array simply leaves the -1 presets. */
static void rd_score_apply(const rd_entry *ec, size_t nc, const oc_json *ranks, long *rank,
                           double *conf) {
    if (!ranks || ranks->type != OC_JSON_ARR)
        return;
    for (size_t i = 0; i < ranks->n_items; i++) {
        const oc_json *r = ranks->items[i];
        const char *id = oc_json_as_str(oc_json_get(r, "id"), NULL);
        if (!id)
            continue;
        size_t lo = rd_lower_bound(ec, nc, id);
        if (lo < nc && strcmp(ec[lo].fp, id) == 0 && rank[lo] < 0) {
            rank[lo] = (long)oc_json_as_num(oc_json_get(r, "rank"), -1.0);
            conf[lo] = oc_json_as_num(oc_json_get(r, "confidence"), 0.0);
        }
    }
}

/* --semantic advisory scores: ONE rank call over ALL current-side
 * findings (sorted order: fp asc, occ asc -- a deterministic option
 * order), then a per-entry advisory {rank, confidence} lookup. ADVISORY
 * ONLY: the classification happened before this runs and the exit gate
 * never reads these numbers. */
static oc_code rd_semantic_scores(const rd_entry *ec, size_t nc, long **out_rank, double **out_conf,
                                  oc_status *st) {
    long *rank = NULL;
    double *conf = NULL;
    oc_code rc = rd_score_arrays(nc, &rank, &conf, st);
    if (rc != OC_OK)
        return rc;

    oc_strbuf req;
    oc_strbuf_init(&req);
    if (!rd_score_request(ec, nc, &req)) {
        oc_strbuf_destroy(&req);
        free(rank);
        free(conf);
        oc_status_set(st, OC_ERR_ALLOC, "out of memory building the advisory request");
        return OC_ERR_ALLOC;
    }

    char *resp = NULL;
    size_t resp_len = 0;
    char why[192];
    why[0] = '\0';
    int rok = oc_triage_embed_respond(req.data, req.len, &resp, &resp_len, why, sizeof(why));
    oc_strbuf_destroy(&req);
    if (!rok) {
        free(rank);
        free(conf);
        oc_status_set(st, OC_ERR_INTERNAL, "advisory rank call failed: %s",
                      why[0] ? why : "embedded provider failed");
        return OC_ERR_INTERNAL;
    }

    oc_arena a;
    oc_arena_init(&a);
    oc_status pst;
    oc_status_clear(&pst);
    oc_json *root = oc_json_parse(&a, resp, resp_len, &pst);
    free(resp);
    if (root && root->type == OC_JSON_OBJ)
        rd_score_apply(ec, nc, oc_json_get(root, "ranks"), rank, conf);
    oc_arena_destroy(&a);
    if (!root || root->type != OC_JSON_OBJ) {
        free(rank);
        free(conf);
        oc_status_set(st, OC_ERR_INTERNAL, "advisory rank response was not valid JSON");
        return OC_ERR_INTERNAL;
    }
    *out_rank = rank;
    *out_conf = conf;
    return OC_OK;
}

/* (SPRINT-26) the --semantic advisory stage of oc diff (embedded
 * kernel build): a no-op unless --semantic was requested, then the one
 * rank call over the current side. On failure the caller frees the
 * loaded sides and the arena. */
static oc_code rd_advisory_stage(int want_semantic, const rd_entry *ec, size_t nc, long **adv_rank,
                                 double **adv_conf, oc_status *st) {
    *adv_rank = NULL;
    *adv_conf = NULL;
    if (!want_semantic)
        return OC_OK;
    return rd_semantic_scores(ec, nc, adv_rank, adv_conf, st);
}
#else  /* !OC_EMBED_OMNIDECIDE */
/* (SPRINT-26) the --semantic advisory stage (builds without the
 * embedded kernel): a no-op unless --semantic was requested; the
 * explicit query flag then fails loud (never open). */
static oc_code rd_advisory_stage(int want_semantic, const rd_entry *ec, size_t nc, long **adv_rank,
                                 double **adv_conf, oc_status *st) {
    (void)ec;
    (void)nc;
    *adv_rank = NULL;
    *adv_conf = NULL;
    if (!want_semantic)
        return OC_OK;
    oc_status_set(st, OC_ERR_USAGE,
                  "--semantic requires the embedded OmniDecide kernel; "
                  "rebuild with -DOC_EMBED_OMNIDECIDE=ON");
    return OC_ERR_USAGE;
}
#endif /* OC_EMBED_OMNIDECIDE */

/* ------------------------------------------------------ document emit -- */

/* (SPRINT-26) the shared entry head: fingerprint/rule/file as JSON
 * strings (the canonical escaper). Returns 1 when the bytes landed, 0
 * on OOM. */
static int rd_emit_entry_head(oc_strbuf *b, const char *fp, const char *rule, const char *file) {
    if (oc_strbuf_appends(b, "{\"fingerprint\":") == 0)
        return 0;
    if (oc_strbuf_append_json_string(b, fp) == 0)
        return 0;
    if (oc_strbuf_appends(b, ",\"rule\":") == 0)
        return 0;
    if (oc_strbuf_append_json_string(b, rule) == 0)
        return 0;
    if (oc_strbuf_appends(b, ",\"file\":") == 0)
        return 0;
    return oc_strbuf_append_json_string(b, file) != 0;
}

/* (SPRINT-26) one introduced/resolved entry object: the shared head,
 * then line/message, then the advisory object only when adv_rank is
 * non-NULL AND this occurrence carries a rank >= 0 (the resolved side
 * passes NULL and never emits it). Returns 1 on success, 0 on OOM. */
static int rd_emit_entry(oc_strbuf *b, const rd_entry *e, size_t idx, const long *adv_rank,
                         const double *adv_conf) {
    if (!rd_emit_entry_head(b, e->fp, e->rule, e->file))
        return 0;
    if (oc_strbuf_appendf(b, ",\"line\":%ld,\"message\":", e->line) == 0)
        return 0;
    if (oc_strbuf_append_json_string(b, e->message) == 0)
        return 0;
    if (adv_rank && adv_rank[idx] >= 0) {
        if (oc_strbuf_appendf(b,
                              ",\"advisory\":{\"rank\":%ld,"
                              "\"confidence\":%.4f}",
                              adv_rank[idx], adv_conf[idx]) == 0)
            return 0;
    }
    return oc_strbuf_appendc(b, '}') != 0;
}

/* (SPRINT-26) one moved entry object: the shared head plus the paired
 * baseline/current lines (informational only -- the kernel never
 * decides identity). Returns 1 on success, 0 on OOM. */
static int rd_emit_moved_entry(oc_strbuf *b, const rd_entry *be, const rd_entry *ce) {
    if (!rd_emit_entry_head(b, be->fp, be->rule, be->file))
        return 0;
    return oc_strbuf_appendf(b,
                             ",\"baseline_line\":%ld,"
                             "\"current_line\":%ld}",
                             be->line, ce->line) != 0;
}

/* (SPRINT-26) the entries of one side's fp run from `from` to `to`
 * (absolute indices), comma-joined by the running emitted counter (the
 * first entry of the section has no leading comma). Returns 1 when
 * every entry landed, 0 on OOM (the caller abandons the document). */
static int rd_emit_entries(oc_strbuf *b, const rd_entry *e, size_t from, size_t to, size_t *emitted,
                           const long *adv_rank, const double *adv_conf) {
    for (size_t k = from; k < to; k++) {
        if (*emitted > 0 && oc_strbuf_appendc(b, ',') == 0)
            return 0;
        if (!rd_emit_entry(b, &e[k], k, adv_rank, adv_conf))
            return 0;
        (*emitted)++;
    }
    return 1;
}

/* (SPRINT-26) the document preamble: schema/tool/version, the semantic
 * switch, and the per-side identity objects; ends by opening the
 * introduced array (the committed field order). Returns 1 on success,
 * 0 on OOM. */
static int rd_emit_preamble(oc_strbuf *b, const char *baseline_path, const char *current_path,
                            size_t fcb, size_t fcc, int want_semantic) {
    if (oc_strbuf_appends(b, "{\"schema\":\"omnicheck.reportdiff/v0\",\"tool\":\"omnicheck\","
                             "\"version\":\"") == 0)
        return 0;
    if (oc_strbuf_appends(b, OC_VERSION_STRING) == 0)
        return 0;
    if (oc_strbuf_appends(b, "\",\"semantic\":") == 0)
        return 0;
    if (oc_strbuf_appends(b, want_semantic ? "true" : "false") == 0)
        return 0;
    if (oc_strbuf_appends(b, ",\"baseline\":{\"path\":") == 0)
        return 0;
    if (oc_strbuf_append_json_string(b, baseline_path) == 0)
        return 0;
    if (oc_strbuf_appendf(b,
                          ",\"finding_count\":%zu},\"current\":"
                          "{\"path\":",
                          fcb) == 0)
        return 0;
    if (oc_strbuf_append_json_string(b, current_path) == 0)
        return 0;
    if (oc_strbuf_appendf(b, ",\"finding_count\":%zu}", fcc) == 0)
        return 0;
    return oc_strbuf_appends(b, ",\"introduced\":[") != 0;
}

/* (SPRINT-26) the introduced section: fps only in current (or more
 * often there). Returns 1 on success, 0 on OOM; the emitted count is
 * the section's introduced total. */
static int rd_emit_introduced(oc_strbuf *b, const rd_entry *eb, size_t nb, const rd_entry *ec,
                              size_t nc, const long *adv_rank, const double *adv_conf,
                              size_t *out_n) {
    size_t i = 0, j = 0, emitted = 0;
    while (j < nc) {
        int c = (i < nb) ? strcmp(eb[i].fp, ec[j].fp) : 1;
        if (c == 0) {
            size_t cb = eb[i].count, cc = ec[j].count;
            if (!rd_emit_entries(b, ec, j + cb, j + cc, &emitted, adv_rank, adv_conf))
                return 0;
            i += cb;
            j += cc;
        } else if (c < 0) {
            i += eb[i].count;
        } else {
            size_t cc = ec[j].count;
            if (!rd_emit_entries(b, ec, j, j + cc, &emitted, adv_rank, adv_conf))
                return 0;
            j += cc;
        }
    }
    *out_n = emitted;
    return 1;
}

/* (SPRINT-26) the resolved section: opens with the introduced array's
 * closing bracket and the "resolved" key (committed field order), then
 * emits fps only in baseline (or more often there) -- the mirror image
 * in baseline order, without advisory scores. Returns 1 on success, 0
 * on OOM. */
static int rd_emit_resolved_section(oc_strbuf *b, const rd_entry *eb, size_t nb, const rd_entry *ec,
                                    size_t nc, size_t *out_n) {
    if (oc_strbuf_appends(b, "],\"resolved\":[") == 0)
        return 0;
    size_t i = 0, j = 0, emitted = 0;
    while (i < nb) {
        int c = (j < nc) ? strcmp(eb[i].fp, ec[j].fp) : -1;
        if (c == 0) {
            size_t cb = eb[i].count, cc = ec[j].count;
            if (!rd_emit_entries(b, eb, i + cc, i + cb, &emitted, NULL, NULL))
                return 0;
            i += cb;
            j += cc;
        } else if (c < 0) {
            size_t cb = eb[i].count;
            if (!rd_emit_entries(b, eb, i, i + cb, &emitted, NULL, NULL))
                return 0;
            i += cb;
        } else {
            j += ec[j].count;
        }
    }
    *out_n = emitted;
    return 1;
}

/* (SPRINT-26) the moved candidates of one paired fp run: occurrence k
 * of the baseline run pairs with occurrence k of the current run, and
 * pairs with differing lines emit one moved entry. Returns 1 on
 * success, 0 on OOM. */
static int rd_emit_moved_run(oc_strbuf *b, const rd_entry *eb, size_t i, const rd_entry *ec,
                             size_t j, size_t *emitted) {
    size_t cb = eb[i].count, cc = ec[j].count;
    size_t pairs = cb < cc ? cb : cc;
    for (size_t k = 0; k < pairs; k++) {
        if (eb[i + k].line == ec[j + k].line)
            continue;
        if (*emitted > 0 && oc_strbuf_appendc(b, ',') == 0)
            return 0;
        if (!rd_emit_moved_entry(b, &eb[i + k], &ec[j + k]))
            return 0;
        (*emitted)++;
    }
    return 1;
}

/* (SPRINT-26) the moved section: opens with the resolved array's
 * closing bracket plus the persistent multiset count and the "moved"
 * key (committed field order), then walks the paired runs. Returns 1
 * on success, 0 on OOM. */
static int rd_emit_moved_section(oc_strbuf *b, const rd_entry *eb, size_t nb, const rd_entry *ec,
                                 size_t nc, size_t persistent, size_t *out_n) {
    if (oc_strbuf_appendf(b, "],\"persistent\":%zu,\"moved\":", persistent) == 0)
        return 0;
    if (oc_strbuf_appends(b, "[") == 0)
        return 0;
    size_t i = 0, j = 0, emitted = 0;
    while (i < nb && j < nc) {
        int c = strcmp(eb[i].fp, ec[j].fp);
        if (c == 0) {
            size_t cb = eb[i].count;
            if (!rd_emit_moved_run(b, eb, i, ec, j, &emitted))
                return 0;
            i += cb;
            j += ec[j].count;
        } else if (c < 0) {
            i += eb[i].count;
        } else {
            j += ec[j].count;
        }
    }
    *out_n = emitted;
    return 1;
}

/* (SPRINT-26) the document trailer: the counts object and the fixed
 * fingerprint note, then the final newline. Returns 1 on success, 0 on
 * OOM. */
static int rd_emit_trailer(oc_strbuf *b, size_t n_introduced, size_t n_resolved, size_t n_moved,
                           size_t persistent) {
    return oc_strbuf_appendf(b,
                             "],\"counts\":{\"introduced\":%zu,\"resolved\":%zu,"
                             "\"moved\":%zu,\"persistent\":%zu},"
                             "\"note\":\"fingerprints exclude line numbers; "
                             "moves are persistent, not introduced+resolved "
                             "pairs; line numbers are informational only; the "
                             "kernel never decides identity\"}\n",
                             n_introduced, n_resolved, n_moved, persistent) != 0;
}

/* (SPRINT-26) the multiset overlap of the two sorted sides: the
 * persistent count (per-fp min of the occurrence counts) and the
 * paired-occurrence moved tally. `n_moved` is the failure-path value;
 * the emitted section overwrites it on success, exactly as the
 * original passes did. */
static void rd_count_overlap(const rd_entry *eb, size_t nb, const rd_entry *ec, size_t nc,
                             size_t *persistent, size_t *n_moved) {
    size_t i = 0, j = 0;
    while (i < nb || j < nc) {
        int c = (i < nb && j < nc) ? strcmp(eb[i].fp, ec[j].fp) : (i < nb) ? -1 : 1;
        if (c == 0) {
            size_t cb = eb[i].count, cc = ec[j].count;
            size_t common = cb < cc ? cb : cc;
            *persistent += common;
            for (size_t k = 0; k < common; k++)
                if (eb[i + k].line != ec[j + k].line)
                    (*n_moved)++;
            i += cb;
            j += cc;
        } else if (c < 0) {
            i += eb[i].count;
        } else {
            j += ec[j].count;
        }
    }
}

/* (SPRINT-26) loads both sides into the caller's arena; on the first
 * failure the later side stays NULL (the caller frees the pair). */
/* (SPRINT-27 W6) the two loaded report sides, one struct instead of the
 * ten threaded parameters (the OC023 self-scan finding): each side's
 * entry array, count and failure-count cap. */
typedef struct rd_sides {
    rd_entry **eb;
    size_t *nb, *fcb;
    rd_entry **ec;
    size_t *nc, *fcc;
} rd_sides;

static oc_code rd_load_sides(const char *baseline_path, const char *current_path, oc_arena *a,
                             const rd_sides *sd, oc_status *st) {
    oc_code rc = rd_load_side(baseline_path, a, sd->eb, sd->nb, sd->fcb, st);
    if (rc == OC_OK)
        rc = rd_load_side(current_path, a, sd->ec, sd->nc, sd->fcc, st);
    return rc;
}

/* (SPRINT-26) the document flush: an OOM anywhere marks `ok` 0 and the
 * partial buffer is discarded with the alloc error; a healthy buffer is
 * written whole and checked. The buffer is always destroyed here. */
static oc_code rd_flush(oc_strbuf *b, int ok, FILE *out, oc_status *st) {
    if (!ok || b->data == NULL) {
        oc_strbuf_destroy(b);
        oc_status_set(st, OC_ERR_ALLOC, "out of memory writing the diff document");
        return OC_ERR_ALLOC;
    }
    size_t w = fwrite(b->data, 1, b->len, out);
    int werr = (w != b->len) || ferror(out);
    oc_strbuf_destroy(b);
    if (werr) {
        oc_status_set(st, OC_ERR_IO, "failed to write the diff document");
        return OC_ERR_IO;
    }
    return OC_OK;
}

/* Diffs two scan reports: the fingerprint sets compared, semantic changes analyzed on request (with
 * the advisory re-rank), the diff written. */
oc_code oc_reportdiff_run(const char *baseline_path, const char *current_path, int want_semantic,
                          int *semantic_changes, FILE *out, oc_status *st) {
    oc_arena a;
    oc_arena_init(&a);
    rd_entry *eb = NULL, *ec = NULL;
    size_t nb = 0, nc = 0, fcb = 0, fcc = 0;
    long *adv_rank = NULL;
    double *adv_conf = NULL;
    rd_sides sd = {&eb, &nb, &fcb, &ec, &nc, &fcc};
    oc_code rc = rd_load_sides(baseline_path, current_path, &a, &sd, st);
    if (rc == OC_OK)
        rc = rd_advisory_stage(want_semantic, ec, nc, &adv_rank, &adv_conf, st);
    if (rc != OC_OK) {
        free(eb);
        free(ec);
        oc_arena_destroy(&a);
        return rc;
    }

    /* Walk the sorted arrays; emit introduced/resolved/moved. */
    oc_strbuf b;
    oc_strbuf_init(&b);
    size_t persistent = 0, n_moved = 0, n_introduced = 0, n_resolved = 0;
    rd_count_overlap(eb, nb, ec, nc, &persistent, &n_moved);
    int ok = rd_emit_preamble(&b, baseline_path, current_path, fcb, fcc, want_semantic);
    if (ok)
        ok = rd_emit_introduced(&b, eb, nb, ec, nc, adv_rank, adv_conf, &n_introduced);
    if (ok)
        ok = rd_emit_resolved_section(&b, eb, nb, ec, nc, &n_resolved);
    if (ok)
        ok = rd_emit_moved_section(&b, eb, nb, ec, nc, persistent, &n_moved);
    if (ok)
        ok = rd_emit_trailer(&b, n_introduced, n_resolved, n_moved, persistent);

    free(adv_rank);
    free(adv_conf);
    free(eb);
    free(ec);
    oc_arena_destroy(&a);
    rc = rd_flush(&b, ok, out, st);
    if (rc == OC_OK && semantic_changes)
        *semantic_changes = (n_introduced > 0 || n_resolved > 0) ? 1 : 0;
    return rc;
}
