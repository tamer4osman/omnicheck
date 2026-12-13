#include "oc/brain.h"

#include "report_resolve.h"

#include "oc/json.h"
#include "oc/sha256.h"
#include "oc/str.h"
#include "oc/triage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(OC_EMBED_OMNIDECIDE)
#include <omnidecide.h>

/* SPRINT-30 W4 dogfood: the repeated literals this file's gate named. */
static const char *const MSG_BRAIN_PATH_OVERFLOW_OC_BRAIN = "brain file path overflow (OC_BRAIN_FILE too long)";
static const char *const MSG_FAILED_HASH_BRAIN_S = "failed to hash the brain file '%s'";
static const char *const MSG_UNKNOWN_ERROR = "unknown error";
#endif

/*
 * T4 implementation. The kernel calls mirror the documented data model:
 * memory keys are (primitive="rank", OC_TRIAGE_INSTRUCTION, option
 * text); advise() is deterministic; the kernel's save_file() is atomic
 * (writes <path>.tmp, renames -- the H-4 crash-safety discipline).
 * Everything advisory fail-opens with a named reason; everything
 * explicit fails loud.
 */

/* Resolves the brain file path: OC_BRAIN_FILE override or the
 * project-local default. Returns 0 on truncation (caller fails loud). */
static int brain_file_path(char *buf, size_t sz) {
    const char *env = getenv("OC_BRAIN_FILE");
    const char *src = (env && env[0]) ? env : OC_BRAIN_DEFAULT_FILE;
    int n = snprintf(buf, sz, "%s", src);
    if (n < 0 || (size_t)n >= sz)
        return 0;
    return 1;
}

/* Resolves the effective brain store path into `path` (cap bytes): the
 * explicit --brain-file override when non-empty, else the environment /
 * default path (brain_file_path). Shared by every brain subcommand
 * (SPRINT-26 dedup: the preamble was byte-identical at eight call
 * sites). Sets `st` and returns OC_ERR_USAGE on overflow. */
static oc_code brain_resolve_path(char *path, size_t cap, const char *file, oc_status *st) {
    if (file && file[0]) {
        int n = snprintf(path, cap, "%s", file);
        if (n < 0 || (size_t)n >= cap) {
            oc_status_set(st, OC_ERR_USAGE, "specified --brain-file path is too long");
            return OC_ERR_USAGE;
        }
        return OC_OK;
    }
    if (!brain_file_path(path, cap)) {
        oc_status_set(st, OC_ERR_USAGE, MSG_BRAIN_PATH_OVERFLOW_OC_BRAIN);
        return OC_ERR_USAGE;
    }
    return OC_OK;
}

/* Loads the brain store at `path` or fails loud: sets `st` (OC_ERR_PARSE)
 * and returns NULL when the file is corrupt or unreadable. Shared by the
 * brain subcommands (SPRINT-26 dedup: the load-or-fail block was
 * byte-identical at several call sites). */
static odk_brain *brain_load_or_fail(const char *path, oc_status *st) {
    odk_error err;
    memset(&err, 0, sizeof(err));
    odk_brain *brain = odk_brain_load_file(path, &err);
    if (!brain) {
        oc_status_set(st, OC_ERR_PARSE, "brain file '%s' is corrupt or unreadable: %s", path,
                      err.text[0] ? err.text : "kernel load failed");
        return NULL;
    }
    return brain;
}

/* Saves the brain store back to `path`, frees `brain` either way, and
 * fails loud (OC_ERR_IO) when the kernel write fails. Shared by the
 * subcommands that persist after a mutation (SPRINT-26 dedup). */
static oc_code brain_save_or_fail(odk_brain *brain, const char *path, oc_status *st) {
    odk_error err;
    memset(&err, 0, sizeof(err));
    odk_status svr = odk_brain_save_file(brain, path, &err);
    odk_brain_free(brain);
    if (svr != ODK_OK) {
        oc_status_set(st, OC_ERR_IO, "failed to save the brain file '%s': %s", path,
                      err.text[0] ? err.text : "kernel save failed");
        return OC_ERR_IO;
    }
    return OC_OK;
}

/* (SPRINT-26) Emits one assembled brain JSON document: reports the OOM
 * when the assembly failed (ok = 0) or the buffer is empty, writes the
 * bytes, and reports write failures. Destroys the buffer either way.
 * Shared by info/record/advise (the message texts differ per command;
 * `oom_msg` / `io_msg` are literal strings emitted verbatim). */
static oc_code brain_emit_doc(FILE *out, oc_strbuf *b, int ok, const char *oom_msg,
                              const char *io_msg, oc_status *st) {
    if (!ok || b->data == NULL) {
        oc_strbuf_destroy(b);
        oc_status_set(st, OC_ERR_ALLOC, "%s", oom_msg);
        return OC_ERR_ALLOC;
    }
    size_t w = fwrite(b->data, 1, b->len, out);
    int werr = (w != b->len) || ferror(out);
    oc_strbuf_destroy(b);
    if (werr) {
        oc_status_set(st, OC_ERR_IO, "%s", io_msg);
        return OC_ERR_IO;
    }
    return OC_OK;
}

/* (SPRINT-26) Emits the shared result-document prefix
 * {"schema":"omnicheck.brain.<cmd>/v0","file":"<jsonw-escaped path>"
 * used by every explicit brain command. Returns 0 on write failure
 * (`fail_msg` already carries the per-command text). */
static int brain_write_file_field(FILE *out, const char *schema, const char *path,
                                  const char *fail_msg, oc_status *st) {
    fprintf(out, "{\"schema\":\"%s\",\"file\":", schema);
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_jsonw_str(&w, path);
    size_t w1 =
        fwrite(w.buf.data ? w.buf.data : "null", 1, w.buf.data ? strlen(w.buf.data) : 4, out);
    size_t w1_len = w.buf.data ? strlen(w.buf.data) : 4;
    if (w1 != w1_len || ferror(out)) {
        oc_jsonw_destroy(&w);
        oc_status_set(st, OC_ERR_IO, "%s", fail_msg);
        return 0;
    }
    oc_jsonw_destroy(&w);
    return 1;
}

static int file_exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    fclose(f);
    return 1;
}

/* Streaming sha256 of a file (the store provenance in info/entries). */
static int file_sha256(const char *path, char *hex /* 65 bytes */) {
    char *data = NULL;
    size_t len = 0;
    oc_status st;
    oc_status_clear(&st);
    oc_code rc = oc_read_file(path, &data, &len, &st);
    if (rc != OC_OK) {
        free(data);
        return 0;
    }
    oc_sha256_hex((const unsigned char *)data, len, hex);
    free(data);
    return 1;
}

#if !defined(OC_EMBED_OMNIDECIDE)

/* No embedded kernel: the advisory layer fail-opens; the explicit
 * commands fail loud (they cannot do their job without the kernel). */
oc_code oc_brain_adjust_findings(oc_finding_vec *v, oc_brain_outcome *out, oc_status *st) {
    (void)v;
    memset(out, 0, sizeof(*out));
    out->requested = 1;
    out->epoch = -1;
    if (!brain_file_path(out->file, sizeof(out->file))) {
        snprintf(out->reason, sizeof(out->reason),
                 MSG_BRAIN_PATH_OVERFLOW_OC_BRAIN);
        return OC_OK;
    }
    snprintf(out->reason, sizeof(out->reason),
             "brain advisory requires the embedded OmniDecide kernel "
             "(rebuild with -DOC_EMBED_OMNIDECIDE=ON)");
    return OC_OK;
}

#define BRAIN_EXPLICIT_STUB(name)                                                                  \
    oc_code name(const char *file, FILE *out, oc_status *st) {                                     \
        (void)file;                                                                                \
        (void)out;                                                                                 \
        oc_status_set(st, OC_ERR_USAGE,                                                            \
                      "oc brain requires the embedded OmniDecide kernel "                          \
                      "(rebuild with -DOC_EMBED_OMNIDECIDE=ON)");                                  \
        return OC_ERR_USAGE;                                                                       \
    }

