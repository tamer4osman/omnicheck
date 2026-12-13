/* OC008 duplicate-code index -- see include/oc/dup.h for the contract.
 *
 * Implementation notes:
 *  - All retained data lives in the caller's arena. The only heap
 *    allocations are build-time scratch (file buffers, the window
 *    array, the span workspace) and every path frees it before return.
 *  - No finding ever rests on a fingerprint: candidate windows are
 *    bucketed by a 64-bit rolling hash but verified and extended by
 *    direct text comparison, and the final grouping re-verifies the
 *    full span text. Deterministic on identical inputs by construction
 *    (sorted arrays, stable tie-breaks, no map iteration order).
 *  - Cost on the 10k-file perf corpus is dominated by the window sort
 *    (~0.7M entries); lockstep extension is bounded by (seeds x span
 *    lines x members).
 */
#include "oc/dup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ util */

static uint64_t fnv1a(const char *s, size_t n) {
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) {
        h ^= (unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static int is_space_byte(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v';
}

/* Normalize one physical line into an arena string: strip CR, trim,
 * collapse internal whitespace runs to a single space. Empty input
 * yields "" (kept -- spans count physical lines). */
static char *dup_normalize_line(oc_arena *a, const char *s, size_t len) {
    size_t b = 0, e = len;
    while (b < e && is_space_byte(s[b]))
        b++;
    while (e > b && is_space_byte(s[e - 1]))
        e--;
    char *out = (char *)oc_arena_alloc(a, e - b + 1);
    if (!out)
        return NULL;
    size_t o = 0;
    int prev_space = 0;
    for (size_t i = b; i < e; i++) {
        char c = s[i];
        if (is_space_byte(c)) {
            if (prev_space)
                continue;
            out[o++] = ' ';
            prev_space = 1;
        } else {
            out[o++] = c;
            prev_space = 0;
        }
    }
    out[o] = '\0';
    return out;
}

typedef struct {
    uint64_t h;
    size_t file_idx;
    size_t start; /* 0-based first line of the window */
} dup_window;

static int cmp_window(const void *pa, const void *pb) {
    const dup_window *x = (const dup_window *)pa, *y = (const dup_window *)pb;
    if (x->h != y->h)
        return x->h < y->h ? -1 : 1;
    if (x->file_idx != y->file_idx)
        return x->file_idx < y->file_idx ? -1 : 1;
    if (x->start != y->start)
        return x->start < y->start ? -1 : 1;
    return 0;
}

typedef struct {
    size_t file_idx;
    size_t start; /* 0-based, of the EXTENDED span */
    size_t end;   /* 0-based exclusive */
} dup_span;

typedef struct {
    uint64_t hash;
    dup_span sp;
} span_entry;

static int cmp_span_entry(const void *pa, const void *pb) {
    const span_entry *x = (const span_entry *)pa, *y = (const span_entry *)pb;
    if (x->hash != y->hash)
        return x->hash < y->hash ? -1 : 1;
    size_t lx = x->sp.end - x->sp.start, ly = y->sp.end - y->sp.start;
    if (lx != ly)
        return lx < ly ? -1 : 1;
    if (x->sp.file_idx != y->sp.file_idx)
        return x->sp.file_idx < y->sp.file_idx ? -1 : 1;
    if (x->sp.start != y->sp.start)
        return x->sp.start < y->sp.start ? -1 : 1;
    return 0;
}

/* Order two finalized groups by (first-member path, first-member start,
 * first-member end); the group's first member is its location minimum
 * because members emerge from the span sort already ordered and file_idx
 * order == path order. */
static int group_before(const oc_dup_file *files, const oc_dup_group *a, const oc_dup_group *b) {
    const char *pa = files[a->members[0].file_idx].path;
    const char *pb = files[b->members[0].file_idx].path;
    int c = strcmp(pa, pb);
    if (c != 0)
        return c > 0;
    if (a->members[0].start != b->members[0].start)
        return a->members[0].start > b->members[0].start;
    return a->members[0].end > b->members[0].end;
}

/* ------------------------------------------------------------------ main */

/* (SPRINT-26) Load + clamp the OC008 tunables (the same defaults and
 * guards as before; the 65536 max_groups arena guard against silly
 * config values stays). */
static void dup_config_load(const oc_config *cfg, long long *min_block, long long *max_file_bytes,
                            long long *max_groups) {
    *min_block = oc_config_get_int(cfg, "OC008.min_block", OC_DUP_DEFAULT_MIN_BLOCK);
    *max_file_bytes = oc_config_get_int(cfg, "OC008.max_file_bytes", OC_DUP_DEFAULT_MAX_FILE_BYTES);
    *max_groups = oc_config_get_int(cfg, "OC008.max_groups", OC_DUP_DEFAULT_MAX_GROUPS);
    if (*min_block < 2)
        *min_block = 2;
    if (*max_file_bytes < 1)
        *max_file_bytes = 1;
    if (*max_groups < 1)
        *max_groups = 1;
    if (*max_groups > 65536)
        *max_groups = 65536;
}

/* (SPRINT-26) Allocate the three per-file line tables for `n` slots
 * (heap scratch, calloc-zeroed so skipped files' slots stay NULL/0).
 * Returns 0 when any calloc failed. */
static int dup_line_tables_alloc(size_t n, size_t **line_counts, uint64_t ***line_hashes,
                                 const char ****line_texts) {
    *line_counts = (size_t *)calloc(n, sizeof(size_t));
    *line_hashes = (uint64_t **)calloc(n, sizeof(uint64_t *));
    *line_texts = (const char ***)calloc(n, sizeof(const char **));
    return *line_counts != NULL && *line_hashes != NULL && *line_texts != NULL;
}

/* (SPRINT-26) Phase 1: collect the graph's file nodes into idx->files
 * (node id + path) and insertion-sort by path, so file_idx order ==
 * path order everywhere downstream. Returns 0 on arena exhaustion;
 * `n_out` is written only on success. */
static int dup_files_collect(const oc_graph *g, oc_dup_index *idx, oc_arena *a, size_t *n_out) {
    size_t n_files = 0;
    for (size_t i = 0; i < g->n_nodes; i++)
        if (g->nodes[i].kind == OC_NODE_FILE)
            n_files++;
    idx->files = (oc_dup_file *)oc_arena_alloc(a, (n_files ? n_files : 1) * sizeof(oc_dup_file));
    if (!idx->files)
        return 0;
    size_t fi = 0;
    for (size_t i = 0; i < g->n_nodes; i++) {
        if (g->nodes[i].kind != OC_NODE_FILE)
            continue;
        idx->files[fi].node_id = i;
        idx->files[fi].path = g->nodes[i].path;
        fi++;
    }
    idx->n_files = n_files;
    for (size_t i = 1; i < idx->n_files; i++) {
        oc_dup_file tmp = idx->files[i];
        size_t j = i;
        while (j > 0 && strcmp(idx->files[j - 1].path, tmp.path) > 0) {
            idx->files[j] = idx->files[j - 1];
            j--;
        }
        idx->files[j] = tmp;
    }
    *n_out = n_files;
    return 1;
}

/* (SPRINT-26) Split one file's raw bytes into normalized arena lines +
 * FNV line hashes (empty physical lines kept as ""; a trailing newline
 * leaves no phantom line). Writes the line count through `li_out`.
 * Returns 0 on arena exhaustion. */
static int dup_lines_split(oc_arena *a, const char *data, size_t len, const char **texts,
                           uint64_t *hashes, size_t *li_out) {
    size_t li = 0, ls = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i == len || data[i] == '\n') {
            if (i > ls) {
                char *norm = dup_normalize_line(a, data + ls, i - ls);
                if (!norm)
                    return 0;
                texts[li] = norm;
            } else if (i < len) {
                texts[li] = ""; /* empty physical line */
            } else {
                break; /* trailing newline: no phantom line */
            }
            hashes[li] = fnv1a(texts[li], strlen(texts[li]));
            li++;
            ls = i + 1;
        }
    }
    *li_out = li;
    return 1;
}

