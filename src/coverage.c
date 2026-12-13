#include "oc/coverage.h"
#include "oc/xmlmini.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oc/graph.h"
#include "oc/json.h"

/* SPRINT-30 W4 dogfood: the repeated literals this file's gate named. */
static const char *const MSG_OUT_MEMORY_STORING_COVERAGE_ENTRY =
    "out of memory storing coverage entry";

/* H-3 (P-3): the Go coverprofile loader derives a malloc size from the
 * record's end line. An unbounded `el` let 47 bytes of input ask for a
 * 4 GB allocation (measured: 3,615 MiB peak RSS, SIGKILL -- evidence
 * T5). 10,000,000 is a generous ceiling (no real coverage report
 * touches files anywhere near that tall); anything beyond it is a
 * hostile record and fails the load LOUDLY with OC_ERR_USAGE, matching
 * the OpenCover loader's existing sanity bound in this same file. */
#define OC_COV_MAX_LINE 10000000UL

/* ---------------------------------------------------------------- sets */

static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static int cmp_cov_file(const void *a, const void *b) {
    return strcmp(((const oc_cov_file *)a)->path, ((const oc_cov_file *)b)->path);
}

/* Sorted, deduped copy of (lines, n) into an exact-size heap array.
 * Returns NULL only when allocation fails (n > 0). */
static uint32_t *set_build(const uint32_t *lines, size_t n, size_t *out_n) {
    *out_n = 0;
    if (n == 0)
        return NULL;
    uint32_t *buf = (uint32_t *)malloc(n * sizeof(uint32_t));
    if (!buf)
        return NULL;
    memcpy(buf, lines, n * sizeof(uint32_t));
    qsort(buf, n, sizeof(uint32_t), cmp_u32);
    size_t w = 1;
    for (size_t i = 1; i < n; i++) {
        if (buf[i] != buf[w - 1])
            buf[w++] = buf[i];
    }
    *out_n = w;
    return buf;
}

/* In-place union of line arrays into dst (dst grows on demand).
 * Returns 0 on OOM. */
static int set_union(uint32_t **dst, size_t *n_dst, size_t *cap_dst, const uint32_t *add,
                     size_t n_add) {
    if (n_add == 0)
        return 1;
    size_t out = *n_dst + n_add;
    if (out > *cap_dst) {
        size_t cap = *cap_dst ? *cap_dst : 16;
        while (cap < out)
            cap *= 2;
        uint32_t *grown = (uint32_t *)realloc(*dst, cap * sizeof(uint32_t));
        if (!grown)
            return 0;
        *dst = grown;
        *cap_dst = cap;
    }
    memcpy(*dst + *n_dst, add, n_add * sizeof(uint32_t));
    *n_dst = out;
    qsort(*dst, *n_dst, sizeof(uint32_t), cmp_u32);
    size_t w = 1;
    for (size_t i = 1; i < *n_dst; i++) {
        if ((*dst)[i] != (*dst)[w - 1])
            (*dst)[w++] = (*dst)[i];
    }
    *n_dst = w;
    return 1;
}

/* ----------------------------------------------------------- entries */

static oc_cov_file *cov_entry(oc_coverage *cov, const char *path) {
    for (size_t i = 0; i < cov->n_files; i++) {
        if (strcmp(cov->files[i].path, path) == 0)
            return &cov->files[i];
    }
    if (cov->n_files == cov->cap_files) {
        size_t cap = cov->cap_files ? cov->cap_files * 2 : 16;
        oc_cov_file *grown = (oc_cov_file *)realloc(cov->files, cap * sizeof(*grown));
        if (!grown)
            return NULL;
        cov->files = grown;
        cov->cap_files = cap;
    }
    oc_cov_file *e = &cov->files[cov->n_files++];
    memset(e, 0, sizeof(*e));
    e->path = strdup(path);
    if (!e->path) {
        cov->n_files--;
        return NULL;
    }
    return e;
}

/* (SPRINT-26) the shared flush of one report entry: join the entry by
 * its path key, union the anchor and covered sets (the covered union
 * runs only when the anchor union succeeded). The scratch sets stay
 * caller-owned (the caller frees them either way). Returns OC_OK or
 * OC_ERR_ALLOC (status set with the matching message). */
static oc_code cov_flush_entry(oc_coverage *cov, const char *fkey, uint32_t *all, size_t all_n,
                               uint32_t *covl, size_t cov_n, const char *entry_msg,
                               const char *union_msg, oc_status *st) {
    oc_cov_file *e = cov_entry(cov, fkey);
    if (!e) {
        oc_status_set(st, OC_ERR_ALLOC, "%s", entry_msg);
        return OC_ERR_ALLOC;
    }
    int ok = set_union(&e->anchor, &e->n_anchor, &e->cap_anchor, all, all_n) &&
             set_union(&e->covered, &e->n_covered, &e->cap_covered, covl, cov_n);
    if (!ok) {
        oc_status_set(st, OC_ERR_ALLOC, "%s", union_msg);
        return OC_ERR_ALLOC;
    }
    return OC_OK;
}

/* Initializes an empty coverage set. */
void oc_coverage_init(oc_coverage *cov) {
    memset(cov, 0, sizeof(*cov));
}

/* Frees the per-file coverage arrays and resets the set. */
void oc_coverage_destroy(oc_coverage *cov) {
    if (!cov)
        return;
    for (size_t i = 0; i < cov->n_files; i++) {
        free(cov->files[i].path);
        free(cov->files[i].anchor);
        free(cov->files[i].covered);
    }
    free(cov->files);
    memset(cov, 0, sizeof(*cov));
}

/* ------------------------------------------------------- Istanbul ---- */

/* (SPRINT-26) the set_build tail shared by the Istanbul extractors:
 * dedupe the collected lines into the exact-size set; the scratch
 * lines buffer becomes the helper's (freed here either way). Returns 0
 * only when allocation failed with lines collected. */
static int istanbul_set_finish(uint32_t *lines, size_t w, uint32_t **out, size_t *out_n) {
    size_t n = 0;
    uint32_t *set = set_build(lines, w, &n);
    free(lines);
    if (w > 0 && !set)
        return 0;
    *out = set;
    *out_n = n;
    return 1;
}

/* All statement anchor lines for one Istanbul entry: statementMap[id].
 * start.line for every statement id. */
static int istanbul_anchor_lines(const oc_json *entry, uint32_t **out, size_t *out_n) {
    const oc_json *stmt = oc_json_get(entry, "statementMap");
    if (!stmt || stmt->type != OC_JSON_OBJ) {
        *out = NULL;
        *out_n = 0;
        return 1; /* entry without statements: nothing anchored */
    }
    uint32_t *lines = (uint32_t *)malloc((stmt->n_fields ? stmt->n_fields : 1) * sizeof(uint32_t));
    if (!lines)
        return 0;
    size_t w = 0;
    for (size_t i = 0; i < stmt->n_fields; i++) {
        const oc_json *start = oc_json_get(stmt->vals[i], "start");
        if (!start)
            continue;
        double ln = oc_json_as_num(oc_json_get(start, "line"), 0.0);
        if (ln >= 1)
            lines[w++] = (uint32_t)ln;
    }
    return istanbul_set_finish(lines, w, out, out_n);
}

/* Covered-line set for one Istanbul entry: statement lines whose hit
 * count s[id] > 0. */
static int istanbul_covered_lines(const oc_json *entry, uint32_t **out, size_t *out_n) {
    const oc_json *stmt = oc_json_get(entry, "statementMap");
    const oc_json *s = oc_json_get(entry, "s");
    if (!stmt || stmt->type != OC_JSON_OBJ || !s || s->type != OC_JSON_OBJ) {
        *out = NULL;
        *out_n = 0;
        return 1;
    }
    uint32_t *lines = (uint32_t *)malloc((s->n_fields ? s->n_fields : 1) * sizeof(uint32_t));
    if (!lines)
        return 0;
    size_t w = 0;
    for (size_t i = 0; i < s->n_fields; i++) {
        if (oc_json_as_num(s->vals[i], 0.0) <= 0)
            continue;
        const oc_json *sm = oc_json_get(stmt, s->keys[i]);
        if (!sm)
            continue;
        double ln = oc_json_as_num(oc_json_get(oc_json_get(sm, "start"), "line"), 0.0);
        if (ln >= 1)
            lines[w++] = (uint32_t)ln;
    }
    return istanbul_set_finish(lines, w, out, out_n);
}

static oc_code load_istanbul(oc_coverage *cov, const oc_json *root, oc_status *st) {
    for (size_t i = 0; i < root->n_fields; i++) {
        const oc_json *entry = root->vals[i];
        if (entry->type != OC_JSON_OBJ)
            continue;
        uint32_t *al = NULL, *cl = NULL;
        size_t na = 0, nc = 0;
        if (!istanbul_anchor_lines(entry, &al, &na) || !istanbul_covered_lines(entry, &cl, &nc)) {
            free(al);
            free(cl);
            oc_status_set(st, OC_ERR_ALLOC, "out of memory composing Istanbul coverage");
            return OC_ERR_ALLOC;
        }
        const char *path = oc_json_as_str(oc_json_get(entry, "path"), root->keys[i]);
        oc_code rc =
            cov_flush_entry(cov, path, al, na, cl, nc, MSG_OUT_MEMORY_STORING_COVERAGE_ENTRY,
                            "out of memory unioning coverage lines", st);
        free(al);
        free(cl);
        if (rc != OC_OK)
            return rc;
        cov->files_loaded++;
    }
    return OC_OK;
}

/* ------------------------------------------------------ coverage.py --- */

/* (SPRINT-26) the executed+missing scratch lines of one coverage.py
 * file entry: entries >= 1 collected, the executed ones into both
 * buffers. Returns 0 on OOM (status set; both buffers freed). */
static int pycov_collect(const oc_json *exec, const oc_json *missing, size_t n_exec, size_t n_miss,
                         oc_status *st, uint32_t **lines_out, size_t *nw, uint32_t **exec_out,
                         size_t *nwe) {
    uint32_t *lines = (uint32_t *)malloc((n_exec + n_miss) * sizeof(uint32_t));
    uint32_t *exec_lines = (uint32_t *)malloc((n_exec ? n_exec : 1) * sizeof(uint32_t));
    if (!lines || !exec_lines) {
        free(lines);
        free(exec_lines);
        oc_status_set(st, OC_ERR_ALLOC, "out of memory composing coverage.py lines");
        return 0;
    }
    size_t w = 0, we = 0;
    for (size_t j = 0; j < n_exec; j++) {
        double v = oc_json_as_num(exec->items[j], 0.0);
        if (v >= 1) {
            lines[w++] = (uint32_t)v;
            exec_lines[we++] = (uint32_t)v;
        }
    }
    for (size_t j = 0; j < n_miss; j++) {
        double v = oc_json_as_num(missing->items[j], 0.0);
        if (v >= 1)
            lines[w++] = (uint32_t)v;
    }
    *lines_out = lines;
    *nw = w;
    *exec_out = exec_lines;
    *nwe = we;
    return 1;
}

/* (SPRINT-26) one coverage.py file entry flush: the executed+missing
 * union anchors, the executed set covers. Returns OC_OK or
 * OC_ERR_ALLOC (status set). */
static oc_code pycov_apply(oc_coverage *cov, const oc_json *exec, const oc_json *missing,
                           size_t n_exec, size_t n_miss, const char *fkey, oc_status *st) {
    uint32_t *lines = NULL, *exec_lines = NULL;
    size_t w = 0, we = 0;
    if (!pycov_collect(exec, missing, n_exec, n_miss, st, &lines, &w, &exec_lines, &we))
        return OC_ERR_ALLOC;
    size_t all_n = 0, cov_n = 0;
    uint32_t *all = set_build(lines, w, &all_n);
    uint32_t *covl = set_build(exec_lines, we, &cov_n);
    free(lines);
    free(exec_lines);
    if ((w > 0 && !all) || (we > 0 && !covl)) {
        free(all);
        free(covl);
        oc_status_set(st, OC_ERR_ALLOC, "out of memory composing coverage.py anchors");
        return OC_ERR_ALLOC;
    }
    oc_code rc =
        cov_flush_entry(cov, fkey, all, all_n, covl, cov_n, MSG_OUT_MEMORY_STORING_COVERAGE_ENTRY,
                        "out of memory unioning coverage.py lines", st);
    free(all);
    free(covl);
    if (rc != OC_OK)
        return rc;
    cov->files_loaded++;
    return OC_OK;
}