BRAIN_EXPLICIT_STUB(oc_brain_cmd_info);
BRAIN_EXPLICIT_STUB(oc_brain_cmd_create);
BRAIN_EXPLICIT_STUB(oc_brain_cmd_entries);
BRAIN_EXPLICIT_STUB(oc_brain_cmd_save);
/* Stub build (no embedded kernel): refuses the record command loud with the rebuild hint. */
oc_code oc_brain_cmd_record(const char *file, const char *report_path, const char *fingerprint,
                            const char *outcome, FILE *out, oc_status *st) {
    (void)file;
    (void)report_path;
    (void)fingerprint;
    (void)outcome;
    (void)out;
    oc_status_set(st, OC_ERR_USAGE,
                  "oc brain requires the embedded OmniDecide kernel "
                  "(rebuild with -DOC_EMBED_OMNIDECIDE=ON)");
    return OC_ERR_USAGE;
}

/* Stub build (no embedded kernel): refuses the advise command loud with the rebuild hint. */
oc_code oc_brain_cmd_advise(const char *file, const char *report_path, FILE *out, oc_status *st) {
    (void)file;
    (void)report_path;
    (void)out;
    oc_status_set(st, OC_ERR_USAGE,
                  "oc brain requires the embedded OmniDecide kernel "
                  "(rebuild with -DOC_EMBED_OMNIDECIDE=ON)");
    return OC_ERR_USAGE;
}

/* Stub build (no embedded kernel): refuses the merge command loud with the rebuild hint. */
oc_code oc_brain_cmd_merge(const char *left, const char *right, const char *out_path, FILE *out,
                           oc_status *st) {
    (void)left;
    (void)right;
    (void)out_path;
    (void)out;
    oc_status_set(st, OC_ERR_USAGE,
                  "oc brain requires the embedded OmniDecide kernel "
                  "(rebuild with -DOC_EMBED_OMNIDECIDE=ON)");
    return OC_ERR_USAGE;
}

/* Stub build: the roadmap consult has no kernel to consult. */
oc_code oc_brain_combined_bonuses(const char *file, const char *const *messages,
                                  const char *const *fps, size_t n, double *combined,
                                  long long *epoch, int *existed, oc_status *st) {
    (void)file;
    (void)messages;
    (void)fps;
    (void)n;
    (void)epoch;
    (void)existed;
    for (size_t i = 0; i < n; i++)
        combined[i] = 0.0;
    (void)st;
    return OC_OK;
}

/* Stub build (no embedded kernel): refuses the discard command loud with the rebuild hint. */
oc_code oc_brain_cmd_discard(const char *file, long index, FILE *out, oc_status *st) {
    (void)file;
    (void)index;
    (void)out;
    oc_status_set(st, OC_ERR_USAGE,
                  "oc brain requires the embedded OmniDecide kernel "
                  "(rebuild with -DOC_EMBED_OMNIDECIDE=ON)");
    return OC_ERR_USAGE;
}

BRAIN_EXPLICIT_STUB(oc_brain_cmd_reset);

#else /* OC_EMBED_OMNIDECIDE */

/* Loads the brain snapshot, or creates an empty brain when the file is
 * absent. NULL on kernel failure (caller fail-opens / fails loud). */
static odk_brain *brain_open(const char *path, int *existed) {
    *existed = file_exists(path) ? 1 : 0;
    if (*existed) {
        odk_error err;
        memset(&err, 0, sizeof(err));
        return odk_brain_load_file(path, &err);
    }
    return odk_brain_create();
}

/* Pulls "epoch" out of the kernel's summary payload (-1 when absent). */
static long long brain_epoch(const odk_brain *brain) {
    char *sum = odk_brain_summary_json(brain);
    if (!sum)
        return -1;
    oc_arena a;
    oc_arena_init(&a);
    oc_status st;
    oc_status_clear(&st);
    oc_json *root = oc_json_parse(&a, sum, strlen(sum), &st);
    long long epoch = -1;
    if (root && root->type == OC_JSON_OBJ) {
        const oc_json *e = oc_json_get(root, "epoch");
        if (e && e->type == OC_JSON_NUM)
            epoch = (long long)e->number;
    }
    oc_arena_destroy(&a);
    free(sum);
    return epoch;
}

/* (SPRINT-26) fail-open skip for the advisory layer: records the named
 * reason verbatim and reports success (the pipeline continues without
 * annotations). */
static oc_code brain_skip(oc_brain_outcome *out, const char *reason) {
    snprintf(out->reason, sizeof(out->reason), "%s", reason);
    return OC_OK;
}

/* (SPRINT-26) counts the rank-only boundary: the advisory annotates
 * triaged findings only. Same filter as brain_collect_triaged. */
static size_t brain_count_triaged(const oc_finding_vec *v) {
    size_t n = 0;
    for (size_t i = 0; i < v->n; i++)
        if (v->items[i].triaged)
            n++;
    return n;
}

/* (SPRINT-26) fills the advise options array with the triaged subset's
 * messages (untriaged entries never receive annotations). */
static void brain_collect_triaged(const oc_finding_vec *v, const char **options) {
    size_t j = 0;
    for (size_t i = 0; i < v->n; i++) {
        if (!v->items[i].triaged)
            continue;
        options[j++] = v->items[i].message;
    }
}

/* (SPRINT-28) fills the fingerprint-grain advise options array (the
 * triaged subset's sibling-identity fingerprints; the same filter as
 * brain_collect_triaged -- untriaged entries never receive annotations). */
static void brain_collect_triaged_fps(const oc_finding_vec *v, const char **fps) {
    size_t j = 0;
    for (size_t i = 0; i < v->n; i++) {
        if (!v->items[i].triaged)
            continue;
        fps[j++] = v->items[i].fingerprint;
    }
}

/* (SPRINT-28) the dual-grain combination: FP_WEIGHT * fingerprint bonus
 * + MSG_WEIGHT * message bonus. The weights sum to 1.0 and each kernel
 * bonus lies in [-1,1], so the blend stays in [-1,1] with no further
 * clamp (see OC_BRAIN_FP_WEIGHT in oc/brain.h). */
static double brain_combine_bonus(double fp_bonus, double msg_bonus) {
    return OC_BRAIN_FP_WEIGHT * fp_bonus + OC_BRAIN_MSG_WEIGHT * msg_bonus;
}

/* (SPRINT-26) the advisory workspace: one allocation set per consult
 * (options = triaged subset, bonuses = kernel answer, idx/adj = the
 * rank/annotate scratch). brain_ws_alloc releases the set on any
 * failure; brain_ws_free frees whatever was allocated (free(NULL) is
 * fine -- the helpers never free caller-owned resources). */
typedef struct brain_advise_ws {
    double *bonuses;    /* message grain, then the combined blend */
    double *fbonuses;   /* fingerprint grain (SPRINT-28) */
    const char **options;
    const char **fps;   /* triaged subset fingerprints (SPRINT-28) */
    size_t *idx;
    double *adj;
} brain_advise_ws;

static void brain_ws_free(brain_advise_ws *ws) {
    free(ws->idx);
    free(ws->adj);
    free(ws->fbonuses);
    free(ws->fps);
    free(ws->bonuses);
    free(ws->options);
}

static int brain_ws_alloc(brain_advise_ws *ws, size_t n) {
    size_t cap = n ? n : 1;
    ws->bonuses = (double *)calloc(cap, sizeof(*ws->bonuses));
    ws->fbonuses = (double *)calloc(cap, sizeof(*ws->fbonuses));
    ws->options = (const char **)calloc(cap, sizeof(*ws->options));
    ws->fps = (const char **)calloc(cap, sizeof(*ws->fps));
    ws->idx = (size_t *)calloc(cap, sizeof(*ws->idx));
    ws->adj = (double *)calloc(cap, sizeof(*ws->adj));
    if (!ws->bonuses || !ws->fbonuses || !ws->options || !ws->fps || !ws->idx || !ws->adj) {
        brain_ws_free(ws);
        return 0;
    }
    return 1;
}

/* (SPRINT-26) one rank-advise call over the triaged options; the kernel
 * error text is not surfaced (the caller fail-opens with a named
 * reason). */