/* (SPRINT-26) Phase 2 per-file body: re-read one analyzed file, skip
 * (and count) oversize or empty inputs, split into normalized lines,
 * fill the file's hash/text tables. A failed re-read is a hard tool
 * error -- the graph analyzed this file, so st carries it. Returns 0
 * on hard failure; `data` is helper-owned and freed on every path,
 * exactly as the original inline body did. */
static int dup_file_lines_build(oc_arena *a, oc_dup_index *idx, size_t f, long long max_file_bytes,
                                const char ***line_texts, uint64_t **line_hashes,
                                size_t *line_counts, oc_status *st) {
    char *data = NULL;
    size_t len = 0;
    if (oc_read_file(idx->files[f].path, &data, &len, st) != OC_OK)
        return 0;
    if (len > (size_t)max_file_bytes) {
        idx->files_skipped_oversize++;
        free(data);
        return 1; /* skipped and counted, never silent */
    }
    size_t n_lines = 0;
    for (size_t i = 0; i < len; i++)
        if (data[i] == '\n')
            n_lines++;
    if (len > 0 && data[len - 1] != '\n')
        n_lines++;
    if (n_lines == 0) {
        free(data);
        return 1;
    }
    line_texts[f] = (const char **)oc_arena_alloc(a, n_lines * sizeof(char *));
    line_hashes[f] = (uint64_t *)malloc(n_lines * sizeof(uint64_t));
    if (!line_texts[f] || !line_hashes[f]) {
        free(data);
        return 0;
    }
    size_t li = 0;
    if (!dup_lines_split(a, data, len, line_texts[f], line_hashes[f], &li)) {
        free(data);
        return 0;
    }
    line_counts[f] = li;
    free(data);
    return 1;
}