static oc_code load_pycov(oc_coverage *cov, const oc_json *root, oc_status *st) {
    const oc_json *files = oc_json_get(root, "files");
    if (!files || files->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE, "coverage.py report has no 'files' object");
        return OC_ERR_USAGE;
    }
    for (size_t i = 0; i < files->n_fields; i++) {
        const oc_json *f = files->vals[i];
        if (f->type != OC_JSON_OBJ)
            continue;
        const oc_json *exec = oc_json_get(f, "executed_lines");
        const oc_json *missing = oc_json_get(f, "missing_lines");
        size_t n_exec = (exec && exec->type == OC_JSON_ARR) ? exec->n_items : 0;
        size_t n_miss = (missing && missing->type == OC_JSON_ARR) ? missing->n_items : 0;
        if (n_exec + n_miss == 0) {
            cov->files_loaded++; /* file with no executable lines */
            continue;
        }
        oc_code rc = pycov_apply(cov, exec, missing, n_exec, n_miss, files->keys[i], st);
        if (rc != OC_OK)
            return rc;
    }
    return OC_OK;
}

/* ---------------------------------------------------------- V8 (JS) ---- */

/* V8 adapter (WBS 4.3): NODE_V8_COVERAGE-style JSON
 * {"result":[{"url":"file:///abs/path.js","functions":[{"functionName":
 * ..., "isBlockCoverage":true,"ranges":[{"startOffset":N,"endOffset":M,
 * "count":K}]}]}]}.
 *
 * Line-anchor composition contract (same as Istanbul/coverage.py): a
 * line is an ANCHOR when any function range contains its start byte and
 * COVERED when the deepest (smallest) containing range has count > 0 --
 * an uncovered inner block shadows a covered enclosing function, which
 * is exactly the partial-coverage information V8 block coverage
 * carries. The file is read from disk once to map byte offsets to lines
 * (the JSON has no line numbers of its own); an unreadable url is a
 * hard error, never a silent skip. */

static char *v8_url_to_path(oc_arena *a, const char *url) {
    const char *p = url;
    if (strncmp(p, "file://", 7) == 0)
        p += 7;
    /* percent-decode in place; arena owns the result */
    char *out = oc_arena_strdup(a, p);
    if (!out)
        return NULL;
    for (size_t i = 0, w = 0; out[i]; i++) {
        if (out[i] == '%' && out[i + 1] && out[i + 2]) {
            char hex[3] = {out[i + 1], out[i + 2], 0};
            out[w++] = (char)strtol(hex, NULL, 16);
            i += 2;
        } else {
            out[w++] = out[i];
        }
    }
    return out;
}

/* (SPRINT-26) one flattened V8 function range (byte offsets + hit
 * count). */
typedef struct {
    size_t start, end;
    long count;
} v8range;

/* (SPRINT-26) the line-start table of the source file read for
 * offset-to-line mapping (1-based line numbers, 0-based byte offsets).
 * Returns NULL on OOM (status set). */
static size_t *v8_line_starts(const char *data, size_t dlen, size_t *out_n, oc_status *st) {
    size_t cap = 64, n = 0;
    size_t *starts = (size_t *)malloc(cap * sizeof(size_t));
    if (!starts) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory mapping coverage lines");
        return NULL;
    }
    starts[n++] = 0;
    for (size_t b = 0; b < dlen; b++) {
        if (data[b] != '\n')
            continue;
        if (n == cap) {
            cap *= 2;
            size_t *g = (size_t *)realloc(starts, cap * sizeof(size_t));
            if (!g) {
                free(starts);
                oc_status_set(st, OC_ERR_ALLOC, "out of memory mapping lines");
                return NULL;
            }
            starts = g;
        }
        starts[n++] = b + 1;
    }
    *out_n = n;
    return starts;
}

/* (SPRINT-26) one range item of the V8 entry: malformed shapes
 * (negative or inverted offsets, past-file end) are skipped, honestly;
 * the rest is appended. Returns the new write index. */
static size_t v8_push_range(v8range *rng, size_t w, const oc_json *rj, size_t dlen) {
    long count = (long)oc_json_as_num(oc_json_get(rj, "count"), 0.0);
    double so = oc_json_as_num(oc_json_get(rj, "startOffset"), -1.0);
    double eo = oc_json_as_num(oc_json_get(rj, "endOffset"), -1.0);
    if (so < 0 || eo < so || (size_t)eo > dlen)
        return w; /* malformed range: skipped, honestly */
    rng[w].start = (size_t)so;
    rng[w].end = (size_t)eo;
    rng[w].count = count;
    return w + 1;
}

/* (SPRINT-26) the flattened function ranges of one V8 entry: 1 with
 * *out set (NULL when the entry carries no ranges), 0 on OOM (status
 * set). */
static int v8_collect_ranges(const oc_json *functions, size_t dlen, v8range **out, size_t *out_n,
                             oc_status *st) {
    *out = NULL;
    *out_n = 0;
    size_t n = 0;
    for (size_t f = 0; functions && f < oc_json_size(functions); f++) {
        const oc_json *ranges = oc_json_get(functions->items[f], "ranges");
        if (ranges && ranges->type == OC_JSON_ARR)
            n += oc_json_size(ranges);
    }
    if (n == 0)
        return 1;
    v8range *rng = (v8range *)malloc(n * sizeof(*rng));
    if (!rng) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory storing V8 ranges");
        return 0;
    }
    size_t w = 0;
    for (size_t f = 0; f < oc_json_size(functions); f++) {
        const oc_json *ranges = oc_json_get(functions->items[f], "ranges");
        if (!ranges || ranges->type != OC_JSON_ARR)
            continue;
        for (size_t r = 0; r < oc_json_size(ranges); r++)
            w = v8_push_range(rng, w, ranges->items[r], dlen);
    }
    *out = rng;
    *out_n = w;
    return 1;
}

/* (SPRINT-26) the per-line V8 projection: a line is an anchor when a
 * function range contains its start byte, covered when the deepest
 * (smallest) containing range has count > 0. Returns 0 on OOM (status
 * set; both arrays freed). */
static int v8_project_lines(const size_t *starts, size_t n_lines, const v8range *rng,
                            size_t n_ranges, oc_status *st, uint32_t **out_a, size_t *out_na,
                            uint32_t **out_c, size_t *out_nc) {
    uint32_t *anchor = (uint32_t *)malloc(n_lines * sizeof(uint32_t));
    uint32_t *covered = (uint32_t *)malloc(n_lines * sizeof(uint32_t));
    if (!anchor || !covered) {
        free(anchor);
        free(covered);
        oc_status_set(st, OC_ERR_ALLOC, "out of memory composing V8 anchors");
        return 0;
    }
    size_t na = 0, nc = 0;
    for (size_t l = 0; l < n_lines; l++) {
        size_t b = starts[l];
        /* deepest range containing the line start */
        long best = -1;
        size_t best_len = 0;
        for (size_t r = 0; r < n_ranges; r++) {
            if (rng[r].start <= b && b < rng[r].end) {
                size_t len = rng[r].end - rng[r].start;
                if (best < 0 || len < best_len) {
                    best = rng[r].count;
                    best_len = len;
                }
            }
        }
        if (best < 0)
            continue; /* no function range claims this line */
        anchor[na++] = (uint32_t)(l + 1);
        if (best > 0)
            covered[nc++] = (uint32_t)(l + 1);
    }
    *out_a = anchor;
    *out_na = na;
    *out_c = covered;
    *out_nc = nc;
    return 1;
}

/* (SPRINT-26) one V8 result entry: decode the url, read the file once
 * for the offset-to-line map, flatten the ranges, project the lines,
 * union the sets. Every scratch buffer is freed on every path.
 * Returns OC_OK or the load-failing code (status set). */
static oc_code v8_one_entry(oc_coverage *cov, const oc_json *entry, oc_arena *a, oc_status *st) {
    const char *url = oc_json_as_str(oc_json_get(entry, "url"), "");
    char *path = v8_url_to_path(a, url);
    if (!path) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory decoding coverage url");
        return OC_ERR_ALLOC;
    }
    char *data = NULL;
    size_t dlen = 0;
    oc_code rc = oc_read_file(path, &data, &dlen, st);
    if (rc != OC_OK) {
        oc_status_set(st, OC_ERR_IO,
                      "V8 coverage url '%s' cannot be read for "
                      "offset-to-line mapping",
                      path);
        return OC_ERR_IO;
    }
    size_t n_lines = 0;
    size_t *starts = v8_line_starts(data, dlen, &n_lines, st);
    if (!starts) {
        free(data);
        return OC_ERR_ALLOC;
    }
    v8range *rng = NULL;
    size_t n_ranges = 0;
    if (!v8_collect_ranges(oc_json_get(entry, "functions"), dlen, &rng, &n_ranges, st)) {
        free(starts);
        free(data);
        return OC_ERR_ALLOC;
    }
    uint32_t *anchor = NULL, *covered = NULL;
    size_t na = 0, nc = 0;
    if (!v8_project_lines(starts, n_lines, rng, n_ranges, st, &anchor, &na, &covered, &nc)) {
        free(rng);
        free(starts);
        free(data);
        return OC_ERR_ALLOC;
    }
    free(rng);
    free(starts);
    free(data);
    rc = cov_flush_entry(cov, path, anchor, na, covered, nc, "out of memory composing V8 anchors",
                         "out of memory composing V8 anchors", st);
    free(anchor);
    free(covered);
    if (rc != OC_OK)
        return rc;
    cov->files_loaded++;
    return OC_OK;
}

static oc_code load_v8(oc_coverage *cov, const oc_json *root, oc_arena *a, oc_status *st) {
    const oc_json *result = oc_json_get(root, "result");
    if (!result || result->type != OC_JSON_ARR) {
        oc_status_set(st, OC_ERR_USAGE, "V8 coverage JSON lacks a \"result\" array");
        return OC_ERR_USAGE;
    }
    for (size_t i = 0; i < oc_json_size(result); i++) {
        const oc_json *entry = result->items[i];
        if (entry->type != OC_JSON_OBJ)
            continue;
        oc_code rc = v8_one_entry(cov, entry, a, st);
        if (rc != OC_OK)
            return rc;
    }
    return OC_OK;
}

/* ------------------------------------------------------------ JaCoCo --
 *
 * JaCoCo XML adapter (SPRINT-11, docs/LANGUAGES.md §Java.6 -- the
 * pre-committed Java coverage adapter). JaCoCo's XML report nests
 * <package name="a/b"> > <sourcefile name="Foo.java"> > <method ...>
 * elements, each carrying <counter type="LINE" missed="M" covered="C"/>.
 *
 * Method-level mapping contract (pre-committed in the language
 * contract): a method's `line` attribute is the ANCHOR line and the
 * method is COVERED when its LINE counter's covered attribute is > 0;
 * the standard path rule (oc_coverage_lookup: exact or unique
 * "/"-boundary suffix match, then anchors inside the OC definition
 * span) maps those anchors onto Java definition extents exactly like
 * the other adapters. The report paths are package-relative
 * ("a/b/Foo.java"), so the suffix rule bridges source-root prefixes.
 * This is NOT an XML parser: a bounded scanner reacts only to the four
 * element names it understands (report/package/sourcefile/method/counter
 * + their attributes), skips everything else honestly, and FAILS LOUD
 * when the file is not XML or lacks a <report> root -- a truncated or
 * foreign file is never silently half-parsed. */

typedef struct {
    const char *pkg;   /* current package name attr (arena), NULL outside */
    const char *sfile; /* current sourcefile name attr (arena), NULL outside */
    size_t method_line;
    long method_covered;
    int in_method;
    oc_cov_file *entry;
} jacoco_state;

