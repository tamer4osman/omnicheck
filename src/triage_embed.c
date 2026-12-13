#include "oc/triage_embed.h"

#include "oc/str.h"

#include <omnidecide.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Embedded protocol-v0 provider -- the in-process twin of
 * tools/omnidecide/oc_odk_provider.c. Every kernel call, every format
 * string and every skip rule below mirrors that shim on purpose: the C1
 * protocol-equality contract is that the embedded path and the sidecar
 * path produce BYTE-IDENTICAL responses for the same request bytes
 * (asserted by tests/test_triage_embed.c), so reports only ever differ
 * in the provider label.
 */

#define OC_TEMBED_EMIT_MAX (1u << 20) /* same sanity bound as the shim */

/* The shim's fixed provider-side rubric, byte-identical. */
static const char OC_TEMBED_INSTRUCTION[] =
    "Rank these static-analysis findings from most to least important "
    "for a developer to address first.";

/* Writes the embedded provider label (embedded:omnidecide-<version>). */
void oc_triage_embed_provider_label(char *buf, size_t sz) {
    snprintf(buf, sz, "embedded:omnidecide-%d.%d.%d", ODK_VERSION_MAJOR, ODK_VERSION_MINOR,
             ODK_VERSION_PATCH);
}

/* T7: pending kernel customization files (set once per scan). */
static const char *const *tembed_lexicon_paths = NULL;
static size_t tembed_n_lexicons = 0;
static const char *tembed_model_path = NULL;
static size_t tembed_lexicons_applied = 0;
static int tembed_model_applied = 0;

/* Sets the pending kernel customization files (lexicons and model), applied once per scan. */
void oc_triage_embed_set_kernel_files(const char *const *lexicon_paths, size_t n_lexicons,
                                      const char *model_path) {
    tembed_lexicon_paths = lexicon_paths;
    tembed_n_lexicons = n_lexicons;
    tembed_model_path = model_path;
    tembed_lexicons_applied = 0;
    tembed_model_applied = 0;
}

/* How many of the pending lexicons the kernel actually accepted. */
size_t oc_triage_embed_lexicons_applied(void) {
    return tembed_lexicons_applied;
}

/* Whether the pending model was accepted by the kernel. */
int oc_triage_embed_model_applied(void) {
    return tembed_model_applied;
}

/* Whether any kernel customization file is pending. */
int oc_triage_embed_files_requested(void) {
    return (tembed_n_lexicons > 0 || (tembed_model_path && tembed_model_path[0])) ? 1 : 0;
}

/* T7 loading, shared by the rank and explain responders: LOUD rejection
 * contract. On ANY kernel refusal the reason begins "kernel rejected "
 * (triage.c maps that to a loud usage error) and 0 is returned. */
static int tembed_load_files(odk_kernel *kernel, char *reason, size_t reason_sz) {
    for (size_t i = 0; i < tembed_n_lexicons; i++) {
        odk_error lerr;
        memset(&lerr, 0, sizeof(lerr));
        if (odk_kernel_load_lexicon(kernel, tembed_lexicon_paths[i], &lerr) == ODK_OK) {
            tembed_lexicons_applied++;
            continue;
        }
        snprintf(reason, reason_sz, "kernel rejected lexicon '%s': %s", tembed_lexicon_paths[i],
                 lerr.text[0] ? lerr.text : "unknown kernel error");
        return 0;
    }
    if (tembed_model_path && tembed_model_path[0]) {
        odk_error lerr;
        memset(&lerr, 0, sizeof(lerr));
        if (odk_kernel_load_model(kernel, tembed_model_path, &lerr) != ODK_OK) {
            snprintf(reason, reason_sz, "kernel rejected model file '%s': %s", tembed_model_path,
                     lerr.text[0] ? lerr.text : "unknown kernel error");
            return 0;
        }
        tembed_model_applied = 1;
    }
    return 1;
}