/* (SPRINT-26) Phase 2 driver: normalized lines per file. line_texts
 * live in the arena; the hash arrays are heap scratch. Files larger
 * than the budget are skipped and counted (their slots stay NULL/0).
 * Returns 0 on hard failure. */
static int dup_lines_per_file(oc_arena *a, oc_dup_index *idx, size_t n_files,
                              long long max_file_bytes, const char ***line_texts,
                              uint64_t **line_hashes, size_t *line_counts, oc_status *st) {
    for (size_t f = 0; f < n_files; f++) {
        if (!dup_file_lines_build(a, idx, f, max_file_bytes, line_texts, line_hashes, line_counts,
                                  st))
            return 0;
    }
    return 1;
}

/* (SPRINT-26) Phase 3: seed K-line windows per file, fingerprinted by
 * the FNV round over the line hashes, appended to the caller's growable
 * scratch array (grown by realloc, never freed here), then sorted for
 * run detection. The qsort(NULL, 0) guard is M-10/T16 hygiene.
 * Returns 0 on realloc failure. */
static int dup_windows_seed(size_t n_files, const size_t *line_counts, uint64_t **line_hashes,
                            size_t K, dup_window **wins_io, size_t *n_wins_io,
                            size_t *cap_wins_io) {
    for (size_t f = 0; f < n_files; f++) {
        size_t n = line_counts[f];
        if (n < K)
            continue;
        for (size_t s = 0; s + K <= n; s++) {
            uint64_t h = 1469598103934665603ULL;
            for (size_t j = 0; j < K; j++) {
                h ^= line_hashes[f][s + j];
                h *= 1099511628211ULL;
            }
            if (*n_wins_io == *cap_wins_io) {
                size_t ncap = *cap_wins_io ? *cap_wins_io * 2 : 4096;
                dup_window *nw = (dup_window *)realloc(*wins_io, ncap * sizeof(dup_window));
                if (!nw)
                    return 0;
                *wins_io = nw;
                *cap_wins_io = ncap;
            }
            (*wins_io)[*n_wins_io].h = h;
            (*wins_io)[*n_wins_io].file_idx = f;
            (*wins_io)[*n_wins_io].start = s;
            (*n_wins_io)++;
        }
    }
    if (*n_wins_io > 0)
        qsort(*wins_io, *n_wins_io, sizeof(dup_window), cmp_window);
    return 1;
}