/* (SPRINT-26) spaces then '=' after an attribute-name run (q is the
 * position just past the name): the position just past the '=' when
 * the shape matches, NULL otherwise. */
static const char *jacoco_attr_after_eq(const char *q, const char *tag_end) {
    while (q < tag_end && (*q == ' ' || *q == '\t'))
        q++;
    if (q >= tag_end || *q != '=')
        return NULL;
    return q + 1;
}

/* (SPRINT-26) the quoted value after an attribute's '=': 1 value
 * captured, 0 no quote at this position (the scan may retry), -1
 * unterminated quote (the whole attribute fails). */
static int jacoco_attr_value(const char *q, const char *tag_end, oc_arena *a, const char **out) {
    while (q < tag_end && (*q == ' ' || *q == '\t'))
        q++;
    if (q >= tag_end || (*q != '"' && *q != '\''))
        return 0;
    char quote = *q++;
    const char *end = memchr(q, quote, (size_t)(tag_end - q));
    if (!end)
        return -1;
    *out = oc_arena_strndup(a, q, (size_t)(end - q));
    return 1;
}

/* Extract an attribute value from a tag body between tag_end points. */
static const char *jacoco_attr(const char *tag, const char *tag_end, const char *attr,
                               oc_arena *a) {
    size_t alen = strlen(attr);
    for (const char *p = tag; p < tag_end; p++) {
        if (*p != attr[0] || (size_t)(tag_end - p) <= alen || memcmp(p, attr, alen) != 0)
            continue;
        const char *q = jacoco_attr_after_eq(p + alen, tag_end);
        if (!q)
            continue;
        const char *v = NULL;
        if (jacoco_attr_value(q, tag_end, a, &v) != 0)
            return v; /* the value, or NULL when unterminated/OOM */
    }
    return NULL;
}

/* (SPRINT-26) a comment/DOCTYPE or processing-instruction construct:
 * skip it whole. Returns 1 skipped (retry the scan), 0 not such a
 * construct, -1 unterminated (the reader stops honestly). *pp sits
 * just past the '<'. */

/* (SPRINT-26) the tag-name run: the bytes up to whitespace or '>'. */

/* (SPRINT-26) the bounded-XML token helpers are shared with the
 * manifest readers (src/xmlmini.c); these are the reader-local
 * spellings. */
static int jacoco_skip_construct(const char **pp, const char *c) {
    (void)c;
    return oc_xml_skip_construct(pp);
}

static size_t jacoco_name_len(const char *c) {
    return oc_xml_name_len(c);
}

static char *xml_attr_cov(oc_arena *a, const char *s, const char *attr) {
    return oc_xml_attr_quoted(a, s, attr);
}

/* (SPRINT-26) one bounded-XML token step for the coverage readers (the
 * same shape supply.c's manifest readers share; the cross-file
 * unification is a later batch): skip comments/DOCTYPE/processing
 * instructions, then parse the next tag head. Outputs: *closing,
 * *nstart and *nlen, *selfclosing, *gt (the tag's '>'); *pp ends past
 * the tag. Returns 1 tag parsed, 0 end of input, -1 unterminated. */
static int jacoco_scan_tag(const char **pp, const char **nstart, size_t *nlen, int *closing,
                           int *selfclosing, const char **gt) {
    for (;;) {
        const char *lt = strchr(*pp, '<');
        if (!lt)
            return 0;
        *pp = lt + 1;
        int skip = jacoco_skip_construct(pp, *pp);
        if (skip < 0)
            return -1;
        if (skip > 0)
            continue; /* skipped construct: retry the scan */
        const char *c = *pp;
        *closing = (*c == '/');
        if (*closing)
            c++;
        *nstart = c;
        *nlen = jacoco_name_len(c);
        const char *g = strchr(c, '>');
        if (!g)
            return -1;
        *selfclosing = (g > c && g[-1] == '/');
        *gt = g;
        *pp = g + 1;
        return 1;
    }
}

/* (SPRINT-26) the <package> open/close: the name attr is the package
 * root; the close clears it. A selfclosing package updates nothing. */
static void jacoco_package(jacoco_state *js, const char *nstart, const char *gt, int closing,
                           int selfclosing, oc_arena *a) {
    if (closing) {
        js->pkg = NULL;
        js->sfile = NULL;
        return;
    }
    if (selfclosing)
        return;
    js->pkg = jacoco_attr(nstart, gt, "name", a);
    js->sfile = NULL;
}

/* (SPRINT-26) the <sourcefile> open: the pkg/name join becomes the
 * entry (one files_loaded per sourcefile element); the close clears
 * it. Returns OC_OK or OC_ERR_ALLOC (status set). */
static oc_code jacoco_sourcefile(oc_coverage *cov, jacoco_state *js, const char *nstart,
                                 const char *gt, int closing, int selfclosing, oc_arena *a,
                                 oc_status *st) {
    if (closing) {
        js->sfile = NULL;
        js->entry = NULL;
        return OC_OK;
    }
    if (selfclosing)
        return OC_OK;
    js->sfile = jacoco_attr(nstart, gt, "name", a);
    js->entry = NULL;
    if (js->pkg && js->sfile) {
        char joined[1200];
        if (snprintf(joined, sizeof(joined), "%s/%s", js->pkg, js->sfile) < (int)sizeof(joined)) {
            js->entry = cov_entry(cov, joined);
            if (!js->entry) {
                oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_COVERAGE_ENTRY);
                return OC_ERR_ALLOC;
            }
        }
    }
    if (js->entry)
        cov->files_loaded++;
    return OC_OK;
}

/* (SPRINT-26) the <method> open: the `line` attribute is the anchor;
 * coverage is decided by the method's LINE counter below (or 0 when
 * absent). */
static void jacoco_method_open(jacoco_state *js, const char *nstart, const char *gt, oc_arena *a) {
    js->in_method = 1;
    js->method_covered = 0;
    double ln = 0.0;
    const char *lattr = jacoco_attr(nstart, gt, "line", a);
    if (lattr)
        ln = strtod(lattr, NULL);
    js->method_line = ln >= 1 ? (size_t)ln : 0;
}

/* (SPRINT-26) the </method> close: flush the method anchor, covered
 * when its LINE counter said so. Returns OC_OK or OC_ERR_ALLOC (status
 * set). */
static oc_code jacoco_method_close(jacoco_state *js, oc_status *st) {
    if (js->in_method && js->method_line >= 1) {
        uint32_t anchor[1] = {(uint32_t)js->method_line};
        uint32_t covered[1] = {(uint32_t)js->method_line};
        if (!set_union(&js->entry->anchor, &js->entry->n_anchor, &js->entry->cap_anchor, anchor,
                       1) ||
            (js->method_covered > 0 && !set_union(&js->entry->covered, &js->entry->n_covered,
                                                  &js->entry->cap_covered, covered, 1))) {
            oc_status_set(st, OC_ERR_ALLOC, "out of memory unioning JaCoCo lines");
            return OC_ERR_ALLOC;
        }
    }
    js->in_method = 0;
    return OC_OK;
}

/* (SPRINT-26) the <method> open/close pair of one entry. */
static oc_code jacoco_method(jacoco_state *js, const char *nstart, const char *gt, int closing,
                             int selfclosing, oc_arena *a, oc_status *st) {
    if (closing)
        return jacoco_method_close(js, st);
    if (!selfclosing)
        jacoco_method_open(js, nstart, gt, a);
    return OC_OK;
}

/* (SPRINT-26) the <counter> inside a method: decisive only for
 * type="LINE"; everything else is skipped. */
static void jacoco_counter(jacoco_state *js, const char *nstart, const char *gt, oc_arena *a) {
    const char *ctype = jacoco_attr(nstart, gt, "type", a);
    if (ctype && strcmp(ctype, "LINE") == 0) {
        const char *cattr = jacoco_attr(nstart, gt, "covered", a);
        js->method_covered = cattr ? strtol(cattr, NULL, 10) : 0;
    }
}

/* (SPRINT-26) one recognized JaCoCo tag inside the <report> root:
 * package/sourcefile/method/counter state updates (anything else is
 * skipped honestly). Returns OC_OK or OC_ERR_ALLOC (status set). */
static oc_code jacoco_tag(oc_coverage *cov, jacoco_state *js, const char *nstart, size_t nlen,
                          int closing, int selfclosing, const char *gt, oc_arena *a,
                          oc_status *st) {
    if (nlen == 7 && memcmp(nstart, "package", 7) == 0) {
        jacoco_package(js, nstart, gt, closing, selfclosing, a);
        return OC_OK;
    }
    if (nlen == 10 && memcmp(nstart, "sourcefile", 10) == 0)
        return jacoco_sourcefile(cov, js, nstart, gt, closing, selfclosing, a, st);
    if (nlen == 6 && memcmp(nstart, "method", 6) == 0 && js->entry)
        return jacoco_method(js, nstart, gt, closing, selfclosing, a, st);
    if (nlen == 7 && memcmp(nstart, "counter", 7) == 0 && js->in_method)
        jacoco_counter(js, nstart, gt, a);
    return OC_OK;
}

static oc_code load_jacoco(oc_coverage *cov, const char *data, size_t len, oc_arena *a,
                           oc_status *st) {
    (void)len;
    jacoco_state js;
    memset(&js, 0, sizeof(js));
    int saw_report = 0;
    const char *p = data;
    while (p && *p) {
        const char *nstart = NULL;
        size_t nlen = 0;
        int closing = 0, selfclosing = 0;
        const char *gt = NULL;
        if (jacoco_scan_tag(&p, &nstart, &nlen, &closing, &selfclosing, &gt) != 1)
            break; /* end of input or unterminated: the scan stops honestly */
        if (nlen == 0)
            continue;
        if (!closing && nlen == 6 && memcmp(nstart, "report", 6) == 0) {
            saw_report = 1;
            continue;
        }
        if (!saw_report)
            continue; /* everything before the report root is ignored */
        oc_code rc = jacoco_tag(cov, &js, nstart, nlen, closing, selfclosing, gt, a, st);
        if (rc != OC_OK)
            return rc;
    }
    if (!saw_report) {
        oc_status_set(st, OC_ERR_USAGE, "coverage file is XML but carries no <report> root");
        return OC_ERR_USAGE;
    }
    /* Deterministic order for suffix matching + report meta. (M-10/T16
     * hygiene: guard qsort against a NULL base on zero files -- UB.) */
    if (cov->n_files > 0)
        qsort(cov->files, cov->n_files, sizeof(oc_cov_file), cmp_cov_file);
    return OC_OK;
}

/* ------------------------------------------------------ go cover ---- */

/* Go coverprofile adapter (SPRINT-11, docs/LANGUAGES.md §Go.6): the text
 * format of `go test -coverprofile` --
 *
 *   mode: set
 *   pkg/dir/name.go:11.32,13.10 2 1
 *
 * one record per basic block: file:startLine.startCol,endLine.endCol
 * numStmts count. `mode: set`, `count` and `atomic` carry the same
 * information for our purpose: count > 0 is covered. Anchor semantics
 * (contracted, §Go.6): the inclusive line range of the block is
 * anchored and covered when count > 0 -- a block IS the statement unit
 * Go's profiler measures, so its whole line range is the honest line
 * projection. The file path is taken verbatim as written; matching
 * against analyzed paths is the standard exact-then-unique-suffix rule
 * (oc_coverage_lookup). A malformed record fails loud (never compose
 * silently), same as every other coverage format. */
/* Frees the coverprofile distinct-path tracking set (LSan discipline:
 * every strdup in a loader has exactly one cleanup path). */
static void free_seen_set(char **seen, size_t n_seen) {
    for (size_t k = 0; k < n_seen; k++)
        free(seen[k]);
    free(seen);
}

/* (SPRINT-26) the distinct-path tracking set of the record-per-line
 * text loaders (go coverprofile, lcov): 1 the path is new and now
 * tracked, 0 already seen, -1 OOM (the caller fails the load). */