/* (SPRINT-26) the parsed request trio both responders work from: the
 * kernel-parsed document (the ids/texts point into it), the id/text
 * arrays in request order and the usable-item count. Always released
 * together. */
typedef struct {
    odk_json_value *root;
    const char **ids;
    const char **texts;
    size_t m;
} tembed_req;

/* (SPRINT-26) the parsed-request cleanup (arrays + document). */
static void tembed_req_free(tembed_req *r) {
    free(r->ids);
    free(r->texts);
    odk_json_free(r->root);
}

/* (SPRINT-26) the shared usable-item collector: ids and texts in
 * request order, texts become the rank options; same field checks, same
 * "skip unusable items" discipline. Returns the usable count. */
static size_t tembed_collect(const odk_json_value *items, size_t n, const char **ids,
                             const char **texts) {
    size_t m = 0;
    for (size_t i = 0; i < n; i++) {
        const odk_json_value *it = items->items[i];
        if (!it || it->type != ODK_JSON_OBJECT)
            continue;
        const odk_json_value *id = odk_json_object_get(it, "id");
        const odk_json_value *tx = odk_json_object_get(it, "text");
        if (!id || id->type != ODK_JSON_STRING || !tx || tx->type != ODK_JSON_STRING)
            continue;
        ids[m] = id->string;
        texts[m] = tx->string;
        m++;
    }
    return m;
}

/* (SPRINT-26) the responders' kernel start: the documented reviewed
 * English pack, set explicitly (never AUTO) so no detector variance can
 * enter the pipeline. Returns NULL when creation fails. */
static odk_kernel *tembed_kernel_start(void) {
    odk_kernel_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.language = ODK_LANG_EN;
    return odk_kernel_create_ex(&cfg);
}

/* (SPRINT-26) the rank responder's parse phase: the KERNEL's own
 * parser (same acceptance, same limits, same wire semantics as the
 * shim), the non-empty items array and the shared usable-item
 * collector. On 0 the reason carries the exact historical message; on
 * 1 the caller owns the trio in *r. */
static int tembed_rank_parse(const char *req, size_t req_len, tembed_req *r, char *reason,
                             size_t reason_sz) {
    memset(r, 0, sizeof(*r));
    if (!req || req_len == 0) {
        snprintf(reason, reason_sz, "embedded provider got an empty request");
        return 0;
    }
    odk_error err;
    memset(&err, 0, sizeof(err));
    r->root = odk_json_parse(req, req_len, &err);
    if (!r->root || r->root->type != ODK_JSON_OBJECT) {
        tembed_req_free(r);
        snprintf(reason, reason_sz, "embedded provider could not parse the request");
        return 0;
    }
    const odk_json_value *items = odk_json_object_get(r->root, "items");
    if (!items || items->type != ODK_JSON_ARRAY || items->item_count == 0) {
        tembed_req_free(r);
        snprintf(reason, reason_sz, "embedded provider found no items to rank");
        return 0;
    }
    size_t n = items->item_count;
    r->ids = calloc(n, sizeof(*r->ids));
    r->texts = calloc(n, sizeof(*r->texts));
    if (!r->ids || !r->texts) {
        tembed_req_free(r);
        snprintf(reason, reason_sz, "out of memory in the embedded provider");
        return 0;
    }
    r->m = tembed_collect(items, n, r->ids, r->texts);
    if (r->m == 0) {
        tembed_req_free(r);
        snprintf(reason, reason_sz, "embedded provider found no usable items");
        return 0;
    }
    return 1;
}

/* (SPRINT-26) the explain responder's parse phase: the KERNEL's own
 * parser, same acceptance and skip rules as the rank responder, plus
 * the rank primitive's two-option minimum. On 0 the reason carries the
 * exact historical message; on 1 the caller owns the trio in *r. */