/* (SPRINT-26) Text-verify a hash-equal window run against its first
 * member (K normalized lines, byte-exact -- never trusted from the
 * hash); fills member_idx with the verified window indices and returns
 * the count. */
static size_t dup_run_verify_seed(const dup_window *wins, size_t wi, size_t run,
                                  const char ***line_texts, size_t K, size_t *member_idx) {
    const dup_window *first = &wins[wi];
    size_t verified = 0;
    for (size_t m = 0; m < run; m++) {
        const dup_window *w = &wins[wi + m];
        const char **ta = line_texts[first->file_idx];
        const char **tb = line_texts[w->file_idx];
        if (!ta || !tb)
            continue;
        int same = 1;
        for (size_t t = 0; t < K; t++) {
            if (strcmp(ta[first->start + t], tb[w->start + t]) != 0) {
                same = 0;
                break;
            }
        }
        if (same)
            member_idx[verified++] = wi + m;
    }
    return verified;
}

/* (SPRINT-26) Lockstep forward extension: the candidate is the next
 * line of the first member; every member must carry the same text at
 * the same offset relative to its own span. */
static void dup_span_extend_forward(const dup_window *wins, const size_t *member_idx,
                                    size_t verified, dup_span *sp, const size_t *line_counts,
                                    const char ***line_texts) {
    for (int go = 1; go;) {
        go = 0;
        const dup_window *w0 = &wins[member_idx[0]];
        if (sp[0].end >= line_counts[w0->file_idx])
            break;
        const char *cand = line_texts[w0->file_idx][sp[0].end];
        int all = 1;
        for (size_t m = 1; m < verified; m++) {
            const dup_window *wm = &wins[member_idx[m]];
            if (sp[m].end >= line_counts[wm->file_idx] ||
                strcmp(cand, line_texts[wm->file_idx][sp[m].end]) != 0) {
                all = 0;
                break;
            }
        }
        if (all) {
            for (size_t m = 0; m < verified; m++)
                sp[m].end++;
            go = 1;
        }
    }
}

/* (SPRINT-26) Lockstep backward extension: the mirror of the forward
 * pass against each member's own span start. (SPRINT-27 W1: the dead
 * line_counts parameter removed -- the backward walk reads no line
 * counts, and the dead parameter broke the -Werror gate.) */
static void dup_span_extend_backward(const dup_window *wins, const size_t *member_idx,
                                     size_t verified, dup_span *sp, const char ***line_texts) {
    for (int go = 1; go;) {
        go = 0;
        const dup_window *w0 = &wins[member_idx[0]];
        if (sp[0].start == 0)
            break;
        const char *cand = line_texts[w0->file_idx][sp[0].start - 1];
        int all = 1;
        for (size_t m = 1; m < verified; m++) {
            const dup_window *wm = &wins[member_idx[m]];
            if (sp[m].start == 0 || strcmp(cand, line_texts[wm->file_idx][sp[m].start - 1]) != 0) {
                all = 0;
                break;
            }
        }
        if (all) {
            for (size_t m = 0; m < verified; m++)
                sp[m].start--;
            go = 1;
        }
    }
}

/* (SPRINT-26) Append the extended span of every verified member to the
 * caller's growable scratch array, keyed by the full-span FNV hash of
 * the member's line hashes. Grows by realloc; never frees. Returns 0
 * on realloc failure. */