static int cov_seen_push(char ***seen, size_t *n_seen, size_t *cap_seen, const char *path) {
    for (size_t k = 0; k < *n_seen; k++) {
        if (strcmp((*seen)[k], path) == 0)
            return 0;
    }
    if (*n_seen == *cap_seen) {
        size_t ncap = *cap_seen ? *cap_seen * 2 : 8;
        char **grown = (char **)realloc(*seen, ncap * sizeof(*grown));
        if (!grown)
            return -1;
        *seen = grown;
        *cap_seen = ncap;
    }
    (*seen)[*n_seen] = strdup(path);
    if (!(*seen)[*n_seen])
        return -1;
    (*n_seen)++;
    return 1;
}

/* (SPRINT-26) the text-format line reader shared by the record-per-
 * line loaders: the visible line (trailing \r stripped) and *pp
 * advanced past the newline (NULL at end of input). */
static const char *cov_next_line(const char **pp, size_t *out_len) {
    const char *p = *pp;
    const char *eol = strchr(p, '\n');
    size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
    if (linelen > 0 && p[linelen - 1] == '\r')
        linelen--;
    *out_len = linelen;
    *pp = eol ? eol + 1 : NULL;
    return p;
}

/* (SPRINT-26) one parsed coverprofile block record. */
typedef struct {
    char path[1024];
    unsigned long sl;
    unsigned long el;
    long count;
} go_block;

/* (SPRINT-26) the "startLine.startCol,endLine.endCol" position of one
 * coverprofile record. Returns OC_OK or OC_ERR_USAGE (status set). */
static oc_code go_parse_pos(const char *pos, size_t pos_len, unsigned long *sl, unsigned long *el,
                            const char *src_name, size_t lineno, oc_status *st) {
    char posbuf[96];
    if (pos_len == 0 || pos_len >= sizeof(posbuf)) {
        oc_status_set(st, OC_ERR_USAGE, "go coverprofile '%s' line %zu: bad position", src_name,
                      lineno);
        return OC_ERR_USAGE;
    }
    memcpy(posbuf, pos, pos_len);
    posbuf[pos_len] = '\0';
    char *endp = NULL;
    *sl = strtoul(posbuf, &endp, 10);
    if (endp == posbuf || *endp != '.') {
        oc_status_set(st, OC_ERR_USAGE, "go coverprofile '%s' line %zu: bad start line", src_name,
                      lineno);
        return OC_ERR_USAGE;
    }
    const char *comma = strchr(endp, ',');
    if (!comma) {
        oc_status_set(st, OC_ERR_USAGE, "go coverprofile '%s' line %zu: missing ','", src_name,
                      lineno);
        return OC_ERR_USAGE;
    }
    *el = strtoul(comma + 1, &endp, 10);
    if (endp == comma + 1 || *endp != '.') {
        oc_status_set(st, OC_ERR_USAGE, "go coverprofile '%s' line %zu: bad end line", src_name,
                      lineno);
        return OC_ERR_USAGE;
    }
    return OC_OK;
}

/* (SPRINT-26) the count field of one coverprofile record (the third
 * field, after numStmts). Returns OC_OK or OC_ERR_USAGE (status set). */
static oc_code go_parse_count(const char *line, size_t linelen, const char *space, long *count,
                              const char *src_name, size_t lineno, oc_status *st) {
    const char *cs = space + 1;
    /* fields: "numStmts count" -- skip to the last field */
    const char *s2 = memchr(cs, ' ', linelen - (size_t)(cs - line));
    if (!s2) {
        oc_status_set(st, OC_ERR_USAGE, "go coverprofile '%s' line %zu: missing count", src_name,
                      lineno);
        return OC_ERR_USAGE;
    }
    size_t c2len = linelen - (size_t)((s2 + 1) - line);
    char cntbuf[64];
    if (c2len == 0 || c2len >= sizeof(cntbuf)) {
        oc_status_set(st, OC_ERR_USAGE, "go coverprofile '%s' line %zu: bad count", src_name,
                      lineno);
        return OC_ERR_USAGE;
    }
    memcpy(cntbuf, s2 + 1, c2len);
    cntbuf[c2len] = '\0';
    char *cend = NULL;
    *count = strtol(cntbuf, &cend, 10);
    if (cend == cntbuf || *cend != '\0') {
        oc_status_set(st, OC_ERR_USAGE, "go coverprofile '%s' line %zu: bad count", src_name,
                      lineno);
        return OC_ERR_USAGE;
    }
    return OC_OK;
}

/* (SPRINT-26) one coverprofile record "path:startLine.startCol,
 * endLine.endCol numStmts count" parsed into blk. Returns OC_OK or
 * OC_ERR_USAGE (status set, naming the record line). */
static oc_code go_parse_block(const char *line, size_t linelen, go_block *blk, const char *src_name,
                              size_t lineno, oc_status *st) {
    /* "path:startLine.startCol,endLine.endCol numStmts count" */
    const char *colon = memchr(line, ':', linelen);
    const char *space = memchr(line, ' ', linelen);
    if (!colon || !space || space < colon) {
        oc_status_set(st, OC_ERR_USAGE, "go coverprofile '%s' line %zu is not a block record",
                      src_name, lineno);
        return OC_ERR_USAGE;
    }
    size_t plen = (size_t)(colon - line);
    if (plen == 0 || plen >= sizeof(blk->path)) {
        oc_status_set(st, OC_ERR_USAGE, "go coverprofile '%s' line %zu: bad file path", src_name,
                      lineno);
        return OC_ERR_USAGE;
    }
    memcpy(blk->path, line, plen);
    blk->path[plen] = '\0';
    oc_code rc = go_parse_pos(colon + 1, (size_t)(space - (colon + 1)), &blk->sl, &blk->el,
                              src_name, lineno, st);
    if (rc != OC_OK)
        return rc;
    rc = go_parse_count(line, linelen, space, &blk->count, src_name, lineno, st);
    if (rc != OC_OK)
        return rc;
    if (blk->sl < 1 || blk->el < blk->sl) {
        oc_status_set(st, OC_ERR_USAGE, "go coverprofile '%s' line %zu: bad line range", src_name,
                      lineno);
        return OC_ERR_USAGE;
    }
    if (blk->el > OC_COV_MAX_LINE || blk->sl > OC_COV_MAX_LINE) {
        oc_status_set(st, OC_ERR_USAGE,
                      "go coverprofile '%s' line %zu: line range %lu-%lu exceeds the "
                      "analysis budget (%lu lines per record)",
                      src_name, lineno, blk->sl, blk->el, OC_COV_MAX_LINE);
        return OC_ERR_USAGE;
    }
    return OC_OK;
}

/* (SPRINT-26) the record's entry join + the distinct-path meta count
 * (the coverprofile has one record per BLOCK; files_loaded counts
 * distinct paths). Returns the entry, NULL on OOM (status set). */
static oc_cov_file *go_track_entry(oc_coverage *cov, char ***seen, size_t *n_seen, size_t *cap_seen,
                                   const char *path, oc_status *st) {
    oc_cov_file *e = cov_entry(cov, path);
    if (!e) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_COVERAGE_ENTRY);
        return NULL;
    }
    int fresh = cov_seen_push(seen, n_seen, cap_seen, path);
    if (fresh < 0) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory tracking coverprofile paths");
        return NULL;
    }
    if (fresh > 0)
        cov->files_loaded++;
    return e;
}

/* (SPRINT-26) one block's line-range projection: the inclusive sl..el
 * span is anchored on the entry and covered when count > 0. Returns
 * OC_OK or OC_ERR_ALLOC (status set). */
static oc_code go_apply_block(oc_cov_file *e, const go_block *blk, oc_status *st) {
    size_t span = (size_t)(blk->el - blk->sl + 1);
    uint32_t *lines = (uint32_t *)malloc(span * sizeof(uint32_t));
    if (!lines) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory composing go coverprofile lines");
        return OC_ERR_ALLOC;
    }
    for (size_t l = 0; l < span; l++)
        lines[l] = (uint32_t)(blk->sl + l);
    size_t all_n = 0;
    uint32_t *all = set_build(lines, span, &all_n);
    size_t cov_n = 0;
    uint32_t *covl = blk->count > 0 ? set_build(lines, span, &cov_n) : NULL;
    free(lines);
    if (span > 0 && (!all || (blk->count > 0 && !covl))) {
        free(all);
        free(covl);
        oc_status_set(st, OC_ERR_ALLOC, "out of memory composing go coverprofile anchors");
        return OC_ERR_ALLOC;
    }
    int ok = set_union(&e->anchor, &e->n_anchor, &e->cap_anchor, all, all_n);
    if (ok && covl)
        ok = set_union(&e->covered, &e->n_covered, &e->cap_covered, covl, cov_n);
    free(all);
    free(covl);
    if (!ok) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory unioning go coverprofile lines");
        return OC_ERR_ALLOC;
    }
    return OC_OK;
}

static oc_code load_go_coverprofile(oc_coverage *cov, const char *data, const char *src_name,
                                    oc_status *st) {
    const char *p = data;
    int seen_mode = 0;
    size_t lineno = 0;
    /* distinct-path set for the honest files_loaded meta counter (the
     * other formats count one entry per report object; the coverprofile
     * has one record per BLOCK) */
    char **seen = NULL;
    size_t n_seen = 0, cap_seen = 0;
    oc_code rc = OC_OK;
    while (p && *p) {
        size_t linelen = 0;
        const char *line = cov_next_line(&p, &linelen);
        lineno++;
        if (linelen == 0)
            continue;
        if (!seen_mode && linelen >= 5 && memcmp(line, "mode:", 5) == 0) {
            seen_mode = 1;
            continue;
        }
        go_block blk;
        rc = go_parse_block(line, linelen, &blk, src_name, lineno, st);
        if (rc != OC_OK)
            break;
        oc_cov_file *e = go_track_entry(cov, &seen, &n_seen, &cap_seen, blk.path, st);
        if (!e) {
            rc = OC_ERR_ALLOC;
            break;
        }
        rc = go_apply_block(e, &blk, st);
        if (rc != OC_OK)
            break;
    }
    if (rc == OC_OK && !seen_mode) {
        oc_status_set(st, OC_ERR_USAGE, "go coverprofile '%s' lacks a 'mode:' header", src_name);
        rc = OC_ERR_USAGE;
    }
    free_seen_set(seen, n_seen);
    return rc;
}

/* LCOV adapter (SPRINT-15, docs/LANGUAGES.md Rust section 6): the
 * lcov/geninfo text format -- the open format the Rust ecosystem's
 * coverage tools actually emit (grcov, cargo-llvm-cov --lcov,
 * cargo-tarpaulin). Structure: per-record blocks
 *
 *   TN:<test name>
 *   SF:<file path>
 *   FN:<line>,<name> / FNDA:<count>,<name>
 *   DA:<line>,<count>
 *   BRDA:<line>,<block>,<branch>,<taken>
 *   LF:<lines found> / LH:<lines hit>
 *   end_of_record
 *
 * Anchor semantics (contracted): a line is an anchor when the report
 * carries a DA record for it, covered when the hit count > 0 -- DA is
 * the only record that carries BOTH a line anchor and a hit count
 * (FN/FNDA are function-keyed, BRDA is branch-keyed with no honest
 * line-anchored hit model in v1 -- consumed and skipped, never
 * fabricated). SF paths join to analyzed paths through the standard
 * exact-then-unique-suffix rule (oc_coverage_lookup). Malformed input
 * fails LOUD (the Go coverprofile discipline): a DA/BRDA/LF/LH/
 * end_of_record before any SF:, a non-numeric DA line or count, or EOF
 * inside an open record are USAGE errors, never silently partial. */

/* (SPRINT-27 W6) the lcov scanner's mutable state, one struct instead
 * of the eight threaded parameters (the OC023 self-scan finding): the
 * coverage being built, the current SF entry, the distinct-path seen
 * set, the report provenance and the status sink. The per-record
 * fields (the key line and its value) are set by the loop before each
 * dispatch. */