static int tembed_explain_parse(const char *req, size_t req_len, tembed_req *r, char *reason,
                                size_t reason_sz) {
    memset(r, 0, sizeof(*r));
    if (!req || req_len == 0) {
        snprintf(reason, reason_sz, "embedded explain got an empty request");
        return 0;
    }
    odk_error err;
    memset(&err, 0, sizeof(err));
    r->root = odk_json_parse(req, req_len, &err);
    if (!r->root || r->root->type != ODK_JSON_OBJECT) {
        tembed_req_free(r);
        snprintf(reason, reason_sz, "embedded explain could not parse the request");
        return 0;
    }
    const odk_json_value *items = odk_json_object_get(r->root, "items");
    if (!items || items->type != ODK_JSON_ARRAY || items->item_count == 0) {
        tembed_req_free(r);
        snprintf(reason, reason_sz, "embedded explain found no items");
        return 0;
    }
    size_t n = items->item_count;
    r->ids = calloc(n, sizeof(*r->ids));
    r->texts = calloc(n, sizeof(*r->texts));
    if (!r->ids || !r->texts) {
        tembed_req_free(r);
        snprintf(reason, reason_sz, "out of memory in the embedded explain");
        return 0;
    }
    r->m = tembed_collect(items, n, r->ids, r->texts);
    /* The rank primitive (and with it the explain pass over the same
     * options) needs at least 2 options. */
    if (r->m < 2) {
        tembed_req_free(r);
        snprintf(reason, reason_sz,
                 "embedded explain needs at least 2 usable items (the rank "
                 "primitive requires at least 2 options)");
        return 0;
    }
    return 1;
}

/* (SPRINT-26) the rank kernel call and the ranked-item extraction: the
 * shim's exact call shape; ranked items come back best first. Returns
 * 1 ok, 0 with the reason set (the caller's result stays unreleased on
 * that path, the historical failure semantics). */
static int tembed_rank_call(odk_kernel *kernel, const char **texts, size_t m, odk_result *result,
                            odk_ranked_item **ranked, size_t *ranked_n, char *reason,
                            size_t reason_sz) {
    memset(result, 0, sizeof(*result));
    odk_error err;
    memset(&err, 0, sizeof(err));
    odk_status st =
        odk_evaluate_rank(kernel, OC_TEMBED_INSTRUCTION, texts, m, NULL, NULL, result, &err);
    if (st != ODK_OK) {
        snprintf(reason, reason_sz, "embedded provider rank call failed");
        return 0;
    }
    *ranked = NULL;
    size_t n = odk_result_rank_items(result, texts, m, ranked);
    if (n == 0 || !*ranked) {
        snprintf(reason, reason_sz, "embedded provider produced no ranked items");
        return 0;
    }
    *ranked_n = n;
    return 1;
}

/* (SPRINT-26) the read-only explain kernel call over ALL options: per
 * EXPLAIN.md it changes no arithmetic (the golden corpus stays
 * byte-identical), so rank arithmetic is untouched by construction.
 * Returns 1 ok (ex holds one entry per option), 0 with the reason set
 * and ex released. */
static int tembed_explain_call(odk_kernel *kernel, const char **texts, size_t m, odk_explain *ex,
                               char *reason, size_t reason_sz) {
    memset(ex, 0, sizeof(*ex));
    odk_error err;
    memset(&err, 0, sizeof(err));
    if (odk_explain_choice(kernel, OC_TEMBED_INSTRUCTION, texts, m, NULL, NULL, ex, &err) !=
            ODK_OK ||
        ex->option_count != m) {
        odk_explain_release(ex);
        snprintf(reason, reason_sz, "embedded explain call failed");
        return 0;
    }
    return 1;
}

/* (SPRINT-26) one emitted rank entry: the shim's skip rules (dead
 * indices, out-of-range, missing id) and its exact printf formats.
 * Returns 1 when the entry counts toward the emission cap, 0 when it
 * was skipped. */