static int dup_spans_emit(size_t verified, const dup_span *sp, uint64_t **line_hashes,
                          span_entry **spans_io, size_t *n_spans_io, size_t *cap_spans_io) {
    for (size_t m = 0; m < verified; m++) {
        uint64_t h = 1469598103934665603ULL;
        for (size_t t = sp[m].start; t < sp[m].end; t++) {
            h ^= line_hashes[sp[m].file_idx][t];
            h *= 1099511628211ULL;
        }
        if (*n_spans_io == *cap_spans_io) {
            size_t ncap = *cap_spans_io ? *cap_spans_io * 2 : 256;
            span_entry *ns = (span_entry *)realloc(*spans_io, ncap * sizeof(span_entry));
            if (!ns)
                return 0;
            *spans_io = ns;
            *cap_spans_io = ncap;
        }
        (*spans_io)[*n_spans_io].hash = h;
        (*spans_io)[*n_spans_io].sp = sp[m];
        (*n_spans_io)++;
    }
    return 1;
}

/* (SPRINT-26) Phase-4 run body: verify the seed text, lockstep-extend
 * the span forward and backward, and emit one span entry per verified
 * member. Owns its member_idx/span scratch and frees it before return
 * (exactly as the original inline body did on every path). Returns 0
 * on allocation failure; the caller performs the shared fail teardown. */
/* (SPRINT-27 W6) the duplication index's per-run state, one struct
 * instead of the ten threaded parameters (the OC023 self-scan finding):
 * the window array, the per-file line tables, the block size and the
 * span output being grown. */
typedef struct dup_ctx {
    const dup_window *wins;
    const char ***line_texts;
    uint64_t **line_hashes;
    const size_t *line_counts;
    size_t K;
    span_entry **spans_io;
    size_t *n_spans_io, *cap_spans_io;
} dup_ctx;

static int dup_run_process(dup_ctx *dc, size_t wi, size_t wj) {
    size_t run = wj - wi;
    size_t *member_idx = (size_t *)malloc(run * sizeof(size_t));
    if (!member_idx)
        return 0;
    size_t verified = dup_run_verify_seed(dc->wins, wi, run, dc->line_texts, dc->K, member_idx);
    int ok = 1;
    if (verified >= 2) {
        dup_span *sp = (dup_span *)malloc(verified * sizeof(dup_span));
        if (!sp) {
            free(member_idx);
            return 0;
        }
        for (size_t m = 0; m < verified; m++) {
            const dup_window *w = &dc->wins[member_idx[m]];
            sp[m].file_idx = w->file_idx;
            sp[m].start = w->start;
            sp[m].end = w->start + dc->K;
        }
        dup_span_extend_forward(dc->wins, member_idx, verified, sp, dc->line_counts,
                                dc->line_texts);
        dup_span_extend_backward(dc->wins, member_idx, verified, sp, dc->line_texts);
        ok = dup_spans_emit(verified, sp, dc->line_hashes, dc->spans_io, dc->n_spans_io,
                            dc->cap_spans_io);
        free(sp);
    }
    free(member_idx);
    return ok;
}

/* (SPRINT-26) Phase 4 driver: candidate runs -- walk the sorted windows,
 * cut equal-hash runs, and process each run of >= 2 seeds (verify text,
 * lockstep-extend, emit spans). Returns 0 on allocation failure. */
static int dup_runs_collect(const dup_window *wins, size_t n_wins, const char ***line_texts,
                            uint64_t **line_hashes, const size_t *line_counts, size_t K,
                            span_entry **spans_io, size_t *n_spans_io, size_t *cap_spans_io) {
    size_t wi = 0;
    while (wi < n_wins) {
        size_t wj = wi;
        while (wj < n_wins && wins[wj].h == wins[wi].h)
            wj++;
        dup_ctx dc = {wins, line_texts, line_hashes, line_counts,
                      K,    spans_io,   n_spans_io,  cap_spans_io};
        if (wj - wi >= 2 && !dup_run_process(&dc, wi, wj))
            return 0;
        wi = wj;
    }
    return 1;
}