static odk_status brain_advise_kernel(odk_brain *brain, const char *const *options, size_t n,
                                      double *bonuses) {
    odk_error err;
    memset(&err, 0, sizeof(err));
    return odk_brain_advise(brain, "rank", OC_TRIAGE_INSTRUCTION, options, n, bonuses, &err);
}

/* (SPRINT-28) The dual-grain consult: two kernel advises (messages,
 * then fingerprints), blended in place into ws->bonuses with the
 * published weights. Returns 0 on a kernel failure (the caller
 * fail-opens with the named reason). */
static int brain_advise_both_grains(odk_brain *brain, brain_advise_ws *ws, size_t n_triaged) {
    if (brain_advise_kernel(brain, ws->options, n_triaged, ws->bonuses) != ODK_OK)
        return 0;
    if (brain_advise_kernel(brain, ws->fps, n_triaged, ws->fbonuses) != ODK_OK)
        return 0;
    for (size_t t = 0; t < n_triaged; t++)
        ws->bonuses[t] = brain_combine_bonus(ws->fbonuses[t], ws->bonuses[t]);
    return 1;
}

/* (SPRINT-26) adjusted confidence = kernel confidence + weight*bonus,
 * clamped to [0,1]; records the triaged subset indices in idx for the
 * rank pass. Returns the subset size. */
static size_t brain_fill_adjust(const oc_finding_vec *v, const double *bonuses, size_t *idx,
                                double *adj) {
    size_t k = 0;
    for (size_t i = 0; i < v->n; i++) {
        if (!v->items[i].triaged)
            continue;
        idx[k] = i;
        double c = v->items[i].triage_confidence + OC_BRAIN_WEIGHT * bonuses[k];
        if (c < 0.0)
            c = 0.0;
        if (c > 1.0)
            c = 1.0;
        adj[k] = c;
        k++;
    }
    return k;
}

/* (SPRINT-26) brain_rank orders triaged findings by adjusted confidence
 * desc, ties by kernel rank asc. Selection sort over the triaged
 * subset (k is tiny compared to v->n in practice; O(k^2) with
 * k <= findings, and deterministic). */
static void brain_rank_annotate(oc_finding_vec *v, size_t k, const double *adj,
                                const double *bonuses, size_t *idx, oc_brain_outcome *out) {
    for (size_t rank = 0; rank < k; rank++) {
        size_t best = (size_t)-1;
        for (size_t t = 0; t < k; t++) {
            if (idx[t] == (size_t)-1)
                continue;
            if (best == (size_t)-1) {
                best = t;
                continue;
            }
            if (adj[t] > adj[best] || (adj[t] == adj[best] && v->items[idx[t]].triage_rank <
                                                                  v->items[idx[best]].triage_rank))
                best = t;
        }
        oc_finding *f = &v->items[idx[best]];
        f->brain_annotated = 1;
        f->brain_rank = (int)rank;
        f->brain_bonus = bonuses[best];
        idx[best] = (size_t)-1;
        out->adjusted++;
    }
}

/* Applies the brain's stored annotations to the scan's findings (rank-only, triaged entries); skips
 * with the reason when nothing is triaged. */
oc_code oc_brain_adjust_findings(oc_finding_vec *v, oc_brain_outcome *out, oc_status *st) {
    (void)v;
    (void)st;
    memset(out, 0, sizeof(*out));
    out->requested = 1;
    out->epoch = -1;
    if (!brain_file_path(out->file, sizeof(out->file)))
        return brain_skip(out, MSG_BRAIN_PATH_OVERFLOW_OC_BRAIN);

    /* Rank-only boundary: only triaged findings can be annotated. */
    size_t n_triaged = brain_count_triaged(v);
    if (n_triaged == 0)
        return brain_skip(out, "no triaged findings to adjust (advisory no-op)");

    int existed = 0;
    odk_brain *brain = brain_open(out->file, &existed);
    if (!existed) {
        if (brain)
            odk_brain_free(brain);
        return brain_skip(out, "no brain file yet; advisory skipped (record outcomes with "
                               "'oc brain record')");
    }
    if (!brain)
        return brain_skip(out, "brain file unreadable or corrupt; advisory skipped "
                               "(fail-open)");
    out->epoch = brain_epoch(brain);

    /* One advise() over triaged findings only (options array = triaged
     * subset; untriaged entries never receive annotations). */
    brain_advise_ws ws;
    memset(&ws, 0, sizeof(ws));
    if (!brain_ws_alloc(&ws, n_triaged)) {
        odk_brain_free(brain);
        return brain_skip(out, "out of memory consulting the brain (fail-open)");
    }
    brain_collect_triaged(v, ws.options);
    brain_collect_triaged_fps(v, ws.fps);

    if (!brain_advise_both_grains(brain, &ws, n_triaged)) {
        brain_ws_free(&ws);
        odk_brain_free(brain);
        return brain_skip(out, "brain advise failed; advisory skipped (fail-open)");
    }

    /* Annotate: adjusted confidence = kernel confidence + weight*bonus,
     * clamped to [0,1]. brain_rank orders triaged findings by adjusted
     * confidence desc, ties by kernel rank asc. */
    size_t k = brain_fill_adjust(v, ws.bonuses, ws.idx, ws.adj);
    brain_rank_annotate(v, k, ws.adj, ws.bonuses, ws.idx, out);

    brain_ws_free(&ws);
    odk_brain_free(brain);
    out->applied = 1;
    return brain_skip(out, "ok");
}

/* (SPRINT-26) Probes an existing brain store for the info document:
 * epoch, kernel summary JSON and sha256. `existed` gates the work --
 * the caller-initialized epoch/summary/sha values stand when the store
 * is absent. Shared by oc_brain_cmd_info (the load uses the shared
 * brain_load_or_fail). */
static oc_code brain_info_probe(const char *path, int existed, long long *epoch, char **summary,
                                char *sha, oc_status *st) {
    if (!existed)
        return OC_OK;
    odk_brain *brain = brain_load_or_fail(path, st);
    if (!brain)
        return OC_ERR_PARSE;
    *epoch = brain_epoch(brain);
    *summary = odk_brain_summary_json(brain);
    odk_brain_free(brain);
    if (!*summary) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory building the summary");
        return OC_ERR_ALLOC;
    }
    if (!file_sha256(path, sha)) {
        free(*summary);
        *summary = NULL;
        oc_status_set(st, OC_ERR_IO, MSG_FAILED_HASH_BRAIN_S, path);
        return OC_ERR_IO;
    }
    return OC_OK;
}

/* (SPRINT-26) Info document head: schema, file, exists flag, kernel
 * version and epoch. Returns the ok-chain flag (0 = assembly failed;
 * brain_emit_doc reports the OOM). */
static int brain_info_json_head(oc_strbuf *b, const char *path, int existed, long long epoch) {
    int ok = 1;
    if (oc_strbuf_appends(b, "{\"schema\":\"omnicheck.brain.info/v0\","
                             "\"file\":") == 0)
        ok = 0;
    if (ok) {
        oc_strbuf_append_json_string(b, path);
        if (oc_strbuf_appendf(b, ",\"exists\":%s,\"kernel\":\"omnidecide-%d.%d.%d\"",
                              existed ? "true" : "false", ODK_VERSION_MAJOR, ODK_VERSION_MINOR,
                              ODK_VERSION_PATCH) == 0)
            ok = 0;
    }
    if (ok && oc_strbuf_appendf(b, ",\"epoch\":%lld", epoch) == 0)
        ok = 0;
    return ok;
}

/* (SPRINT-26) Info document summary field: the kernel summary JSON when
 * present, the literal null otherwise. */
static int brain_info_json_summary(oc_strbuf *b, const char *summary) {
    int ok = 1;
    if (summary && oc_strbuf_appends(b, summary) == 0)
        ok = 0;
    if (!summary && oc_strbuf_appends(b, "null") == 0)
        ok = 0;
    return ok;
}

/* (SPRINT-26) Info document tail: sha256 ("" when the store is absent),
 * the summary field and the close. Returns the ok-chain flag. */