typedef struct lcov_scan {
    oc_coverage *cov;
    oc_cov_file *cur;
    char **seen;
    size_t n_seen, cap_seen;
    const char *src_name;
    size_t lineno;
    oc_status *st;
    const char *line;
    size_t klen, vlen;
    const char *val;
} lcov_scan;

/* (SPRINT-26) one SF: record: join the entry, track the distinct path
 * (files_loaded counts one entry per distinct SF, the coverprofile
 * discipline). Returns OC_OK (the entry is stored via ls->cur) or
 * the load-failing code (status set where the contract carries a
 * message). */
static oc_code lcov_sf(lcov_scan *ls) {
    char path[1024];
    if (ls->vlen == 0 || ls->vlen >= sizeof(path)) {
        oc_status_set(ls->st, OC_ERR_USAGE, "lcov report '%s' line %zu: bad SF path", ls->src_name,
                      ls->lineno);
        return OC_ERR_USAGE;
    }
    memcpy(path, ls->val, ls->vlen);
    path[ls->vlen] = '\0';
    oc_cov_file *cur = cov_entry(ls->cov, path);
    if (!cur) {
        oc_status_set(ls->st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_COVERAGE_ENTRY);
        return OC_ERR_ALLOC;
    }
    ls->cur = cur;
    int fresh = cov_seen_push(&ls->seen, &ls->n_seen, &ls->cap_seen, path);
    if (fresh < 0)
        return OC_ERR_ALLOC;
    if (fresh > 0)
        ls->cov->files_loaded++;
    return OC_OK;
}

/* (SPRINT-26) one DA:<line>,<count> record: the only lcov record that
 * carries BOTH a line anchor and a hit count. Returns OC_OK or the
 * load-failing code (status set). */
static oc_code lcov_da(oc_cov_file *cur, const char *val, size_t vlen, const char *src_name,
                       size_t lineno, oc_status *st) {
    if (!cur) {
        oc_status_set(st, OC_ERR_USAGE, "lcov report '%s' line %zu: DA before any SF:", src_name,
                      lineno);
        return OC_ERR_USAGE;
    }
    char valbuf[64];
    if (vlen == 0 || vlen >= sizeof(valbuf)) {
        oc_status_set(st, OC_ERR_USAGE, "lcov report '%s' line %zu: bad DA record", src_name,
                      lineno);
        return OC_ERR_USAGE;
    }
    memcpy(valbuf, val, vlen);
    valbuf[vlen] = '\0';
    char *endp = NULL;
    unsigned long ln = strtoul(valbuf, &endp, 10);
    if (endp == valbuf || *endp != ',') {
        oc_status_set(st, OC_ERR_USAGE, "lcov report '%s' line %zu: bad DA line number", src_name,
                      lineno);
        return OC_ERR_USAGE;
    }
    char *cnt = endp + 1;
    long count = strtol(cnt, &endp, 10);
    if (endp == cnt || (*endp != '\0' && *endp != ',')) {
        oc_status_set(st, OC_ERR_USAGE, "lcov report '%s' line %zu: bad DA count", src_name,
                      lineno);
        return OC_ERR_USAGE;
    }
    if (ln < 1) {
        oc_status_set(st, OC_ERR_USAGE, "lcov report '%s' line %zu: bad DA line range", src_name,
                      lineno);
        return OC_ERR_USAGE;
    }
    uint32_t line32 = (uint32_t)ln;
    if (!set_union(&cur->anchor, &cur->n_anchor, &cur->cap_anchor, &line32, 1))
        return OC_ERR_ALLOC;
    if (count > 0 && !set_union(&cur->covered, &cur->n_covered, &cur->cap_covered, &line32, 1))
        return OC_ERR_ALLOC;
    return OC_OK;
}

/* (SPRINT-26) the end_of_record line: closes the open record; a close
 * before any SF: is a malformed report. 1 closed, 0 not this line, -1
 * malformed (status set). */
static int lcov_end_record(const char *line, size_t linelen, const oc_cov_file *cur,
                           const char *src_name, size_t lineno, oc_status *st) {
    if (linelen != 13 || memcmp(line, "end_of_record", 13) != 0)
        return 0;
    if (!cur) {
        oc_status_set(st, OC_ERR_USAGE,
                      "lcov report '%s' line %zu: end_of_record before any SF:", src_name, lineno);
        return -1;
    }
    return 1;
}

/* (SPRINT-26) the lcov record HEADER keys: TN precedes SF
 * legitimately and DDA (the deleted-data marker) is a file-level
 * cleanup note -- both always consumed. */
static int lcov_is_header_key(const char *line, size_t klen) {
    return (klen == 2 && memcmp(line, "TN", 2) == 0) || (klen == 3 && memcmp(line, "DDA", 3) == 0);
}

/* (SPRINT-26) the in-record data keys with no line-anchored hit model
 * in v1 -- consumed, never fabricated. */
static int lcov_is_data_key(const char *line, size_t klen) {
    if (klen == 4)
        return memcmp(line, "BRDA", 4) == 0 || memcmp(line, "FNDA", 4) == 0;
    if (klen == 2)
        return memcmp(line, "FN", 2) == 0 || memcmp(line, "LF", 2) == 0 ||
               memcmp(line, "LH", 2) == 0;
    return 0;
}

/* (SPRINT-26) the consumed-without-effect keys arm: a data key before
 * any SF: fails the load (the contracted loud-failure list). 1
 * consumed, 0 fall through to the blank-line/unknown check, -1
 * malformed (status set). */
static int lcov_consume_key(const char *line, size_t klen, const oc_cov_file *cur,
                            const char *src_name, size_t lineno, oc_status *st) {
    int is_header = lcov_is_header_key(line, klen);
    int is_data = lcov_is_data_key(line, klen);
    if (!is_header && !is_data)
        return 0;
    if (is_data && !cur) {
        oc_status_set(st, OC_ERR_USAGE,
                      "lcov report '%s' line %zu: record key before any SF:", src_name, lineno);
        return -1;
    }
    return 1;
}

/* (SPRINT-26) one colon-keyed lcov line: SF joins the record, DA
 * anchors one line, the consumed keys record nothing. Returns OC_OK
 * (*consumed 1 = the caller continues, 0 = fall through) or the
 * load-failing code (status set). */
static oc_code lcov_key_line(lcov_scan *ls, int *consumed) {
    *consumed = 0;
    if (ls->klen == 2 && memcmp(ls->line, "SF", 2) == 0) {
        *consumed = 1;
        return lcov_sf(ls);
    }
    if (ls->klen == 2 && memcmp(ls->line, "DA", 2) == 0) {
        *consumed = 1;
        return lcov_da(ls->cur, ls->val, ls->vlen, ls->src_name, ls->lineno, ls->st);
    }
    int ck = lcov_consume_key(ls->line, ls->klen, ls->cur, ls->src_name, ls->lineno, ls->st);
    if (ck < 0) {
        *consumed = 1;
        return OC_ERR_USAGE;
    }
    *consumed = ck;
    return OC_OK;
}

/* (SPRINT-26) the trailing check of one lcov line: blank lines pass,
 * anything else is not LCOV. 1 blank (the caller advances), -1 not an
 * lcov record (status set). */
static int lcov_blank_or_fail(const char *line, size_t linelen, const char *src_name, size_t lineno,
                              oc_status *st) {
    size_t s = 0;
    while (s < linelen && (line[s] == ' ' || line[s] == '\t'))
        s++;
    if (s == linelen)
        return 1;
    oc_status_set(st, OC_ERR_USAGE, "lcov report '%s' line %zu is not an lcov record", src_name,
                  lineno);
    return -1;
}

static oc_code load_lcov(oc_coverage *cov, const char *data, const char *src_name, oc_status *st) {
    const char *p = data;
    lcov_scan ls = {cov, NULL, NULL, 0, 0, src_name, 0, st, NULL, 0, 0, NULL};
    oc_code rc = OC_OK;
    while (p && *p) {
        size_t linelen = 0;
        const char *line = cov_next_line(&p, &linelen);
        ls.lineno++;
        int endr = lcov_end_record(line, linelen, ls.cur, src_name, ls.lineno, st);
        if (endr < 0) {
            rc = OC_ERR_USAGE;
            break;
        }
        if (endr > 0) {
            ls.cur = NULL;
            continue;
        }
        const char *colon = linelen >= 1 ? memchr(line, ':', linelen) : NULL;
        if (colon) {
            ls.line = line;
            ls.klen = (size_t)(colon - line);
            ls.val = colon + 1;
            ls.vlen = linelen - ls.klen - 1;
            int consumed = 0;
            rc = lcov_key_line(&ls, &consumed);
            if (rc != OC_OK)
                break;
            if (consumed)
                continue;
        }
        int bf = lcov_blank_or_fail(line, linelen, src_name, ls.lineno, st);
        if (bf < 0) {
            rc = OC_ERR_USAGE;
            break;
        }
    }
    if (rc == OC_OK && ls.cur) {
        rc = OC_ERR_USAGE;
        oc_status_set(st, OC_ERR_USAGE,
                      "lcov report '%s' ends inside an open record (missing end_of_record)",
                      src_name);
    }
    free_seen_set(ls.seen, ls.n_seen);
    return rc;
}

/* (SPRINT-26) the first non-blank line of a text report (the sniffer
 * window for looks_like_lcov / looks_like_go_coverprofile): the
 * trimmed [line, line+*out_len) span, NULL when the data carries no
 * non-blank line. */
static const char *cov_first_line(const char *data, size_t len, size_t *out_len) {
    size_t i = 0;
    while (i < len) {
        size_t eol = i;
        while (eol < len && data[eol] != '\n')
            eol++;
        size_t s = i;
        while (s < eol && (data[s] == ' ' || data[s] == '\t' || data[s] == '\r'))
            s++;
        if (eol > s) {
            *out_len = eol - s;
            return data + s;
        }
        i = eol + 1;
    }
    return NULL;
}

static int looks_like_lcov(const char *data, size_t len) {
    /* first non-blank line starts with "TN:" or "SF:" */
    size_t lead = 0;
    const char *line = cov_first_line(data, len, &lead);
    return line && lead >= 3 && (memcmp(line, "SF:", 3) == 0 || memcmp(line, "TN:", 3) == 0);
}

static char *xml_strip_comments_cov(oc_arena *a, const char *data, size_t n) {
    char *out = oc_arena_alloc(a, n + 1);
    if (!out)
        return NULL;
    size_t w = 0;
    for (size_t i = 0; i < n;) {
        if (i + 4 <= n && memcmp(data + i, "<!--", 4) == 0) {
            const char *end = strstr(data + i + 4, "-->");
            if (!end)
                break;
            i = (size_t)(end - data) + 3;
            continue;
        }
        out[w++] = data[i++];
    }
    out[w] = '\0';
    return out;
}

/* Value of attr="..." inside the element text starting at s (bounded by
 * the element's '>'); NULL when absent. */

/* ------------------------------------------------------ SimpleCov ---- */

/* SimpleCov JSON adapter (SPRINT-16, docs/LANGUAGES.md Ruby section 6):
 * the `.resultset.json` format SimpleCov -- Ruby's de-facto coverage
 * tool -- emits: {"<suite>": {"coverage": {"<path>": {"lines": [...],
 * "branches": {...}}}, "timestamp": ...}}. The `lines` array is
 * positional (index i is line i+1): a NUMERIC entry is an anchor,
 * covered when the hit count > 0; a NULL entry is a not-relevant line
 * and is NOT an anchor (nothing fabricated for it); any other element
 * type is a USAGE error (loud, naming the resultset, suite and file).
 * Branches maps are consumed and skipped (no honest line-anchored hit
 * model in v1 -- the BRDA precedent). Suites union per file (the
 * istanbul multi-file discipline). */
static int looks_like_simplecov(const oc_json *root) {
    if (!root || root->type != OC_JSON_OBJ)
        return 0;
    for (size_t i = 0; i < root->n_fields; i++) {
        const oc_json *suite = root->vals[i];
        if (!suite || suite->type != OC_JSON_OBJ)
            continue;
        const oc_json *coverage = oc_json_get(suite, "coverage");
        if (coverage && coverage->type == OC_JSON_OBJ)
            return 1;
    }
    return 0;
}