/* (SPRINT-26) Phase 5a: collapse identical spans -- seeds inside one
 * maximal block converge to the same (file, start, end); keep one per
 * location, compacting in place. Equal-hash runs are adjacent after the
 * sort, and a location's span hash is derived from its own lines, so
 * identical locations are always adjacent here. Returns the new count. */
static size_t dup_spans_dedupe(span_entry *spans, size_t n_spans) {
    size_t u = 0;
    for (size_t t = 0; t < n_spans; t++) {
        if (u > 0 && spans[t].sp.file_idx == spans[u - 1].sp.file_idx &&
            spans[t].sp.start == spans[u - 1].sp.start && spans[t].sp.end == spans[u - 1].sp.end)
            continue;
        spans[u++] = spans[t];
    }
    return u;
}

/* (SPRINT-26) Phase 5: text-verify every member of an equal-(hash,len)
 * span run against the run's first span, compacting survivors to the
 * front of the run; returns the kept count. Never trusted from the
 * hash. */
static size_t dup_run_text_verify(span_entry *spans, size_t s, size_t e, size_t len,
                                  const char ***line_texts) {
    size_t kept = 0;
    const dup_span *ref = &spans[s].sp;
    const char **rt = line_texts[ref->file_idx];
    for (size_t m = s; m < e; m++) {
        const dup_span *cur = &spans[m].sp;
        const char **ct = line_texts[cur->file_idx];
        if (!rt || !ct)
            continue;
        int same = 1;
        for (size_t t = 0; t < len; t++) {
            if (strcmp(rt[ref->start + t], ct[cur->start + t]) != 0) {
                same = 0;
                break;
            }
        }
        if (!same)
            continue;
        spans[s + kept] = spans[m];
        kept++;
    }
    return kept;
}

/* (SPRINT-26) Build a dup group's shared message. Locations are already
 * sorted by (path, start). Buffer sized from the real path lengths so a
 * listed location never truncates; snprintf bounds keep it safe
 * regardless. Returns 0 on arena exhaustion. */
static int dup_group_message_build(oc_arena *a, const oc_dup_index *idx, oc_dup_group *grp,
                                   size_t kept, size_t len) {
    size_t list = kept < 8 ? kept : 8;
    size_t path_budget = 0;
    for (size_t m = 0; m < list; m++) {
        size_t pl = strlen(idx->files[grp->members[m].file_idx].path);
        if (pl > path_budget)
            path_budget = pl;
    }
    size_t cap = 96 + list * (path_budget + 32) + 64;
    char *msgbuf = (char *)oc_arena_alloc(a, cap);
    if (!msgbuf)
        return 0;
    size_t off; /* assigned from the snprintf result before any read */
    int wr = snprintf(msgbuf, cap,
                      "Normalized %zu-line block duplicated at %zu "
                      "location(s): ",
                      len, kept);
    if (wr < 0)
        return 0;
    off = (size_t)wr < cap - 1 ? (size_t)wr : cap - 1;
    for (size_t m = 0; m < list && off < cap - 1; m++) {
        const oc_dup_member *mm = &grp->members[m];
        wr = snprintf(msgbuf + off, cap - off, "%s%s:%zu-%zu", m ? ", " : "",
                      idx->files[mm->file_idx].path, mm->start, mm->end);
        if (wr < 0)
            break;
        if ((size_t)wr >= cap - off) {
            off = cap - 1;
            break;
        }
        off += (size_t)wr;
    }
    if (kept > list && off < cap - 1)
        snprintf(msgbuf + off, cap - off, " (+%zu more)", kept - list);
    grp->message = msgbuf;
    return 1;
}

/* (SPRINT-26) Phase 5 driver: a dup group is a run of >= 2 entries with
 * equal hash AND equal span length AND equal span text (re-verified
 * line by line). Groups are capped at OC008.max_groups; the overflow is
 * counted in meta (groups_truncated), never silently dropped. Returns
 * 0 on arena exhaustion. */