static int brain_info_json_tail(oc_strbuf *b, int existed, const char *sha, const char *summary) {
    int ok = 1;
    if (ok) {
        if (oc_strbuf_appends(b, ",\"sha256\":") == 0)
            ok = 0;
        if (ok) {
            oc_strbuf_append_json_string(b, existed ? sha : "");
            if (oc_strbuf_appends(b, ",\"summary\":") == 0)
                ok = 0;
        }
    }
    if (ok)
        ok = brain_info_json_summary(b, summary);
    if (ok && oc_strbuf_appends(b, "}\n") == 0)
        ok = 0;
    return ok;
}

/* Writes the brain info object: path, existence, epoch, summary and content hash. */
oc_code oc_brain_cmd_info(const char *file, FILE *out, oc_status *st) {
    char path[512];
    /* Prefer explicit file over environment/default; validate selected path. */
    if (brain_resolve_path(path, sizeof(path), file, st) != OC_OK)
        return OC_ERR_USAGE;
    int existed = file_exists(path) ? 1 : 0;

    long long epoch = -1;
    char *summary = NULL;
    char sha[65] = "";
    oc_code rc = brain_info_probe(path, existed, &epoch, &summary, sha, st);
    if (rc != OC_OK)
        return rc;

    oc_strbuf b;
    oc_strbuf_init(&b);
    int ok = brain_info_json_head(&b, path, existed, epoch);
    if (ok)
        ok = brain_info_json_tail(&b, existed, sha, summary);
    free(summary);
    return brain_emit_doc(out, &b, ok, "out of memory writing the info document",
                          "failed to write the brain info", st);
}

/* Creates an empty brain store at the resolved path; refuses to overwrite an existing store. */
oc_code oc_brain_cmd_create(const char *file, FILE *out, oc_status *st) {
    char path[512];
    /* Prefer explicit file over environment/default; validate selected path. */
    if (brain_resolve_path(path, sizeof(path), file, st) != OC_OK)
        return OC_ERR_USAGE;
    if (file_exists(path)) {
        oc_status_set(st, OC_ERR_USAGE,
                      "brain store '%s' already exists; refusing to overwrite "
                      "(use 'oc brain reset' to start over)",
                      path);
        return OC_ERR_USAGE;
    }
    odk_brain *brain = odk_brain_create();
    if (!brain) {
        oc_status_set(st, OC_ERR_INTERNAL, "kernel failed to start");
        return OC_ERR_INTERNAL;
    }
    odk_error err;
    memset(&err, 0, sizeof(err));
    long long epoch = brain_epoch(brain);
    odk_status svr = odk_brain_save_file(brain, path, &err);
    odk_brain_free(brain);
    if (svr != ODK_OK) {
        oc_status_set(st, OC_ERR_IO, "failed to create the brain store '%s': %s", path,
                      err.text[0] ? err.text : "kernel save failed");
        return OC_ERR_IO;
    }
    char sha[65] = "";
    if (!file_sha256(path, sha)) {
        oc_status_set(st, OC_ERR_IO, MSG_FAILED_HASH_BRAIN_S, path);
        return OC_ERR_IO;
    }
    if (!brain_write_file_field(out, "omnicheck.brain.create/v0", path,
                                "failed to write the create result", st))
        return OC_ERR_IO;
    int w2 = fprintf(out, ",\"created\":true,\"epoch\":%lld,\"sha256\":\"%s\"}\n", epoch, sha);
    if (w2 < 0 || ferror(out)) {
        oc_status_set(st, OC_ERR_IO, "failed to write the create result");
        return OC_ERR_IO;
    }
    return OC_OK;
}

static int reward_for_outcome(const char *outcome, double *reward) {
    if (strcmp(outcome, "accepted") == 0) {
        *reward = OC_BRAIN_REWARD_ACCEPTED;
        return 1;
    }
    if (strcmp(outcome, "fixed") == 0) {
        *reward = OC_BRAIN_REWARD_FIXED;
        return 1;
    }
    if (strcmp(outcome, "dismissed") == 0) {
        *reward = OC_BRAIN_REWARD_DISMISSED;
        return 1;
    }
    return 0;
}

/* (SPRINT-26) Loads and validates an omnicheck.report/v0 document into
 * the arena: read, parse, schema gate, findings-array gate. Shared by
 * brain_resolve_finding and oc_brain_cmd_advise (SPRINT-26 dedup: the
 * preamble was byte-identical). The root is arena-owned; the helper
 * never frees caller-owned resources. */
static oc_code brain_report_root(oc_arena *a, const char *report_path, oc_json **root,
                                 oc_status *st) {
    char *data = NULL;
    size_t len = 0;
    oc_code rc = oc_read_file(report_path, &data, &len, st);
    if (rc != OC_OK)
        return rc;
    oc_status pst;
    oc_status_clear(&pst);
    oc_json *r = oc_json_parse(a, data, len, &pst);
    free(data);
    if (!r || r->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_PARSE, "'%s' is not valid JSON", report_path);
        return OC_ERR_PARSE;
    }
    const oc_json *meta = oc_json_get(r, "meta");
    const char *schema = oc_json_as_str(oc_json_get(meta, "schema"), NULL);
    if (!schema || strcmp(schema, "omnicheck.report/v0") != 0) {
        oc_status_set(st, OC_ERR_PARSE, "'%s' is not an omnicheck.report/v0 document", report_path);
        return OC_ERR_PARSE;
    }
    const oc_json *findings = oc_json_get(r, "findings");
    if (!findings || findings->type != OC_JSON_ARR) {
        oc_status_set(st, OC_ERR_PARSE, "'%s' has no findings array", report_path);
        return OC_ERR_PARSE;
    }
    *root = r;
    return OC_OK;
}

/* Loads the report, gates the schema, resolves the finding message for
 * fingerprint (first match). Returns OC_OK with *message set (arena-
 * owned) or a fail-loud code. Shared with the spine suppress receipt
 * (SPRINT-28 dedup); `missing_reason` is the caller's fail-loud text. */
oc_code oc_report_resolve_finding(oc_arena *a, const char *report_path, const char *fingerprint,
                                  const char **message, const char *missing_reason,
                                  oc_status *st) {
    oc_json *root = NULL;
    oc_code rc = brain_report_root(a, report_path, &root, st);
    if (rc != OC_OK)
        return rc;
    const oc_json *findings = oc_json_get(root, "findings");
    for (size_t i = 0; i < findings->n_items; i++) {
        const oc_json *f = findings->items[i];
        if (!f || f->type != OC_JSON_OBJ)
            continue;
        const char *fp = oc_json_as_str(oc_json_get(f, "fingerprint"), NULL);
        if (fp && strcmp(fp, fingerprint) == 0) {
            *message = oc_json_as_str(oc_json_get(f, "message"), NULL);
            if (*message)
                return OC_OK;
        }
    }
    oc_status_set(st, OC_ERR_USAGE, "fingerprint '%s' not found in '%s' %s", fingerprint,
                  report_path, missing_reason);
    return OC_ERR_USAGE;
}

/* (SPRINT-26) The record argument gate: the outcome maps to a kernel
 * reward, the fingerprint and report are required. Fail loud on any
 * miss (an explicit command cannot do its job silently). */
static oc_code brain_record_validate(const char *outcome, const char *fingerprint,
                                     const char *report_path, double *reward, oc_status *st) {
    if (!outcome || !reward_for_outcome(outcome, reward)) {
        oc_status_set(st, OC_ERR_USAGE, "--outcome must be accepted|fixed|dismissed");
        return OC_ERR_USAGE;
    }
    if (!fingerprint || !fingerprint[0]) {
        oc_status_set(st, OC_ERR_USAGE, "--fingerprint is required");
        return OC_ERR_USAGE;
    }
    if (!report_path || !report_path[0]) {
        oc_status_set(st, OC_ERR_USAGE, "--report is required");
        return OC_ERR_USAGE;
    }
    return OC_OK;
}

/* (SPRINT-26) Opens the record target store; an unloadable existing
 * file is a loud parse error (record refuses to poison the memory
 * silently). */
static odk_brain *brain_open_or_corrupt(const char *path, oc_status *st) {
    int existed = 0;
    odk_brain *brain = brain_open(path, &existed);
    if (!brain)
        oc_status_set(st, OC_ERR_PARSE,
                      "brain file '%s' is corrupt; record refused (fail loud "
                      "-- use 'oc brain reset' to start over)",
                      path);
    return brain;
}