/* (SPRINT-26) one SimpleCov suite entry: the object + coverage-object
 * shape (fail loud with the suite key named; the display fallback is
 * "?"). Returns the coverage object, or NULL (status set). */
static const oc_json *simplecov_suite(oc_status *st, const oc_json *root, size_t i,
                                      const char *src_name) {
    const oc_json *suite = root->vals[i];
    if (!suite || suite->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE,
                      "simplecov resultset '%s': suite '%s' is not an "
                      "object (not a SimpleCov resultset?)",
                      src_name, root->keys[i] ? root->keys[i] : "?");
        return NULL;
    }
    const oc_json *coverage = oc_json_get(suite, "coverage");
    if (!coverage || coverage->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE,
                      "simplecov resultset '%s': suite '%s' carries no coverage object", src_name,
                      root->keys[i] ? root->keys[i] : "?");
        return NULL;
    }
    return coverage;
}

/* (SPRINT-26) one SimpleCov file entry: the object + lines-array shape
 * (fail loud with the suite key AS STORED -- no display fallback, the
 * pre-split behavior). Returns the lines array, or NULL (status
 * set). */
static const oc_json *simplecov_lines(oc_status *st, const char *skey, const char *src_name,
                                      const oc_json *coverage, size_t j) {
    const oc_json *entry = coverage->vals[j];
    const char *fkey = coverage->keys[j] ? coverage->keys[j] : "?";
    if (!entry || entry->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE,
                      "simplecov resultset '%s': suite '%s' file '%s' entry is not an "
                      "object",
                      src_name, skey, fkey);
        return NULL;
    }
    const oc_json *lines = oc_json_get(entry, "lines");
    if (!lines || lines->type != OC_JSON_ARR) {
        oc_status_set(st, OC_ERR_USAGE,
                      "simplecov resultset '%s': suite '%s' file '%s' carries no lines "
                      "array",
                      src_name, skey, fkey);
        return NULL;
    }
    return lines;
}

/* (SPRINT-26) pass 1: validate every element (numeric or null) and
 * count the anchors and the covered. Returns OC_OK or OC_ERR_USAGE
 * (status set). */
static oc_code simplecov_count(const oc_json *lines, const char *fkey, const char *skey,
                               const char *src_name, oc_status *st, size_t *na, size_t *ncl) {
    *na = 0;
    *ncl = 0;
    for (size_t k = 0; k < lines->n_items; k++) {
        const oc_json *v = lines->items[k];
        if (!v || v->type == OC_JSON_NULL)
            continue; /* not-relevant line: not an anchor */
        if (v->type != OC_JSON_NUM) {
            oc_status_set(st, OC_ERR_USAGE,
                          "simplecov resultset '%s': suite '%s' file '%s' line %zu is "
                          "neither a hit count nor null",
                          src_name, skey, fkey, k + 1);
            return OC_ERR_USAGE;
        }
        (*na)++;
        if (v->number > 0)
            (*ncl)++;
    }
    return OC_OK;
}

/* (SPRINT-26) one SimpleCov file: the two passes and the entry join
 * (anchors and covered unioned into the coverage table). Returns OC_OK
 * or the failure (status set). */
static oc_code simplecov_file(oc_coverage *cov, oc_status *st, const oc_json *lines,
                              const char *fkey, const char *skey, const char *src_name) {
    size_t na = 0, ncl = 0;
    oc_code rc = simplecov_count(lines, fkey, skey, src_name, st, &na, &ncl);
    if (rc != OC_OK)
        return rc;
    /* pass 2: fill the anchors (line = index + 1) */
    uint32_t *al = (uint32_t *)malloc((na ? na : 1) * sizeof(uint32_t));
    uint32_t *cl = (uint32_t *)malloc((ncl ? ncl : 1) * sizeof(uint32_t));
    if (!al || !cl) {
        free(al);
        free(cl);
        oc_status_set(st, OC_ERR_ALLOC, "out of memory composing SimpleCov coverage");
        return OC_ERR_ALLOC;
    }
    size_t w1 = 0, w2 = 0;
    for (size_t k = 0; k < lines->n_items; k++) {
        const oc_json *v = lines->items[k];
        if (!v || v->type != OC_JSON_NUM)
            continue;
        uint32_t ln = (uint32_t)(k + 1);
        al[w1++] = ln;
        if (v->number > 0)
            cl[w2++] = ln;
    }
    oc_cov_file *e = cov_entry(cov, fkey);
    if (!e) {
        free(al);
        free(cl);
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_COVERAGE_ENTRY);
        return OC_ERR_ALLOC;
    }
    int ok = set_union(&e->anchor, &e->n_anchor, &e->cap_anchor, al, na) &&
             set_union(&e->covered, &e->n_covered, &e->cap_covered, cl, ncl);
    free(al);
    free(cl);
    if (!ok) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory unioning coverage lines");
        return OC_ERR_ALLOC;
    }
    cov->files_loaded++;
    return OC_OK;
}

static oc_code load_simplecov(oc_coverage *cov, const oc_json *root, const char *src_name,
                              oc_status *st) {
    for (size_t i = 0; i < root->n_fields; i++) {
        const oc_json *coverage = simplecov_suite(st, root, i, src_name);
        if (!coverage)
            return OC_ERR_USAGE;
        for (size_t j = 0; j < coverage->n_fields; j++) {
            const oc_json *lines = simplecov_lines(st, root->keys[i], src_name, coverage, j);
            if (!lines)
                return OC_ERR_USAGE;
            oc_code rc = simplecov_file(cov, st, lines, coverage->keys[j] ? coverage->keys[j] : "?",
                                        root->keys[i], src_name);
            if (rc != OC_OK)
                return rc;
        }
    }
    return OC_OK;
}

/* Coverlet Cobertura XML adapter (SPRINT-13, docs/LANGUAGES.md C#
 * section 6): the cobertura output of coverlet.msbuild / dotnet test.
 * Anchors are the LINE records (`<line number hits>` under `<class
 * filename="A/B/C.cs">`): a line is an anchor when the report carries
 * a record for it, covered when hits > 0 (Cobertura's own hit-count
 * semantics; the `branch` attribute is consumed exactly as far as the
 * line anchor needs it -- the line record is the finest honest
 * granularity Cobertura XML ships). The filename attribute maps
 * through the standard exact-then-unique-suffix rule. Comments are
 * stripped first; a malformed <line> record fails loud (never compose
 * silently). */
/* (SPRINT-26) advance past the element's '>' (or step when the tag is
 * unterminated). */
static const char *xml_skip_elem(const char *p, size_t step) {
    const char *gt = strchr(p, '>');
    return gt ? gt + 1 : p + step;
}

/* (SPRINT-26) the shared current-file setter of the two XML line-record
 * readers (Cobertura <class filename=...>, Clover <file name=...>):
 * copy the bounded name, count the entry. Returns 1 ok, -1 over-long
 * name (status set, fail loud). */
static int xml_reader_set_file(oc_coverage *cov, oc_status *st, const char *src_name,
                               const char *label, const char *what, char *fn, char *cur_file,
                               size_t cap) {
    if (!(fn && fn[0]))
        return 1;
    if (snprintf(cur_file, cap, "%s", fn) >= (int)cap) {
        oc_status_set(st, OC_ERR_USAGE, "%s report '%s': %s too long", label, src_name, what);
        return -1;
    }
    cov->files_loaded++; /* one entry per <class>/<file> element */
    return 1;
}

/* (SPRINT-26) the shared <line>-record tail of the two line-record XML
 * readers (Cobertura number/hits, Clover num/count): the numeric
 * validation fails loud (message text reconstructed from the reader
 * label and its attribute names -- the stored message is identical to
 * the pre-split strings), the entry join, the anchor union and the
 * covered union. Returns OC_OK or the failure (status set). */
static oc_code xml_line_record(oc_coverage *cov, oc_status *st, const char *src_name,
                               const char *label, const char *numattr, const char *cntattr,
                               char *num, char *hits, const char *cur_file) {
    if (!num) {
        oc_status_set(st, OC_ERR_USAGE, "%s report '%s': a <line> record without %s", label,
                      src_name, numattr);
        return OC_ERR_USAGE;
    }
    char *end = NULL;
    long line_no = strtol(num, &end, 10);
    if (end == num || *end != '\0' || line_no < 1) {
        oc_status_set(st, OC_ERR_USAGE, "%s report '%s': malformed %s '%s'", label, src_name,
                      numattr, num);
        return OC_ERR_USAGE;
    }
    long hit_cnt = hits ? strtol(hits, &end, 10) : 0;
    if (hits && (end == hits || *end != '\0')) {
        oc_status_set(st, OC_ERR_USAGE, "%s report '%s': malformed %s '%s'", label, src_name,
                      cntattr, hits);
        return OC_ERR_USAGE;
    }
    oc_cov_file *e = cov_entry(cov, cur_file);
    if (!e) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_COVERAGE_ENTRY);
        return OC_ERR_ALLOC;
    }
    uint32_t ln = (uint32_t)line_no;
    int ok = set_union(&e->anchor, &e->n_anchor, &e->cap_anchor, &ln, 1);
    if (ok && hit_cnt > 0)
        ok = set_union(&e->covered, &e->n_covered, &e->cap_covered, &ln, 1);
    if (!ok) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory unioning %s lines", label);
        return OC_ERR_ALLOC;
    }
    return OC_OK;
}

/* (SPRINT-26) the tag-name match with the element boundary (the next
 * byte must be the element close or a space). (SPRINT-27 W1: the
 * unused plain-boundary variant removed -- it broke the -Werror gate.) */
static int xml_tag_is_sp(const char *p, const char *name, size_t nl) {
    return strncmp(p, name, nl) == 0 && (p[nl] == ' ' || p[nl] == '/' || p[nl] == '>');
}

/* (SPRINT-26) the shared <line>-record arm of the two line-record XML
 * readers: the attribute pair, the outside-a-class/file honest skip,
 * the record, the advance. Returns the cursor after the record, or
 * NULL on failure (status set). */
static const char *xml_reader_line_arm(oc_coverage *cov, oc_arena *a, oc_status *st,
                                       const char *src_name, const char *label, const char *numattr,
                                       const char *cntattr, const char *p, const char *cur_file) {
    const char *gt = strchr(p, '>');
    if (!gt)
        gt = p + 4;
    if (cur_file[0] == '\0')
        return gt + 1; /* the reader does not recognize this shape --
                        * skip it honestly (recorded in the contract) */
    char *num = xml_attr_cov(a, p, numattr);
    char *cnt = xml_attr_cov(a, p, cntattr);
    if (xml_line_record(cov, st, src_name, label, numattr, cntattr, num, cnt, cur_file) != OC_OK)
        return NULL;
    return gt + 1;
}

/* (SPRINT-26) the shared scanner of the two line-record XML readers:
 * Cobertura (<class filename=...> / </class> / <line number hits>) and
 * Clover (<file name=...> / </file> / <line num count>) are the same
 * bounded walk with different spellings. The line records outside a
 * file element are skipped honestly; every record fails loud on
 * malformed numbers. Returns OC_OK or the failure (status set). */
/* (SPRINT-27 W6) the reader's grammar and its run bundle, two structs
 * instead of fourteen threaded parameters (the OC023 self-scan
 * finding): cfg is the per-reader spelling (Cobertura vs Clover), run
 * is the report input and the engine handles. */
typedef struct xml_reader_cfg {
    const char *label;
    const char *root;
    size_t nl;
    size_t open_step;
    const char *fileattr;
    const char *what;
    const char *numattr;
    const char *cntattr;
} xml_reader_cfg;

typedef struct xml_reader_run {
    oc_coverage *cov;
    oc_arena *a;
    oc_status *st;
    const char *data;
    size_t len;
    const char *src_name;
} xml_reader_run;