static int dup_groups_build(oc_dup_index *idx, oc_arena *a, span_entry *spans, size_t n_spans,
                            const char ***line_texts, long long max_groups) {
    size_t cap_groups = (size_t)max_groups;
    idx->groups = (oc_dup_group *)oc_arena_alloc(a, cap_groups * sizeof(oc_dup_group));
    if (!idx->groups)
        return 0;
    size_t s = 0;
    while (s < n_spans) {
        size_t e = s;
        size_t len = spans[s].sp.end - spans[s].sp.start;
        while (e < n_spans && spans[e].hash == spans[s].hash &&
               (spans[e].sp.end - spans[e].sp.start) == len)
            e++;
        if (e - s >= 2) {
            size_t kept = dup_run_text_verify(spans, s, e, len, line_texts);
            if (kept >= 2) {
                if (idx->n_groups < cap_groups) {
                    oc_dup_group *grp = &idx->groups[idx->n_groups++];
                    grp->members = (oc_dup_member *)oc_arena_alloc(a, kept * sizeof(oc_dup_member));
                    if (!grp->members)
                        return 0;
                    grp->n_members = kept;
                    grp->span_lines = len;
                    grp->text_hash = spans[s].hash;
                    for (size_t m = 0; m < kept; m++) {
                        grp->members[m].file_idx = spans[s + m].sp.file_idx;
                        grp->members[m].start = spans[s + m].sp.start + 1; /* 1-based */
                        grp->members[m].end = spans[s + m].sp.end;         /* inclusive */
                    }
                    if (!dup_group_message_build(a, idx, grp, kept, len))
                        return 0;
                } else {
                    idx->groups_truncated++;
                }
            }
        }
        s = e;
    }
    return 1;
}

/* (SPRINT-26) Location-order the finalized groups (small count;
 * insertion sort). */
static void dup_groups_order(oc_dup_index *idx) {
    for (size_t i = 1; i < idx->n_groups; i++) {
        oc_dup_group tmp = idx->groups[i];
        size_t j = i;
        while (j > 0 && group_before(idx->files, &idx->groups[j - 1], &tmp)) {
            idx->groups[j] = idx->groups[j - 1];
            j--;
        }
        idx->groups[j] = tmp;
    }
}

/* (SPRINT-26) Release the build-time scratch (shared by the success and
 * fail paths; `line_hashes` is NULL-guarded for the fail path, and the
 * guard is trivially true on the success path). */
static void dup_scratch_free(span_entry *spans, dup_window *wins, uint64_t **line_hashes,
                             const char ***line_texts, size_t *line_counts, size_t n_files) {
    free(spans);
    free(wins);
    if (line_hashes) {
        for (size_t f = 0; f < n_files; f++)
            free(line_hashes[f]);
    }
    free(line_hashes);
    free(line_texts);
    free(line_counts);
}

/* Provisions the per-file line tables (1 first, then re-sized to the
 * collected file count), collects the sorted file set, and normalizes
 * the lines of every file. Frees the provisional tables before the
 * re-allocation. SPRINT-26: extracted verbatim from oc_dup_build's
 * steps 1-2. Returns 1 on success; on failure the caller's single
 * `fail` label still frees whatever tables exist. */
static int dup_files_and_lines(const oc_graph *g, oc_dup_index *idx, oc_arena *a,
                               long long max_file_bytes, size_t *n_files, size_t **line_counts,
                               uint64_t ***line_hashes, const char ****line_texts, oc_status *st) {
    if (!dup_line_tables_alloc(1, line_counts, line_hashes, line_texts))
        return 0;
    /* 1. File set: every file node, sorted by path. */
    if (!dup_files_collect(g, idx, a, n_files))
        return 0;
    free(*line_counts);
    free(*line_hashes);
    free(*line_texts);
    if (!dup_line_tables_alloc(*n_files ? *n_files : 1, line_counts, line_hashes, line_texts))
        return 0;
    /* 2. Normalized lines per file. */
    return dup_lines_per_file(a, idx, *n_files, max_file_bytes, *line_texts, *line_hashes,
                              *line_counts, st);
}