/* (SPRINT-26) Assembles the record result document (schema, file,
 * sha256, fingerprint, outcome/reward, the SPRINT-28 grains count,
 * epoch, saved flag). Returns the ok-chain flag; brain_emit_doc reports
 * the OOM. */
static int brain_record_json(oc_strbuf *b, const char *path, const char *sha,
                             const char *fingerprint, const char *outcome, double reward,
                             long long epoch) {
    int ok = 1;
    if (oc_strbuf_appends(b, "{\"schema\":\"omnicheck.brain.record/v0\","
                             "\"file\":") == 0)
        ok = 0;
    if (ok) {
        oc_strbuf_append_json_string(b, path);
        if (oc_strbuf_appends(b, ",\"sha256\":") == 0)
            ok = 0;
    }
    if (ok) {
        oc_strbuf_append_json_string(b, sha);
        if (oc_strbuf_appends(b, ",\"fingerprint\":") == 0)
            ok = 0;
    }
    if (ok) {
        oc_strbuf_append_json_string(b, fingerprint);
        if (oc_strbuf_appendf(b,
                              ",\"outcome\":\"%s\",\"reward\":%.1f,"
                              "\"grains\":2,\"epoch\":%lld,\"saved\":true}\n",
                              outcome, reward, epoch) == 0)
            ok = 0;
    }
    return ok;
}

/* (SPRINT-28) Applies an outcome to the kernel store: TWO record_outcome
 * calls (the message grain, then the fingerprint grain -- one human
 * verdict, two kernel entries; fail loud on any kernel refusal), then
 * the persist. Takes the store like brain_save_or_fail does -- it is
 * freed on every return path. *epoch is set from the post-record
 * summary. */
static oc_code brain_record_apply(odk_brain *brain, const char *path, const char *message,
                                  const char *fingerprint, double reward, long long *epoch,
                                  oc_status *st) {
    odk_error err;
    memset(&err, 0, sizeof(err));
    odk_status src =
        odk_brain_record_outcome(brain, "rank", OC_TRIAGE_INSTRUCTION, message, reward, &err);
    if (src == ODK_OK) {
        memset(&err, 0, sizeof(err));
        src = odk_brain_record_outcome(brain, "rank", OC_TRIAGE_INSTRUCTION, fingerprint, reward,
                                       &err);
    }
    if (src != ODK_OK) {
        odk_brain_free(brain);
        oc_status_set(st, OC_ERR_INTERNAL, "kernel refused the outcome: %s",
                      err.text[0] ? err.text : MSG_UNKNOWN_ERROR);
        return OC_ERR_INTERNAL;
    }
    *epoch = brain_epoch(brain);
    return brain_save_or_fail(brain, path, st);
}

/* Records one outcome: validates the fingerprint/outcome/report triple, resolves the finding text
 * and stores the memory entry with its reward. */
oc_code oc_brain_cmd_record(const char *file, const char *report_path, const char *fingerprint,
                            const char *outcome, FILE *out, oc_status *st) {
    double reward = 0.0;
    oc_code rc = brain_record_validate(outcome, fingerprint, report_path, &reward, st);
    if (rc != OC_OK)
        return rc;

    /* Resolve the finding text from the report (memory keys are finding
     * texts under the one fixed instruction). */
    oc_arena a;
    oc_arena_init(&a);
    const char *message = NULL;
    rc = oc_report_resolve_finding(&a, report_path, fingerprint, &message,
                                   "(fail loud: recording an outcome for an unknown finding "
                                   "would poison the memory silently)",
                                   st);
    if (rc != OC_OK) {
        oc_arena_destroy(&a);
        return rc;
    }

    /* Prefer explicit file over environment/default; validate selected path. */
    char path[512];
    if (brain_resolve_path(path, sizeof(path), file, st) != OC_OK) {
        oc_arena_destroy(&a);
        return OC_ERR_USAGE;
    }
    odk_brain *brain = brain_open_or_corrupt(path, st);
    if (!brain) {
        oc_arena_destroy(&a);
        return OC_ERR_PARSE;
    }
    long long epoch = -1;
    rc = brain_record_apply(brain, path, message, fingerprint, reward, &epoch, st);
    if (rc != OC_OK) {
        oc_arena_destroy(&a);
        return rc;
    }

    char sha[65] = "";
    if (!file_sha256(path, sha)) {
        oc_arena_destroy(&a);
        oc_status_set(st, OC_ERR_IO, MSG_FAILED_HASH_BRAIN_S, path);
        return OC_ERR_IO;
    }
    oc_strbuf b;
    oc_strbuf_init(&b);
    int ok = brain_record_json(&b, path, sha, fingerprint, outcome, reward, epoch);
    oc_arena_destroy(&a);
    return brain_emit_doc(out, &b, ok, "out of memory writing the record",
                          "failed to write the record", st);
}

/* Saves the loaded brain (the explicit epoch commit); requires an existing store. */
oc_code oc_brain_cmd_save(const char *file, FILE *out, oc_status *st) {
    char path[512];
    /* Prefer explicit file over environment/default; validate selected path. */
    if (brain_resolve_path(path, sizeof(path), file, st) != OC_OK)
        return OC_ERR_USAGE;
    /* Save requires an existing brain; distinguish absent from corrupt. */
    if (!file_exists(path)) {
        oc_status_set(st, OC_ERR_USAGE,
                      "no brain store at '%s' (create one with 'oc brain create' "
                      "or record an outcome)",
                      path);
        return OC_ERR_USAGE;
    }
    odk_brain *brain = brain_load_or_fail(path, st);
    if (!brain)
        return OC_ERR_PARSE;
    long long epoch = brain_epoch(brain);
    oc_code save_rc = brain_save_or_fail(brain, path, st);
    if (save_rc != OC_OK)
        return save_rc;
    char sha[65] = "";
    if (!file_sha256(path, sha)) {
        oc_status_set(st, OC_ERR_IO, MSG_FAILED_HASH_BRAIN_S, path);
        return OC_ERR_IO;
    }
    if (!brain_write_file_field(out, "omnicheck.brain.save/v0", path,
                                "failed to write the save result (brain store was saved to '%s')",
                                st))
        return OC_ERR_IO;
    int w2 = fprintf(out,
                     ",\"saved\":true,\"existed\":true,\"epoch\":%lld,"
                     "\"sha256\":\"%s\"}\n",
                     epoch, sha);
    if (w2 < 0 || ferror(out)) {
        oc_status_set(st, OC_ERR_IO,
                      "failed to write the save result (brain store was saved to '%s')", path);
        return OC_ERR_IO;
    }
    return OC_OK;
}

/* (SPRINT-28) Allocates the five advise columns (fingerprints, texts,
 * confidences, kernel message bonuses, kernel fingerprint bonuses), one
 * row per report finding; frees the whole set on any failure and
 * returns 0. */
static int brain_advise_arrays_alloc(size_t n, const char ***fps, const char ***texts,
                                     double **confs, double **bonuses, double **fbonuses) {
    size_t cap = n ? n : 1;
    *fps = (const char **)calloc(cap, sizeof(**fps));
    *texts = (const char **)calloc(cap, sizeof(**texts));
    *confs = (double *)calloc(cap, sizeof(**confs));
    *bonuses = (double *)calloc(cap, sizeof(**bonuses));
    *fbonuses = (double *)calloc(cap, sizeof(**fbonuses));
    if (!*fps || !*texts || !*confs || !*bonuses || !*fbonuses) {
        free(*fps);
        free(*texts);
        free(*confs);
        free(*bonuses);
        free(*fbonuses);
        *fps = NULL;
        *texts = NULL;
        *confs = NULL;
        *bonuses = NULL;
        *fbonuses = NULL;
        return 0;
    }
    return 1;
}

/* (SPRINT-26) Copies the advise columns out of the report findings:
 * fingerprint + message + triage_confidence rows. Confidences outside
 * [0,1] fail loud (a corrupt confidence would silently skew the
 * advisory). Returns the row count via *m_out. */