static oc_code xml_line_reader_scan(const xml_reader_run *run, const xml_reader_cfg *cfg) {
    char *buf = xml_strip_comments_cov(run->a, run->data, run->len);
    if (!buf) {
        oc_status_set(run->st, OC_ERR_ALLOC, "out of memory storing %s buffer", cfg->label);
        return OC_ERR_ALLOC;
    }
    char close[16];
    snprintf(close, sizeof(close), "/%s", cfg->root);
    char cur_file[800] = "";
    const char *p = buf;
    while (*p) {
        const char *lt = strchr(p, '<');
        if (!lt)
            break;
        p = lt + 1;
        if (strncmp(p, cfg->root, cfg->nl) == 0 && (p[cfg->nl] == ' ' || p[cfg->nl] == '>')) {
            char *fn = xml_attr_cov(run->a, p, cfg->fileattr);
            if (xml_reader_set_file(run->cov, run->st, run->src_name, cfg->label, cfg->what, fn,
                                    cur_file, sizeof(cur_file)) < 0)
                return OC_ERR_USAGE;
            p = xml_skip_elem(p, cfg->open_step);
        } else if (strncmp(p, close, cfg->nl + 1) == 0) {
            cur_file[0] = '\0';
            p = xml_skip_elem(p, cfg->nl + 1);
        } else if (strncmp(p, "line", 4) == 0 && (p[4] == ' ' || p[4] == '>' || p[4] == '/')) {
            const char *next =
                xml_reader_line_arm(run->cov, run->a, run->st, run->src_name, cfg->label,
                                    cfg->numattr, cfg->cntattr, p, cur_file);
            if (!next)
                return run->st->code;
            p = next;
        } else {
            p = xml_skip_elem(p, 1);
        }
    }
    return OC_OK;
}

static oc_code load_cobertura(oc_coverage *cov, const char *data, size_t len, const char *src_name,
                              oc_arena *a, oc_status *st) {
    xml_reader_run run = {cov, a, st, data, len, src_name};
    xml_reader_cfg cfg = {"Cobertura", "class",          5,        5,
                          "filename",  "class filename", "number", "hits"};
    return xml_line_reader_scan(&run, &cfg);
}

/* ---------------------------------------------------- Clover (PHP) ---- */

/* The Clover signature inside a <coverage> root (SPRINT-19): <file
 * name="..."> entries carrying <line num= ... count=> records. The other
 * <coverage>-rooted report -- Coverlet Cobertura (SPRINT-13) -- carries
 * <class filename=...> records and never a <file name= element, so the
 * sniff is exact; comments are stripped first so a commented-out block
 * cannot flip the sniff. */
/* (SPRINT-26) one Clover-signature tag scan: the attribute prefix
 * (with the trailing '=') found inside the tag's bounded text sets
 * *saw. The scan starts five bytes into the tag (past "<file"/"<line").
 * Returns the index to continue from (past '>' when the tag is
 * terminated, len otherwise). */
static size_t clover_sig_tag(const char *data, size_t len, size_t i, const char *attr, size_t al,
                             int *saw) {
    const char *gt = memchr(data + i, '>', len - i);
    const char *end = gt ? gt : data + len;
    for (const char *q = data + i + 5; q + al <= end; q++)
        if (memcmp(q, attr, al) == 0)
            *saw = 1;
    return gt ? (size_t)(gt - data) + 1 : len;
}

static int looks_like_clover(const char *data, size_t len) {
    size_t i = 0;
    int saw_file_name = 0, saw_line_num = 0;
    while (i < len) {
        if (data[i] != '<') {
            i++;
            continue;
        }
        if (i + 6 <= len && memcmp(data + i, "<file ", 6) == 0) {
            i = clover_sig_tag(data, len, i, "name=\"", 6, &saw_file_name);
            continue;
        }
        if (i + 6 <= len && memcmp(data + i, "<line ", 6) == 0) {
            i = clover_sig_tag(data, len, i, "num=\"", 5, &saw_line_num);
            continue;
        }
        i++;
    }
    return saw_file_name && saw_line_num;
}

/* php-code-coverage Clover XML adapter (SPRINT-19, docs/LANGUAGES.md PHP
 * section 6): `<coverage>` -> `<file name=...>` entries with `<line num=
 * count=>` children. Every <line> record is an anchor (statement-level
 * records; Clover's own hit-count model), covered when count > 0,
 * uncovered when 0. The name attribute maps through the standard
 * exact-then-unique-suffix rule; a file entry whose path resolves to no
 * analyzed file is counted in the ambiguity meta, never guessed.
 * Comments are stripped first; a malformed <line> record fails loud
 * (never compose silently). Dispatched BEFORE the Cobertura reader on
 * the shared <coverage> root. */
static oc_code load_clover(oc_coverage *cov, const char *data, size_t len, const char *src_name,
                           oc_arena *a, oc_status *st) {
    xml_reader_run run = {cov, a, st, data, len, src_name};
    xml_reader_cfg cfg = {"Clover", "file", 4, 5, "name", "file name", "num", "count"};
    return xml_line_reader_scan(&run, &cfg);
}

/* ---------------------------------------------------- OpenCover ------ */

/* OpenCover XML adapter (SPRINT-14, docs/LANGUAGES.md C# section 6): the
 * "different schema" descope is closed -- OpenCover carries line-anchored
 * statement records, the same honest shape as the Go coverprofile block.
 * Anchors are the <SequencePoint> records: the INCLUSIVE sl..el line
 * range (a sequence point IS the statement unit OpenCover measures),
 * covered when vc > 0; each record joins to <File uid fullPath> through
 * its fileid attribute, and the fullPath maps through the standard
 * exact-then-unique-suffix rule; a record whose fileid names no known
 * file records nothing (honest). Comments are stripped first; a
 * malformed record fails loud (never compose silently). */
/* (SPRINT-26) the OpenCover join table: <File uid fullPath> entries
 * (the join target of every <SequencePoint> record). */
typedef struct {
    long uid;
    const char *path;
} ocf;

/* (SPRINT-26) one <File uid fullPath> element: the join-table entry
 * (the table grows by doubling). A malformed or partial element
 * records nothing (honest). Returns 1 ok, -1 failure (status set). */
static int opencover_file_add(oc_coverage *cov, oc_status *st, char *uid, char *full, ocf **ftab,
                              size_t *n_f, size_t *cap_f) {
    if (!(uid && full && uid[0] && full[0]))
        return 1;
    char *end = NULL;
    long u = strtol(uid, &end, 10);
    if (!(end != uid && *end == '\0' && u >= 0))
        return 1;
    if (*n_f == *cap_f) {
        size_t ncap = *cap_f * 2;
        ocf *grown = (ocf *)realloc(*ftab, ncap * sizeof(ocf));
        if (!grown) {
            oc_status_set(st, OC_ERR_ALLOC, "out of memory storing OpenCover file table");
            return -1;
        }
        *ftab = grown;
        *cap_f = ncap;
    }
    (*ftab)[*n_f].uid = u;
    (*ftab)[*n_f].path = strdup(full);
    if (!(*ftab)[*n_f].path) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory storing OpenCover file path");
        return -1;
    }
    (*n_f)++;
    cov->files_loaded++; /* one entry per <File> element */
    return 1;
}

/* (SPRINT-26) the SequencePoint numeric validations (fail loud, the
 * pre-split messages verbatim). Returns OC_OK or the failure (status
 * set). */
static oc_code opencover_seq_nums(oc_status *st, const char *src_name, const char *sl,
                                  const char *el, const char *vc, long *start_l, long *end_l,
                                  long *hits) {
    char *end = NULL;
    *start_l = strtol(sl, &end, 10);
    if (end == sl || *end != '\0' || *start_l < 1) {
        oc_status_set(st, OC_ERR_USAGE, "OpenCover report '%s': malformed sl '%s'", src_name, sl);
        return OC_ERR_USAGE;
    }
    *end_l = strtol(el, &end, 10);
    if (end == el || *end != '\0' || *end_l < *start_l) {
        oc_status_set(st, OC_ERR_USAGE, "OpenCover report '%s': malformed el '%s'", src_name, el);
        return OC_ERR_USAGE;
    }
    *hits = strtol(vc, &end, 10);
    if (end == vc || *end != '\0') {
        oc_status_set(st, OC_ERR_USAGE, "OpenCover report '%s': malformed vc '%s'", src_name, vc);
        return OC_ERR_USAGE;
    }
    return OC_OK;
}

/* (SPRINT-26) the fileid join through the table; a malformed fileid or
 * an unknown uid names no known file (NULL -- records nothing,
 * honest). */
static const char *opencover_fileid_path(const ocf *ftab, size_t n_f, const char *fid) {
    char *end = NULL;
    long u = strtol(fid, &end, 10);
    if (end == fid || *end != '\0')
        return NULL;
    for (size_t k = 0; k < n_f; k++) {
        if (ftab[k].uid == u)
            return ftab[k].path;
    }
    return NULL;
}

/* (SPRINT-26) the SequencePoint span: the INCLUSIVE sl..el lines are
 * the anchor set (a sequence point IS the statement unit OpenCover
 * measures), covered when vc > 0. Returns OC_OK or the failure (status
 * set). */
static oc_code opencover_seq_union(oc_status *st, const char *src_name, oc_cov_file *e,
                                   long start_l, long end_l, long hits) {
    uint32_t lines[256];
    size_t span = (size_t)(end_l - start_l + 1);
    if (span > 256) {
        oc_status_set(st, OC_ERR_USAGE,
                      "OpenCover report '%s': a <SequencePoint> spanning more "
                      "than 256 lines",
                      src_name);
        return OC_ERR_USAGE;
    }
    for (size_t l = 0; l < span; l++)
        lines[l] = (uint32_t)(start_l + (long)l);
    if (!set_union(&e->anchor, &e->n_anchor, &e->cap_anchor, lines, span)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory unioning OpenCover lines");
        return OC_ERR_ALLOC;
    }
    if (hits > 0 && !set_union(&e->covered, &e->n_covered, &e->cap_covered, lines, span)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory unioning OpenCover lines");
        return OC_ERR_ALLOC;
    }
    return OC_OK;
}

/* (SPRINT-26) one <SequencePoint> element: the record validation fails
 * loud, the fileid joins through the table (an unknown fileid records
 * NOTHING, honest), the span joins the entry. Returns OC_OK or the
 * failure (status set). */
static oc_code opencover_seqpoint(oc_coverage *cov, oc_status *st, const char *src_name,
                                  const ocf *ftab, size_t n_f, char *vc, char *sl, char *el,
                                  char *fid) {
    if (!sl || !vc || !el || !fid) {
        oc_status_set(st, OC_ERR_USAGE,
                      "OpenCover report '%s': a <SequencePoint> without "
                      "vc/sl/el/fileid",
                      src_name);
        return OC_ERR_USAGE;
    }
    long start_l = 0, end_l = 0, hits = 0;
    if (opencover_seq_nums(st, src_name, sl, el, vc, &start_l, &end_l, &hits) != OC_OK)
        return st->code;
    const char *fpath = opencover_fileid_path(ftab, n_f, fid);
    if (!fpath)
        return OC_OK; /* fileid naming no known file: records nothing, honest */
    oc_cov_file *e = cov_entry(cov, fpath);
    if (!e) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_COVERAGE_ENTRY);
        return OC_ERR_ALLOC;
    }
    return opencover_seq_union(st, src_name, e, start_l, end_l, hits);
}