static int tembed_rank_one(oc_strbuf *b, const odk_ranked_item *r, const char **ids, size_t m,
                           size_t i, size_t emitted, int *ok) {
    size_t idx = r->index;
    if (idx == (size_t)-1 || idx >= m || !ids[idx])
        return 0;
    if (emitted > 0 && oc_strbuf_appendc(b, ',') == 0)
        *ok = 0;
    if (*ok) {
        oc_strbuf_appends(b, "{\"id\":");
        oc_strbuf_append_json_string(b, ids[idx]);
        if (oc_strbuf_appendf(b, ",\"rank\":%zu,\"confidence\":%.4f}", i, r->score) == 0)
            *ok = 0;
    }
    return 1;
}

/* (SPRINT-26) the rank response body: EVERY ranked entry, best first --
 * same walk, same skip rules, same cap, same printf formats as the
 * shim's stdout block. Returns 1 ok, 0 OOM. */
static int tembed_rank_emit(oc_strbuf *b, const odk_ranked_item *ranked, size_t ranked_n,
                            const char **ids, size_t m) {
    int ok = 1;
    if (oc_strbuf_appendf(b, "{\"model\":\"omnidecide-c/%d.%d.%d\",\"ranks\":[", ODK_VERSION_MAJOR,
                          ODK_VERSION_MINOR, ODK_VERSION_PATCH) == 0)
        ok = 0;
    size_t emitted = 0;
    for (size_t i = 0; ok && i < ranked_n && emitted < OC_TEMBED_EMIT_MAX; i++)
        emitted += tembed_rank_one(b, &ranked[i], ids, m, i, emitted, &ok);
    if (ok && oc_strbuf_appends(b, "]}\n") == 0)
        ok = 0;
    return ok;
}

/* (SPRINT-26) the explain response body: entries in REQUEST order (a
 * stable 1:1 mapping onto the caller's items); probability %.4f,
 * channels %.17g -- the auditor's formats. Returns 1 ok, 0 OOM. */
static int tembed_explain_emit(oc_strbuf *b, const odk_explain *ex, const char **ids, size_t m) {
    int ok = 1;
    if (oc_strbuf_appendf(b, "{\"model\":\"omnidecide-c/%d.%d.%d\",\"explain\":[",
                          ODK_VERSION_MAJOR, ODK_VERSION_MINOR, ODK_VERSION_PATCH) == 0)
        ok = 0;
    for (size_t i = 0; ok && i < m; i++) {
        const odk_explain_option *o = &ex->options[i];
        if (i > 0 && oc_strbuf_appendc(b, ',') == 0)
            ok = 0;
        if (!ok)
            break;
        oc_strbuf_appends(b, "{\"id\":");
        oc_strbuf_append_json_string(b, ids[i]);
        if (oc_strbuf_appendf(b,
                              ",\"probability\":%.4f,\"fused\":%.17g,"
                              "\"tf_cosine\":%.17g,\"jaccard\":%.17g,"
                              "\"trigram\":%.17g,\"whole\":%.17g,"
                              "\"best_chunk\":%.17g,\"contextual\":%.17g,"
                              "\"directional\":%.17g}",
                              o->probability, o->fused, o->tf_cosine, o->jaccard, o->trigram,
                              o->whole, o->best_chunk, o->contextual, o->directional) == 0)
            ok = 0;
    }
    if (ok && oc_strbuf_appends(b, "]}\n") == 0)
        ok = 0;
    return ok;
}

/* (SPRINT-26) the shared response handoff: an incomplete buffer is
 * destroyed and reported OOM; otherwise the buffer is NUL-terminated
 * and handed to the caller -- oc_strbuf's exact bytes, including the
 * trailing newline (the payload length excludes the NUL). Returns 1
 * ok. */