static oc_code brain_advise_collect(const oc_json *findings, size_t n, const char **fps,
                                    const char **texts, double *confs, size_t *m_out,
                                    oc_status *st) {
    size_t m = 0;
    for (size_t i = 0; i < n; i++) {
        const oc_json *f = findings->items[i];
        if (!f || f->type != OC_JSON_OBJ)
            continue;
        const char *fp = oc_json_as_str(oc_json_get(f, "fingerprint"), NULL);
        const char *msg = oc_json_as_str(oc_json_get(f, "message"), NULL);
        if (!fp || !msg)
            continue;
        double conf = oc_json_as_num(oc_json_get(f, "triage_confidence"), 0.0);
        if (conf < 0.0 || conf > 1.0) {
            oc_status_set(st, OC_ERR_PARSE, "finding '%s' has triage_confidence outside [0,1]", fp);
            return OC_ERR_PARSE;
        }
        fps[m] = fp;
        texts[m] = msg;
        confs[m] = conf;
        m++;
    }
    *m_out = m;
    return OC_OK;
}

/* (SPRINT-28) Runs the kernel advise over the collected texts AND
 * fingerprints when a store exists (one load, two grain consults);
 * *existed / *epoch report the store state (absent stores advise with
 * zero bonuses and epoch -1). */
static oc_code brain_advise_run(const char *path, const char *const *texts, const char *const *fps,
                                size_t m, double *bonuses, double *fbonuses, long long *epoch,
                                int *existed, oc_status *st) {
    *existed = file_exists(path) ? 1 : 0;
    *epoch = -1;
    if (!*existed)
        return OC_OK;
    odk_error err;
    memset(&err, 0, sizeof(err));
    odk_brain *brain = odk_brain_load_file(path, &err);
    if (!brain) {
        oc_status_set(st, OC_ERR_PARSE, "brain file '%s' is corrupt or unreadable: %s", path,
                      err.text[0] ? err.text : "kernel load failed");
        return OC_ERR_PARSE;
    }
    *epoch = brain_epoch(brain);
    memset(&err, 0, sizeof(err));
    odk_status rc2 =
        odk_brain_advise(brain, "rank", OC_TRIAGE_INSTRUCTION, texts, m, bonuses, &err);
    if (rc2 == ODK_OK) {
        memset(&err, 0, sizeof(err));
        rc2 = odk_brain_advise(brain, "rank", OC_TRIAGE_INSTRUCTION, fps, m, fbonuses, &err);
    }
    odk_brain_free(brain);
    if (rc2 != ODK_OK) {
        oc_status_set(st, OC_ERR_INTERNAL, "brain advise failed: %s",
                      err.text[0] ? err.text : MSG_UNKNOWN_ERROR);
        return OC_ERR_INTERNAL;
    }
    return OC_OK;
}

/* SPRINT-28: the roadmap consult -- one load, both grains, the blend
 * written into *combined (the brain_advise_run shape, minus the
 * document). */
oc_code oc_brain_combined_bonuses(const char *file, const char *const *messages,
                                  const char *const *fps, size_t n, double *combined,
                                  long long *epoch, int *existed, oc_status *st) {
    double *msg = (double *)calloc(n ? n : 1, sizeof(*msg));
    double *fpb = (double *)calloc(n ? n : 1, sizeof(*fpb));
    if (!msg || !fpb) {
        free(msg);
        free(fpb);
        oc_status_set(st, OC_ERR_ALLOC, "out of memory preparing the roadmap consult");
        return OC_ERR_ALLOC;
    }
    oc_code rc = brain_advise_run(file, messages, fps, n, msg, fpb, epoch, existed, st);
    if (rc == OC_OK)
        for (size_t i = 0; i < n; i++)
            combined[i] = brain_combine_bonus(fpb[i], msg[i]);
    free(msg);
    free(fpb);
    return rc;
}

/* (SPRINT-26) The advise document head: schema, file, exists flag,
 * epoch, weight and the items-array opener. Returns the ok-chain flag;
 * brain_emit_doc reports the OOM. */
static int brain_advise_json_head(oc_strbuf *b, const char *path, int existed, long long epoch) {
    int ok = 1;
    if (oc_strbuf_appends(b, "{\"schema\":\"omnicheck.brain.advise/v0\","
                             "\"file\":") == 0)
        ok = 0;
    if (ok) {
        oc_strbuf_append_json_string(b, path);
        if (oc_strbuf_appendf(b,
                              ",\"exists\":%s,\"epoch\":%lld,"
                              "\"weight\":%.1f,\"items\":[",
                              existed ? "true" : "false", epoch, OC_BRAIN_WEIGHT) == 0)
            ok = 0;
    }
    return ok;
}

/* (SPRINT-28) The advise items array: per finding the fingerprint, both
 * grain bonuses, the combined blend (mirrored in "bonus" for the v0
 * consumers), triage confidence and the weight-adjusted confidence
 * clamped to [0,1]. Returns the ok-chain flag. */
static int brain_advise_items(oc_strbuf *b, size_t m, const char *const *fps, const double *confs,
                              const double *bonuses, const double *fbonuses) {
    int ok = 1;
    for (size_t i = 0; ok && i < m; i++) {
        double combined = brain_combine_bonus(fbonuses[i], bonuses[i]);
        double c = confs[i] + OC_BRAIN_WEIGHT * combined;
        if (c < 0.0)
            c = 0.0;
        if (c > 1.0)
            c = 1.0;
        if (i > 0 && oc_strbuf_appendc(b, ',') == 0)
            ok = 0;
        if (ok) {
            oc_strbuf_appends(b, "{\"fingerprint\":");
            oc_strbuf_append_json_string(b, fps[i]);
            if (oc_strbuf_appendf(b,
                                  ",\"message_bonus\":%.17g,"
                                  "\"fingerprint_bonus\":%.17g,"
                                  "\"combined_bonus\":%.17g,"
                                  "\"bonus\":%.17g,"
                                  "\"confidence\":%.4f,"
                                  "\"adjusted\":%.17g}",
                                  bonuses[i], fbonuses[i], combined, combined, confs[i], c) == 0)
                ok = 0;
        }
    }
    return ok;
}

/* (SPRINT-26) Releases the advise column set (the
 * brain_advise_arrays_alloc shape) and the report arena -- the shared
 * advise error-path cleanup. */
static void brain_advise_cleanup(const char **fps, const char **texts, double *confs,
                                 double *bonuses, double *fbonuses, oc_arena *a) {
    free(fps);
    free(texts);
    free(confs);
    free(bonuses);
    free(fbonuses);
    oc_arena_destroy(a);
}

/* Advises on the report's findings against the brain's memories; requires --report. */
oc_code oc_brain_cmd_advise(const char *file, const char *report_path, FILE *out, oc_status *st) {
    if (!report_path || !report_path[0]) {
        oc_status_set(st, OC_ERR_USAGE, "advise requires --report REPORT.json");
        return OC_ERR_USAGE;
    }
    char path[512];
    /* Prefer explicit file over environment/default; validate selected path. */
    if (brain_resolve_path(path, sizeof(path), file, st) != OC_OK)
        return OC_ERR_USAGE;

    oc_arena a;
    oc_arena_init(&a);
    oc_json *root = NULL;
    oc_code rc = brain_report_root(&a, report_path, &root, st);
    if (rc != OC_OK) {
        oc_arena_destroy(&a);
        return rc;
    }
    const oc_json *findings = oc_json_get(root, "findings");
    size_t n = findings->n_items;
    const char **fps = NULL, **texts = NULL;
    double *confs = NULL, *bonuses = NULL, *fbonuses = NULL;
    if (!brain_advise_arrays_alloc(n, &fps, &texts, &confs, &bonuses, &fbonuses)) {
        oc_arena_destroy(&a);
        oc_status_set(st, OC_ERR_ALLOC, "out of memory preparing the advise");
        return OC_ERR_ALLOC;
    }
    size_t m = 0;
    rc = brain_advise_collect(findings, n, fps, texts, confs, &m, st);
    if (rc != OC_OK) {
        brain_advise_cleanup(fps, texts, confs, bonuses, fbonuses, &a);
        return rc;
    }
    int existed = 0;
    long long epoch = -1;
    rc = brain_advise_run(path, texts, fps, m, bonuses, fbonuses, &epoch, &existed, st);
    if (rc != OC_OK) {
        brain_advise_cleanup(fps, texts, confs, bonuses, fbonuses, &a);
        return rc;
    }

    oc_strbuf b;
    oc_strbuf_init(&b);
    int ok = brain_advise_json_head(&b, path, existed, epoch);
    if (ok)
        ok = brain_advise_items(&b, m, fps, confs, bonuses, fbonuses);
    if (ok && oc_strbuf_appends(&b, "]}\n") == 0)
        ok = 0;
    brain_advise_cleanup(fps, texts, confs, bonuses, fbonuses, &a);
    return brain_emit_doc(out, &b, ok, "out of memory writing the advise",
                          "failed to write the advise document", st);
}