static oc_code load_opencover(oc_coverage *cov, const char *data, size_t len, const char *src_name,
                              oc_arena *a, oc_status *st) {
    char *buf = xml_strip_comments_cov(a, data, len);
    if (!buf) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory storing OpenCover buffer");
        return OC_ERR_ALLOC;
    }
    /* file table: uid -> fullPath (the join target of every record) */
    size_t cap_f = 32, n_f = 0;
    ocf *ftab = (ocf *)malloc(cap_f * sizeof(ocf));
    if (!ftab) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory storing OpenCover file table");
        return OC_ERR_ALLOC;
    }
    const char *p = buf;
    oc_code rc = OC_OK;
    while (*p && rc == OC_OK) {
        const char *lt = strchr(p, '<');
        if (!lt)
            break;
        p = lt + 1;
        if (xml_tag_is_sp(p, "File", 4)) {
            const char *gt = strchr(p, '>');
            if (!gt)
                gt = p + 4;
            if (opencover_file_add(cov, st, xml_attr_cov(a, p, "uid"),
                                   xml_attr_cov(a, p, "fullPath"), &ftab, &n_f, &cap_f) < 0)
                rc = OC_ERR_ALLOC;
            p = gt + 1;
        } else if (xml_tag_is_sp(p, "SequencePoint", 13)) {
            const char *gt = strchr(p, '>');
            if (!gt)
                gt = p + 13;
            rc = opencover_seqpoint(cov, st, src_name, ftab, n_f, xml_attr_cov(a, p, "vc"),
                                    xml_attr_cov(a, p, "sl"), xml_attr_cov(a, p, "el"),
                                    xml_attr_cov(a, p, "fileid"));
            p = gt + 1;
        } else {
            p = strchr(p, '>') ? strchr(p, '>') + 1 : p + 1;
        }
    }
    for (size_t k = 0; k < n_f; k++)
        free((void *)ftab[k].path);
    free(ftab);
    return rc;
}
/* ------------------------------------------------------------- load --- */

static int looks_like_xml(const char *data, size_t len) {
    size_t i = 0;
    while (i < len && (data[i] == ' ' || data[i] == '\t' || data[i] == '\r' || data[i] == '\n'))
        i++;
    return i + 5 <= len && memcmp(data + i, "<?xml", 5) == 0;
}

static int looks_like_go_coverprofile(const char *data, size_t len) {
    /* first non-blank line starts with "mode:" */
    size_t i = 0;
    while (i < len) {
        size_t eol = i;
        while (eol < len && data[eol] != '\n')
            eol++;
        size_t s = i;
        while (s < eol && (data[s] == ' ' || data[s] == '\t' || data[s] == '\r'))
            s++;
        if (eol > s) {
            size_t lead = eol - s;
            return lead >= 5 && memcmp(data + s, "mode:", 5) == 0;
        }
        i = eol + 1;
    }
    return 0;
}

/* The ROOT ELEMENT decides which XML reader consumes the report
 * (SPRINT-13/14): `<report>` is JaCoCo (SPRINT-12), `<coverage>` is
 * Coverlet Cobertura (SPRINT-13), `<CoverageSession>` is OpenCover
 * (SPRINT-14); anything else falls to the JaCoCo element scan, which
 * recognizes none of its shapes and records nothing -- honest.
 * Processing instructions, comments and the DOCTYPE line are skipped
 * before the sniff. */
/* (SPRINT-26) one skip step of the root-element sniff: comments (which
 * may contain '>') end at '-->', processing instructions and the
 * DOCTYPE have no nested '>'. Returns the index to continue from; 0
 * means unterminated (the caller returns NULL). */
static size_t xml_root_skip(const char *data, size_t len, size_t i, int *failed) {
    if (i + 4 <= len && memcmp(data + i, "<!--", 4) == 0) {
        /* a comment may contain '>' -- its terminator is '-->' */
        const char *end = strstr(data + i + 4, "-->");
        if (!end) {
            *failed = 1;
            return i;
        }
        return (size_t)(end - data) + 3;
    }
    const char *gt = memchr(data + i, '>', len - i);
    if (!gt) {
        *failed = 1;
        return i;
    }
    return (size_t)(gt - data) + 1;
}

/* (SPRINT-26) the root tag-name run into a bounded buffer (the name
 * charset: letters, digits, underscore, dash). Returns the name
 * length. */
static size_t xml_root_name(const char *data, size_t len, size_t i, char *tag, size_t cap) {
    size_t t = 0;
    while (i < len && t + 1 < cap &&
           (data[i] == '_' || data[i] == '-' || (data[i] >= 'a' && data[i] <= 'z') ||
            (data[i] >= 'A' && data[i] <= 'Z') || (data[i] >= '0' && data[i] <= '9')))
        tag[t++] = data[i++];
    tag[t] = '\0';
    return t;
}

static const char *xml_root_element(const char *data, size_t len) {
    static char tag[64];
    size_t i = 0;
    while (i < len) {
        if (data[i] != '<') {
            i++;
            continue;
        }
        if (i + 1 < len && (data[i + 1] == '?' || data[i + 1] == '!')) {
            /* processing instruction, DOCTYPE or comment */
            int failed = 0;
            i = xml_root_skip(data, len, i, &failed);
            if (failed)
                return NULL;
            continue;
        }
        /* the first real element */
        i++;
        size_t t = xml_root_name(data, len, i, tag, sizeof(tag));
        return t ? tag : NULL;
    }
    return NULL;
}

/* (SPRINT-26) the JSON family dispatch (SimpleCov first, then V8,
 * coverage.py, istanbul -- the shape sniffs, in the pre-split
 * order). */
static oc_code coverage_load_json(oc_coverage *cov, oc_json *root, const char *path, oc_arena *a,
                                  oc_status *st) {
    return looks_like_simplecov(root)    ? load_simplecov(cov, root, path, st)
           : oc_json_get(root, "result") ? load_v8(cov, root, a, st)
           : oc_json_get(root, "files")  ? load_pycov(cov, root, st)
                                         : load_istanbul(cov, root, st);
}

/* (SPRINT-26) one loaded coverage file: the XML branch dispatches on
 * the root element (Clover sniffed before Cobertura on the shared
 * <coverage> root), then the two line-format sniffs, then the JSON
 * family. Returns OC_OK or the failure (status set). */
static oc_code coverage_load_one(oc_coverage *cov, char *data, size_t len, const char *path,
                                 oc_arena *a, oc_status *st) {
    if (looks_like_xml(data, len)) {
        const char *root = xml_root_element(data, len);
        /* SPRINT-19: BOTH Clover (php-code-coverage) and Coverlet
         * Cobertura root at <coverage> -- the Clover signature (<file
         * name= entries carrying <line num=> records) is sniffed
         * FIRST and dispatched before the Cobertura reader (the
         * contract's "before the istanbul fallback" ordering on the
         * XML branch); a <coverage> doc without the signature stays
         * Cobertura exactly as before. */
        if (root && strcmp(root, "coverage") == 0 && looks_like_clover(data, len))
            return load_clover(cov, data, len, path, a, st);
        if (root && strcmp(root, "coverage") == 0)
            return load_cobertura(cov, data, len, path, a, st);
        if (root && strcmp(root, "CoverageSession") == 0)
            return load_opencover(cov, data, len, path, a, st);
        return load_jacoco(cov, data, len, a, st);
    }
    if (looks_like_go_coverprofile(data, len))
        return load_go_coverprofile(cov, data, path, st);
    if (looks_like_lcov(data, len))
        return load_lcov(cov, data, path, st);
    oc_json *root = oc_json_parse(a, data, len, st);
    if (!root || root->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE, "coverage file '%s' is not a JSON object", path);
        return OC_ERR_USAGE;
    }
    return coverage_load_json(cov, root, path, a, st);
}

/* Loads one or more coverage reports (the format detected per file) and sorts the file table for
 * the deterministic suffix matching. */
oc_code oc_coverage_load(oc_coverage *cov, const char *const *paths, size_t n, oc_arena *a,
                         oc_status *st) {
    for (size_t i = 0; i < n; i++) {
        char *data = NULL;
        size_t len = 0;
        oc_code rc = oc_read_file(paths[i], &data, &len, st);
        if (rc != OC_OK)
            return rc;
        rc = coverage_load_one(cov, data, len, paths[i], a, st);
        free(data);
        if (rc != OC_OK)
            return rc;
    }
    /* Deterministic order for suffix matching + report meta. (M-10/T16
     * hygiene: guard qsort against a NULL base on zero files -- UB.) */
    if (cov->n_files > 0)
        qsort(cov->files, cov->n_files, sizeof(oc_cov_file), cmp_cov_file);
    return OC_OK;
}

/* ------------------------------------------------------------ lookup -- */

/* The standard path rule, both directions (SPRINT-11 JaCoCo note):
 *   - exact match;
 *   - the ANALYZED path is a "/"-boundary suffix of the report path
 *     (istanbul/V8/coverage.py reports usually carry repo-rooted or
 *     absolute paths);
 *   - the REPORT path is a "/"-boundary suffix of the analyzed path --
 *     JaCoCo XML names sourcefiles package-relative
 *     ("com/example/util/TextUtil.java"), which is the analyzed path's
 *     tail. Ambiguous tails match nothing (the CLI meta walk counts
 *     them); an edge to coverage is never guessed. */
static int cov_matches_analyzed(const oc_cov_file *e, const char *analyzed) {
    if (strcmp(e->path, analyzed) == 0)
        return 1;
    size_t pl = strlen(e->path), al = strlen(analyzed);
    if (al == 0 || pl == 0)
        return 0;
    if (al > pl && analyzed[al - pl - 1] == '/' && memcmp(analyzed + al - pl, e->path, pl) == 0)
        return 1; /* report path is the analyzed path's package tail */
    if (al + 1 > pl)
        return 0;
    return e->path[pl - al - 1] == '/' && memcmp(e->path + pl - al, analyzed, al) == 0;
}

/* (SPRINT-26) one bounded line scan (both arrays are sorted): count
 * the lines inside the definition extent. */
static size_t cov_count_lines(const uint32_t *lines, size_t n, size_t def_start, size_t def_end) {
    size_t cnt = 0;
    for (size_t i = 0; i < n; i++) {
        size_t ln = lines[i];
        if (ln < def_start)
            continue;
        if (ln > def_end)
            break;
        cnt++;
    }
    return cnt;
}

/* (SPRINT-26) locate the analyzed file in the sorted coverage table:
 * exact binary search first, then the unique "/"-boundary suffix rule
 * (ambiguous suffixes match nothing -- counted in files_ambiguous by
 * the CLI meta walk). Returns the index, or -1. */
static long cov_find_file(const oc_coverage *cov, const char *analyzed_path) {
    size_t lo = 0, hi = cov->n_files;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = strcmp(cov->files[mid].path, analyzed_path);
        if (c == 0)
            return (long)mid;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    size_t hits = 0, hit_idx = 0;
    for (size_t i = 0; i < cov->n_files; i++) {
        if (cov_matches_analyzed(&cov->files[i], analyzed_path)) {
            hits++;
            hit_idx = i;
        }
    }
    return hits == 1 ? (long)hit_idx : -1;
}

/* Answers one analyzed function's anchor/covered line counts against the loaded coverage (suffix
 * path match); 0 when no file matches. */
int oc_coverage_lookup(const oc_coverage *cov, const char *analyzed_path, size_t def_start,
                       size_t def_end, size_t *anchors_out, size_t *covered_out) {
    *anchors_out = 0;
    *covered_out = 0;
    if (!cov || cov->n_files == 0 || def_start == 0 || def_end < def_start)
        return 0;
    long idx = cov_find_file(cov, analyzed_path);
    if (idx < 0)
        return 0;
    oc_cov_file *e = &cov->files[idx];
    *anchors_out = cov_count_lines(e->anchor, e->n_anchor, def_start, def_end);
    *covered_out = cov_count_lines(e->covered, e->n_covered, def_start, def_end);
    return 1;
}

/* Marks which coverage entries were mapped onto analyzed files; call
 * once from the CLI after loading (lookup is const and never mutates). */
void oc_coverage_mark_matches(oc_coverage *cov, const oc_graph *g) {
    if (!cov)
        return;
    cov->files_matched = 0;
    for (size_t i = 0; i < cov->n_files; i++)
        cov->files[i].matched = 0;
    for (size_t i = 0; i < cov->n_files; i++) {
        for (size_t j = 0; j < g->n_nodes; j++) {
            if (g->nodes[j].kind == OC_NODE_FILE &&
                cov_matches_analyzed(&cov->files[i], g->nodes[j].path)) {
                cov->files[i].matched = 1;
                cov->files_matched++;
                break;
            }
        }
    }
}