static int tembed_handoff(oc_strbuf *b, int ok, char **resp, size_t *resp_len, char *reason,
                          size_t reason_sz, const char *oom_msg) {
    if (ok && b->data != NULL && oc_strbuf_appendc(b, '\0') == 0)
        ok = 0;
    if (!ok || b->data == NULL) {
        oc_strbuf_destroy(b);
        snprintf(reason, reason_sz, "%s", oom_msg);
        return 0;
    }
    *resp = b->data;
    *resp_len = b->len - 1;
    return 1;
}

/* The embedded rank responder: parses the request, starts the kernel (applying the pending files)
 * and ranks; 0 with the reason on any refusal. */
int oc_triage_embed_respond(const char *req, size_t req_len, char **resp, size_t *resp_len,
                            char *reason, size_t reason_sz) {
    *resp = NULL;
    *resp_len = 0;
    if (reason_sz > 0)
        reason[0] = '\0';

    tembed_req rq;
    if (!tembed_rank_parse(req, req_len, &rq, reason, reason_sz))
        return 0;

    odk_kernel *kernel = tembed_kernel_start();
    if (!kernel) {
        tembed_req_free(&rq);
        snprintf(reason, reason_sz, "embedded provider could not create the kernel");
        return 0;
    }
    /* T7: lexicon packs and a model file load right after kernel
     * creation, before any ranking. A file the kernel refuses is LOUD
     * (the reason begins "kernel rejected " and triage.c fails the run). */
    if (!tembed_load_files(kernel, reason, reason_sz)) {
        odk_kernel_free(kernel);
        tembed_req_free(&rq);
        return 0;
    }

    odk_result result;
    odk_ranked_item *ranked = NULL;
    size_t ranked_n = 0;
    if (!tembed_rank_call(kernel, rq.texts, rq.m, &result, &ranked, &ranked_n, reason, reason_sz)) {
        odk_kernel_free(kernel);
        tembed_req_free(&rq);
        return 0;
    }

    oc_strbuf b;
    oc_strbuf_init(&b);
    int ok = tembed_rank_emit(&b, ranked, ranked_n, rq.ids, rq.m);

    odk_result_rank_items_free(ranked);
    odk_result_release(&result);
    odk_kernel_free(kernel);
    tembed_req_free(&rq);

    return tembed_handoff(&b, ok, resp, resp_len, reason, reason_sz,
                          "out of memory in the embedded provider");
}

/* The embedded explain responder: parses the request and produces per-option rationales; 0 with the
 * reason on any refusal. */
int oc_triage_embed_explain(const char *req, size_t req_len, char **resp, size_t *resp_len,
                            char *reason, size_t reason_sz) {
    *resp = NULL;
    *resp_len = 0;
    if (reason_sz > 0)
        reason[0] = '\0';

    tembed_req rq;
    if (!tembed_explain_parse(req, req_len, &rq, reason, reason_sz))
        return 0;

    odk_kernel *kernel = tembed_kernel_start();
    if (!kernel) {
        tembed_req_free(&rq);
        snprintf(reason, reason_sz, "embedded explain could not create the kernel");
        return 0;
    }
    /* T7 hooks, same as the rank responder: a kernel refusal is LOUD
     * ("kernel rejected ..." reason). */
    if (!tembed_load_files(kernel, reason, reason_sz)) {
        odk_kernel_free(kernel);
        tembed_req_free(&rq);
        return 0;
    }

    odk_explain ex;
    if (!tembed_explain_call(kernel, rq.texts, rq.m, &ex, reason, reason_sz)) {
        odk_kernel_free(kernel);
        tembed_req_free(&rq);
        return 0;
    }

    oc_strbuf b;
    oc_strbuf_init(&b);
    int ok = tembed_explain_emit(&b, &ex, rq.ids, rq.m);

    odk_explain_release(&ex);
    odk_kernel_free(kernel);
    tembed_req_free(&rq);

    return tembed_handoff(&b, ok, resp, resp_len, reason, reason_sz,
                          "out of memory in the embedded explain");
}