/* (SPRINT-26) Counts the store's memory entries by parsing the kernel
 * entries report (the count gates the --index range check). 0 when the
 * report is unavailable -- the kernel still validates the index. */
static size_t brain_entry_count(odk_brain *brain) {
    char *entries_json = odk_brain_entries_report_alloc(brain);
    size_t n_entries = 0;
    if (entries_json) {
        oc_arena a;
        oc_arena_init(&a);
        oc_status parse_st;
        oc_status_clear(&parse_st);
        oc_json *root = oc_json_parse(&a, entries_json, strlen(entries_json), &parse_st);
        if (root && root->type == OC_JSON_OBJ) {
            const oc_json *me = oc_json_get(root, "memory_entries");
            if (me && me->type == OC_JSON_NUM)
                n_entries = (size_t)me->number;
        }
        oc_arena_destroy(&a);
        free(entries_json);
    }
    return n_entries;
}

/* Lists the brain's stored entries (index, finding, reward, epoch). */
oc_code oc_brain_cmd_entries(const char *file, FILE *out, oc_status *st) {
    char path[512];
    /* Prefer explicit file over environment/default; validate selected path. */
    if (brain_resolve_path(path, sizeof(path), file, st) != OC_OK)
        return OC_ERR_USAGE;
    if (!file_exists(path)) {
        oc_status_set(st, OC_ERR_USAGE,
                      "no brain store at '%s' (create one with 'oc brain "
                      "create' or record an outcome)",
                      path);
        return OC_ERR_USAGE;
    }
    odk_brain *brain = brain_load_or_fail(path, st);
    if (!brain)
        return OC_ERR_PARSE;
    long long epoch = brain_epoch(brain);
    char *entries = odk_brain_entries_report_alloc(brain);
    odk_brain_free(brain);
    if (!entries) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory listing the entries");
        return OC_ERR_ALLOC;
    }
    char sha[65] = "";
    if (!file_sha256(path, sha)) {
        free(entries);
        oc_status_set(st, OC_ERR_IO, MSG_FAILED_HASH_BRAIN_S, path);
        return OC_ERR_IO;
    }
    if (!brain_write_file_field(out, "omnicheck.brain.entries/v0", path,
                                "failed to write the entries document", st))
        return OC_ERR_IO;
    int w2 = fprintf(out, ",\"sha256\":\"%s\",\"epoch\":%lld,\"entries_report\":", sha, epoch);
    if (w2 < 0 || ferror(out)) {
        oc_status_set(st, OC_ERR_IO, "failed to write the entries document");
        return OC_ERR_IO;
    }
    size_t w3 = fwrite(entries, 1, strlen(entries), out);
    int w4 = fprintf(out, "}\n");
    if (w3 != strlen(entries) || w4 < 0 || ferror(out)) {
        oc_status_set(st, OC_ERR_IO, "failed to write the entries document");
        return OC_ERR_IO;
    }
    free(entries);
    return OC_OK;
}

/* Discards one brain entry by non-negative index. */
oc_code oc_brain_cmd_discard(const char *file, long index, FILE *out, oc_status *st) {
    char path[512];
    /* Prefer explicit file over environment/default; validate selected path. */
    if (brain_resolve_path(path, sizeof(path), file, st) != OC_OK)
        return OC_ERR_USAGE;
    if (!file_exists(path)) {
        oc_status_set(st, OC_ERR_USAGE, "no brain store at '%s'", path);
        return OC_ERR_USAGE;
    }
    if (index < 0) {
        oc_status_set(st, OC_ERR_USAGE,
                      "--index requires a non-negative entry index (see 'oc "
                      "brain entries')");
        return OC_ERR_USAGE;
    }
    odk_brain *brain = brain_load_or_fail(path, st);
    if (!brain)
        return OC_ERR_PARSE;
    /* Validate index against actual entry count to avoid truncation
     * when casting long -> size_t on 32-bit platforms. */
    size_t n_entries = brain_entry_count(brain);
    if (n_entries > 0 && (size_t)index >= n_entries) {
        odk_brain_free(brain);
        oc_status_set(st, OC_ERR_USAGE, "--index %ld out of range (brain has %zu entries)", index,
                      n_entries);
        return OC_ERR_USAGE;
    }
    odk_error err;
    memset(&err, 0, sizeof(err));
    odk_status rc = odk_brain_discard_entry(brain, (size_t)index, &err);
    if (rc != ODK_OK) {
        odk_brain_free(brain);
        oc_status_set(st, OC_ERR_USAGE, "kernel refused the discard: %s",
                      err.text[0] ? err.text : "unknown index");
        return OC_ERR_USAGE;
    }
    long long epoch = brain_epoch(brain);
    if (brain_save_or_fail(brain, path, st) != OC_OK)
        return OC_ERR_IO;
    char sha[65] = "";
    if (!file_sha256(path, sha)) {
        oc_status_set(st, OC_ERR_IO, MSG_FAILED_HASH_BRAIN_S, path);
        return OC_ERR_IO;
    }
    if (!brain_write_file_field(
            out, "omnicheck.brain.discard/v0", path,
            "failed to write the discard document (brain store was discarded to '%s')", st))
        return OC_ERR_IO;
    int w2 = fprintf(out,
                     ",\"index\":%ld,\"discarded\":true,\"epoch\":%lld,"
                     "\"sha256\":\"%s\"}\n",
                     index, epoch, sha);
    if (w2 < 0 || ferror(out)) {
        oc_status_set(st, OC_ERR_IO,
                      "failed to write the discard document (brain store was discarded to '%s')",
                      path);
        return OC_ERR_IO;
    }
    return OC_OK;
}

/* Removes the brain store file and writes the reset outcome. */
oc_code oc_brain_cmd_reset(const char *file, FILE *out, oc_status *st) {
    char path[512];
    /* Prefer explicit file over environment/default; validate selected path. */
    if (brain_resolve_path(path, sizeof(path), file, st) != OC_OK)
        return OC_ERR_USAGE;
    int existed = file_exists(path) ? 1 : 0;
    int removed = 0;
    if (existed)
        removed = (remove(path) == 0) ? 1 : 0;
    /* Check removal failure before writing output. */
    if (existed && !removed) {
        oc_status_set(st, OC_ERR_IO, "failed to remove the brain file '%s'", path);
        return OC_ERR_IO;
    }
    if (!brain_write_file_field(out, "omnicheck.brain.reset/v0", path,
                                "failed to write the reset result for '%s'", st))
        return OC_ERR_IO;
    int w2 = fprintf(out, ",\"removed\":%s}\n", removed ? "true" : "false");
    if (w2 < 0 || ferror(out)) {
        oc_status_set(st, OC_ERR_IO, "failed to write the reset result for '%s'", path);
        return OC_ERR_IO;
    }
    return OC_OK;
}

/* ---------------------------------------------------------------------
 * SPRINT-28: `oc brain merge` -- deterministic memory federation. The
 * kernel has no native merge, so OmniCheck replays right's memory
 * counts into left through record_outcome (the kernel's own write
 * primitive): wins x +1.0, losses x -1.0, draws x 0.0, in the kernel's
 * own insertion order. Counts reproduce exactly; the EMA is re-derived
 * by the same replay (documented, not copied); links are not
 * transferred. --out must differ from --left/--right (no in-place
 * merge, ever).
 * --------------------------------------------------------------------- */

/* (SPRINT-28) The merge argument gate: three paths, the output distinct
 * from both inputs (an in-place merge would destroy an input on a
 * partial failure -- the atomicity discipline refuses it up front). */