/* Sorts the verified spans, collapses locations converged from several
 * seeds, builds the dup groups, and orders them by location (SPRINT-26:
 * extracted verbatim from oc_dup_build's step 5). The caller keeps span
 * ownership for its single cleanup label. */
static int dup_groups_finalize(oc_dup_index *idx, oc_arena *a, span_entry *spans, size_t *n_spans,
                               const char ***line_texts, long long max_groups) {
    /* identical spans (one location converged from several seeds)
     * collapse in the sort; a dup group is a run of >= 2 entries with
     * equal hash AND equal span length AND equal span text (re-verified
     * line by line -- never trusted from the hash). */
    if (*n_spans > 1)
        qsort(spans, *n_spans, sizeof(span_entry), cmp_span_entry);
    *n_spans = dup_spans_dedupe(spans, *n_spans);
    if (!dup_groups_build(idx, a, spans, *n_spans, line_texts, max_groups))
        return 0;
    /* Location-order the groups (small count; insertion sort). */
    dup_groups_order(idx);
    return 1;
}

/* Builds the duplication index: hashes normalized lines per file, pairs k-line windows across files
 * and folds them into groups under the config budgets; NULL on allocation failure. */
oc_dup_index *oc_dup_build(const oc_graph *g, const oc_config *cfg, oc_arena *a, oc_status *st) {
    long long min_block = 0, max_file_bytes = 0, max_groups = 0;
    dup_config_load(cfg, &min_block, &max_file_bytes, &max_groups);
    const size_t K = (size_t)min_block;

    /* All scratch, declared and initialized once so every failure path
     * can free through one label. */
    size_t *line_counts = NULL;
    uint64_t **line_hashes = NULL;
    const char ***line_texts = NULL;
    dup_window *wins = NULL;
    span_entry *spans = NULL;
    size_t n_wins = 0, cap_wins = 0;
    size_t n_spans = 0, cap_spans = 0;
    size_t n_files = 0;

    oc_dup_index *idx = (oc_dup_index *)oc_arena_alloc(a, sizeof(*idx));
    if (!idx) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory building duplication index");
        return NULL; /* nothing to free yet */
    }
    memset(idx, 0, sizeof(*idx));

    /* 1-2. File set sorted by path, then per-file normalized lines (the
     * line tables are provisioned at 1, sized to the real file count
     * after the collect, and re-provisioned once -- SPRINT-26 helper). */
    if (!dup_files_and_lines(g, idx, a, max_file_bytes, &n_files, &line_counts, &line_hashes,
                             &line_texts, st))
        goto fail;

    /* 3. Seed windows, sorted for run detection. */
    if (!dup_windows_seed(n_files, line_counts, line_hashes, K, &wins, &n_wins, &cap_wins))
        goto fail;

    /* 4. Candidate runs: verify text, lockstep-extend, emit spans. */
    if (!dup_runs_collect(wins, n_wins, line_texts, line_hashes, line_counts, K, &spans, &n_spans,
                          &cap_spans))
        goto fail;

    /* 5. Final grouping: identical spans collapse, groups build and
     * land in location order (SPRINT-26 helper). */
    if (!dup_groups_finalize(idx, a, spans, &n_spans, line_texts, max_groups))
        goto fail;

    dup_scratch_free(spans, wins, line_hashes, line_texts, line_counts, n_files);
    oc_status_clear(st);
    return idx;

fail:
    dup_scratch_free(spans, wins, line_hashes, line_texts, line_counts, n_files);
    if (st->code == OC_OK)
        oc_status_set(st, OC_ERR_ALLOC, "out of memory building duplication index");
    return NULL;
}