static oc_code brain_merge_validate(const char *left, const char *right, const char *out_path,
                                    oc_status *st) {
    if (!left || !left[0] || !right || !right[0] || !out_path || !out_path[0]) {
        oc_status_set(st, OC_ERR_USAGE,
                      "brain merge requires --left A --right B --out C");
        return OC_ERR_USAGE;
    }
    if (strcmp(out_path, left) == 0 || strcmp(out_path, right) == 0) {
        oc_status_set(st, OC_ERR_USAGE,
                      "--out must differ from --left and --right (refusing "
                      "the in-place merge)");
        return OC_ERR_USAGE;
    }
    return OC_OK;
}

/* (SPRINT-28) Replays ONE memory entry's counts into the destination:
 * splits the canonical key "prim\x1finstr\x1fopt" (exactly three
 * non-empty parts -- a foreign key refuses loud instead of silently
 * stranding experience) and records wins/losses/draws with the same
 * rewards `oc brain record` uses. */
static oc_code brain_merge_replay_one(odk_brain *dst, const char *key, double wins, double losses,
                                      double draws, oc_status *st) {
    const char *sep1 = strchr(key, '\x1f');
    const char *sep2 = sep1 ? strchr(sep1 + 1, '\x1f') : NULL;
    if (!sep1 || !sep2 || sep1 == key || sep2 == sep1 + 1 || !sep2[1] ||
        strchr(sep2 + 1, '\x1f') != NULL) {
        oc_status_set(st, OC_ERR_PARSE,
                      "brain merge refused a non-canonical memory key (fail "
                      "loud -- the store holds a foreign entry)");
        return OC_ERR_PARSE;
    }
    size_t prim_len = (size_t)(sep1 - key);
    size_t instr_len = (size_t)(sep2 - (sep1 + 1));
    char prim[64], instr[4096], opt[8192];
    if (prim_len >= sizeof(prim) || instr_len >= sizeof(instr)) {
        oc_status_set(st, OC_ERR_PARSE, "brain merge refused an oversized memory key part");
        return OC_ERR_PARSE;
    }
    snprintf(prim, sizeof(prim), "%.*s", (int)prim_len, key);
    snprintf(instr, sizeof(instr), "%.*s", (int)instr_len, sep1 + 1);
    snprintf(opt, sizeof(opt), "%s", sep2 + 1);
    static const double rewards[3] = {1.0, -1.0, 0.0};
    double counts[3] = {wins, losses, draws};
    for (size_t k = 0; k < 3; k++) {
        for (double c = 0.0; c < counts[k]; c += 1.0) {
            odk_error err;
            memset(&err, 0, sizeof(err));
            if (odk_brain_record_outcome(dst, prim, instr, opt, rewards[k], &err) != ODK_OK) {
                oc_status_set(st, OC_ERR_INTERNAL, "kernel refused the merge replay: %s",
                              err.text[0] ? err.text : MSG_UNKNOWN_ERROR);
                return OC_ERR_INTERNAL;
            }
        }
    }
    return OC_OK;
}

/* (SPRINT-28) Replays every right-store entry into the destination in
 * the kernel's own insertion order (the entries report is the
 * deterministic iteration). *merged receives the entry count. */
static oc_code brain_merge_replay_all(odk_brain *dst, odk_brain *src, size_t *merged,
                                      oc_status *st) {
    char *report = odk_brain_entries_report_alloc(src);
    if (!report) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory listing the right-store entries");
        return OC_ERR_ALLOC;
    }
    oc_arena a;
    oc_arena_init(&a);
    oc_status pst;
    oc_status_clear(&pst);
    oc_code rc = OC_OK;
    oc_json *root = oc_json_parse(&a, report, strlen(report), &pst);
    const oc_json *entries = root ? oc_json_get(root, "entries") : NULL;
    if (!entries || entries->type != OC_JSON_ARR) {
        oc_status_set(st, OC_ERR_PARSE, "kernel entries report unreadable; merge refused");
        rc = OC_ERR_PARSE;
    } else {
        *merged = 0;
        for (size_t i = 0; rc == OC_OK && i < entries->n_items; i++) {
            const oc_json *e = entries->items[i];
            if (!e || e->type != OC_JSON_OBJ)
                continue;
            const char *key = oc_json_as_str(oc_json_get(e, "key"), NULL);
            if (!key)
                continue;
            double wins = oc_json_as_num(oc_json_get(e, "wins"), 0.0);
            double losses = oc_json_as_num(oc_json_get(e, "losses"), 0.0);
            double draws = oc_json_as_num(oc_json_get(e, "draws"), 0.0);
            rc = brain_merge_replay_one(dst, key, wins, losses, draws, st);
            if (rc == OC_OK)
                (*merged)++;
        }
    }
    oc_arena_destroy(&a);
    free(report);
    return rc;
}

/* (SPRINT-28) The merge result document: schema, the three paths, the
 * three sha256s, the merged entry count and the post-merge epoch.
 * Returns the ok-chain flag; brain_emit_doc reports the OOM. */
static int brain_merge_json(oc_strbuf *b, const char *left, const char *right, const char *out_path,
                            const char *sha_l, const char *sha_r, const char *sha_o,
                            size_t merged, long long epoch) {
    int ok = 1;
    if (oc_strbuf_appends(b, "{\"schema\":\"omnicheck.brain.merge/v0\",\"left\":") == 0)
        ok = 0;
    if (ok) {
        oc_strbuf_append_json_string(b, left);
        oc_strbuf_appends(b, ",\"right\":");
        oc_strbuf_append_json_string(b, right);
        oc_strbuf_appends(b, ",\"out\":");
        oc_strbuf_append_json_string(b, out_path);
        oc_strbuf_appends(b, ",\"sha256\":{\"left\":");
        oc_strbuf_append_json_string(b, sha_l);
        oc_strbuf_appends(b, ",\"right\":");
        oc_strbuf_append_json_string(b, sha_r);
        oc_strbuf_appends(b, ",\"out\":");
        oc_strbuf_append_json_string(b, sha_o);
        if (oc_strbuf_appendf(b,
                              "},\"entries_merged\":%zu,\"epoch\":%lld,"
                              "\"saved\":true}\n",
                              merged, epoch) == 0)
            ok = 0;
    }
    return ok;
}

/* Merges the right store's memory counts into a copy of the left store
 * and saves the result to the output path (fail loud everywhere). */
oc_code oc_brain_cmd_merge(const char *left, const char *right, const char *out_path, FILE *out,
                           oc_status *st) {
    oc_code rc = brain_merge_validate(left, right, out_path, st);
    if (rc != OC_OK)
        return rc;
    odk_brain *dst = brain_load_or_fail(left, st);
    if (!dst)
        return OC_ERR_PARSE;
    odk_brain *src = brain_load_or_fail(right, st);
    if (!src) {
        odk_brain_free(dst);
        return OC_ERR_PARSE;
    }
    size_t merged = 0;
    rc = brain_merge_replay_all(dst, src, &merged, st);
    odk_brain_free(src);
    long long epoch = -1;
    if (rc == OC_OK) {
        epoch = brain_epoch(dst);
        /* brain_save_or_fail frees the store on EVERY return path (the
         * shared ownership contract) -- the handle is NULLed so the
         * tail never double-frees. */
        rc = brain_save_or_fail(dst, out_path, st);
        dst = NULL;
    }
    odk_brain_free(dst);
    if (rc != OC_OK)
        return rc;
    char sha_l[65] = "", sha_r[65] = "", sha_o[65] = "";
    if (!file_sha256(left, sha_l) || !file_sha256(right, sha_r) || !file_sha256(out_path, sha_o)) {
        oc_status_set(st, OC_ERR_IO, "failed to hash a merge input or output");
        return OC_ERR_IO;
    }
    oc_strbuf b;
    oc_strbuf_init(&b);
    int ok = brain_merge_json(&b, left, right, out_path, sha_l, sha_r, sha_o, merged, epoch);
    return brain_emit_doc(out, &b, ok, "out of memory writing the merge document",
                          "failed to write the merge document", st);
}

#endif /* OC_EMBED_OMNIDECIDE */
