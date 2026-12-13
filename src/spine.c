#include "oc/spine.h"

#include "report_resolve.h"

#include "oc/json.h"
#include "oc/sha256.h"
#include "oc/str.h"

#include <odk_spine.h>
#include <omnidecide.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* SPRINT-30 W4 dogfood: the repeated literals this file's gate named. */
static const char *const MSG_OUT_MEMORY_WRITING_PIN_STORE = "out of memory writing the pin store";

/*
 * T5 implementation. The kernel spine owns decision semantics and ids;
 * OmniCheck owns the durable store (one JSON document, atomic writes,
 * deterministic field order). The store is parsed with the hardened
 * oc_json parser (OC_JSON_MAX_ENTRIES budget applies) and capped at
 * OC_SPINE_MAX_PINS.
 */

#define OC_SPINE_MAX_PINS 10000u

static void spine_file_path(char *buf, size_t sz) {
    const char *env = getenv("OC_SPINE_FILE");
    snprintf(buf, sz, "%s", (env && env[0]) ? env : OC_SPINE_DEFAULT_FILE);
}

static int spine_file_exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    fclose(f);
    return 1;
}

/* Atomic store write: tmp file + fflush + fsync + rename (the C5
 * crash-safety discipline; the store is a plain 0644 document). */
static int spine_atomic_write(const char *path, const char *data, size_t len) {
    char tmp[560];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f)
        return 0;
    if (fwrite(data, 1, len, f) != len || fflush(f) != 0) {
        fclose(f);
        remove(tmp);
        return 0;
    }
    if (fsync(fileno(f)) != 0) {
        fclose(f);
        remove(tmp);
        return 0;
    }
    fclose(f);
    if (rename(tmp, path) != 0) {
        remove(tmp);
        return 0;
    }
    return 1;
}

/* Loads the store document into the caller's arena; returns the pins
 * array (or NULL when the store is absent, which is an empty store). */
static oc_json *spine_load_store(const char *path, oc_arena *a, oc_status *st) {
    if (!spine_file_exists(path))
        return NULL;
    char *data = NULL;
    size_t len = 0;
    oc_code rc = oc_read_file(path, &data, &len, st);
    if (rc != OC_OK)
        return NULL;
    oc_status pst;
    oc_status_clear(&pst);
    oc_json *root = oc_json_parse(a, data, len, &pst);
    free(data);
    if (!root || root->type != OC_JSON_OBJ ||
        strcmp(oc_json_as_str(oc_json_get(root, "schema"), ""), "omnicheck.spine/v0") != 0) {
        oc_status_set(st, OC_ERR_PARSE,
                      "pin store '%s' is corrupt or foreign; refusing (fail "
                      "loud -- move it aside or delete it)",
                      path);
        return NULL;
    }
    return root;
}

#if !defined(OC_EMBED_OMNIDECIDE)

/* No vendored kernel: pin/replay cannot evaluate; fail loud. The list
 * command is pure store reading and stays available. */
/* (SPRINT-26) the spine-add failure cleanup (pin, engine, arena). */
static void spine_add_cleanup(odk_spine_decision_pin *pin, spine_engine *e, oc_arena *a) {
    odk_spine_decision_pin_release(pin);
    spine_engine_free(e);
    oc_arena_destroy(a);
}

/* Stub build (no vendored kernel): refuses the pin command loud. */
oc_code oc_spine_cmd_add(const char *file, const char *request, const char *replay_class, FILE *out,
                         oc_status *st) {
    (void)file;
    (void)request;
    (void)replay_class;
    (void)out;
    oc_status_set(st, OC_ERR_USAGE,
                  "oc pin requires the vendored OmniDecide kernel (not "
                  "vendored in this build)");
    return OC_ERR_USAGE;
}

/* Stub build (no vendored kernel): refuses the replay command loud. */
oc_code oc_spine_cmd_replay(const char *file, const char *pin_id, FILE *out, int *verdict_out,
                            oc_status *st) {
    (void)file;
    (void)pin_id;
    (void)out;
    (void)verdict_out;
    oc_status_set(st, OC_ERR_USAGE,
                  "oc replay requires the vendored OmniDecide kernel (not "
                  "vendored in this build)");
    return OC_ERR_USAGE;
}

/* Stub build (no vendored kernel): refuses replay --all loud. */
oc_code oc_spine_cmd_replay_all(const char *file, FILE *out, int *verdict_out, oc_status *st) {
    (void)file;
    (void)out;
    (void)verdict_out;
    oc_status_set(st, OC_ERR_USAGE,
                  "oc pin replay requires the vendored OmniDecide kernel (not "
                  "vendored in this build)");
    return OC_ERR_USAGE;
}

/* Stub build (no vendored kernel): refuses the suppress command loud. */
oc_code oc_spine_cmd_suppress_add(const char *file, const char *report_path,
                                  const char *fingerprint, const char *reason, FILE *out,
                                  oc_status *st) {
    (void)file;
    (void)report_path;
    (void)fingerprint;
    (void)reason;
    (void)out;
    oc_status_set(st, OC_ERR_USAGE,
                  "oc suppress requires the vendored OmniDecide kernel (not "
                  "vendored in this build)");
    return OC_ERR_USAGE;
}

/* Stub build (no vendored kernel): the gate fail-opens -- suppression
 * receipts cannot be verified, so nothing is suppressed (fail-closed
 * for the benefit, fail-open for the scan). */
oc_code oc_spine_gate_apply(const char *file, oc_finding_vec *v, oc_spine_outcome *out,
                            oc_status *st) {
    (void)file;
    (void)v;
    (void)st;
    memset(out, 0, sizeof(*out));
    out->requested = 1;
    spine_file_path(out->file, sizeof(out->file));
    snprintf(out->reason, sizeof(out->reason),
             "receipts not verifiable without the vendored kernel; nothing "
             "suppressed");
    return OC_OK;
}

#else /* OC_EMBED_OMNIDECIDE */

/* First-party request pre-validation. The vendored spine's error path
 * for an unknown primitive frees the parsed request document BEFORE
 * formatting the diagnostic that reads back into it -- a heap-use-after-
 * free (ASan-confirmed, third_party, NOT patched in the vendored tree
 * to keep VENDOR.sha256 intact). OmniCheck therefore validates the
 * request shape itself and only hands the spine well-formed documents;
 * anything else fails loud here with our own message. */
static const char *const SPINE_PRIMITIVES[] = {"choice",  "score",   "rank",
                                               "compare", "extract", "noul"};

static int spine_primitive_known(const char *p) {
    for (size_t i = 0; i < sizeof(SPINE_PRIMITIVES) / sizeof(*SPINE_PRIMITIVES); i++)
        if (strcmp(p, SPINE_PRIMITIVES[i]) == 0)
            return 1;
    return 0;
}

static int spine_primitive_needs_options(const char *p) {
    return strcmp(p, "choice") == 0 || strcmp(p, "rank") == 0 || strcmp(p, "compare") == 0;
}

/* Validates the request document shape. Returns 0 and sets st on any
 * violation (fail loud), 1 when the shape is well-formed. */
static int spine_validate_request(const char *request, oc_arena *a, oc_status *st) {
    oc_status pst;
    oc_status_clear(&pst);
    oc_json *root = oc_json_parse(a, request, strlen(request), &pst);
    if (!root || root->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE, "pin request must be a JSON object (fail loud)");
        return 0;
    }
    const char *primitive = oc_json_as_str(oc_json_get(root, "primitive"), NULL);
    if (!primitive || !spine_primitive_known(primitive)) {
        oc_status_set(st, OC_ERR_USAGE,
                      "pin request primitive must be one of choice|score|rank|"
                      "compare|extract|noul (fail loud)");
        return 0;
    }
    const char *instruction = oc_json_as_str(oc_json_get(root, "instruction"), NULL);
    if (!instruction || !instruction[0]) {
        oc_status_set(st, OC_ERR_USAGE,
                      "pin request requires a non-empty \"instruction\" string "
                      "(fail loud)");
        return 0;
    }
    if (spine_primitive_needs_options(primitive)) {
        const oc_json *options = oc_json_get(root, "options");
        if (!options || options->type != OC_JSON_ARR || options->n_items < 2) {
            oc_status_set(st, OC_ERR_USAGE,
                          "pin request primitive '%s' requires \"options\": an "
                          "array of at least 2 strings (fail loud)",
                          primitive);
            return 0;
        }
        for (size_t i = 0; i < options->n_items; i++) {
            const oc_json *o = options->items[i];
            if (!o || o->type != OC_JSON_STR) {
                oc_status_set(st, OC_ERR_USAGE,
                              "pin request options must all be strings "
                              "(fail loud)");
                return 0;
            }
        }
    }
    return 1;
}

/* (SPRINT-26) the kernel+spine engine pair of one spine command (both
 * freed together; the pin document is released separately by its own
 * owner). */
typedef struct {
    odk_kernel *kernel;
    odk_spine *spine;
} spine_engine;

static void spine_engine_free(spine_engine *e) {
    if (e->spine)
        odk_spine_free(e->spine);
    if (e->kernel)
        odk_kernel_free(e->kernel);
    e->spine = NULL;
    e->kernel = NULL;
}

/* (SPRINT-26) start the engine pair (the EN kernel configuration is
 * the spine tier's fixed setup). Returns OC_OK or OC_ERR_INTERNAL
 * (status set; both slots freed on failure). */
static oc_code spine_add_start(spine_engine *e, oc_status *st) {
    e->kernel = NULL;
    e->spine = NULL;
    odk_kernel_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.language = ODK_LANG_EN;
    e->kernel = odk_kernel_create_ex(&cfg);
    e->spine = odk_spine_create();
    if (!e->kernel || !e->spine) {
        spine_engine_free(e);
        oc_status_set(st, OC_ERR_INTERNAL, "kernel or spine failed to start");
        return OC_ERR_INTERNAL;
    }
    return OC_OK;
}

/* (SPRINT-26) the spine-add failure cleanup (pin, engine, arena). */
static void spine_add_cleanup(odk_spine_decision_pin *pin, spine_engine *e, oc_arena *a) {
    odk_spine_decision_pin_release(pin);
    spine_engine_free(e);
    oc_arena_destroy(a);
}

/* (SPRINT-26) the spine-add argument validation: the request document
 * must parse (shape-checked against a scratch arena) and the replay
 * class must be one of the three documented classes. Returns OC_OK or
 * OC_ERR_USAGE (status set). */
static oc_code spine_add_validate(const char *request, const char *replay_class, oc_status *st) {
    if (!request || !request[0]) {
        oc_status_set(st, OC_ERR_USAGE, "--request requires a JSON document");
        return OC_ERR_USAGE;
    }
    {
        oc_arena va;
        oc_arena_init(&va);
        int shape_ok = spine_validate_request(request, &va, st);
        oc_arena_destroy(&va);
        if (!shape_ok)
            return OC_ERR_USAGE;
    }
    if (!replay_class ||
        (strcmp(replay_class, "exact") != 0 && strcmp(replay_class, "semantic") != 0 &&
         strcmp(replay_class, "foreign") != 0)) {
        oc_status_set(st, OC_ERR_USAGE, "--class must be exact|semantic|foreign");
        return OC_ERR_USAGE;
    }
    return OC_OK;
}

/* (SPRINT-26) load (or start) the store and enforce the pin budget.
 * Returns OC_OK (store may be NULL on a fresh store), or the failure
 * (status set). */
static oc_code spine_store_ready(const char *path, oc_arena *a, oc_status *st, oc_json **store,
                                 size_t *n_pins) {
    *store = spine_load_store(path, a, st);
    if (spine_file_exists(path) && !*store)
        return st->code ? st->code : OC_ERR_USAGE; /* fail loud on a corrupt store */
    *n_pins = 0;
    if (*store) {
        const oc_json *pins = oc_json_get(*store, "pins");
        if (pins && pins->type == OC_JSON_ARR)
            *n_pins = pins->n_items;
    }
    if (*n_pins + 1 > OC_SPINE_MAX_PINS) {
        oc_status_set(st, OC_ERR_USAGE,
                      "pin store '%s' exceeds the %u-pin budget; refusing "
                      "loudly",
                      path, (unsigned)OC_SPINE_MAX_PINS);
        return OC_ERR_USAGE;
    }
    return OC_OK;
}

/* (SPRINT-26) one stored pin re-serialized from the parsed document
 * (the original bytes are unknown on rewrite). Returns 1 ok, 0 OOM. */
static int spine_rewrite_pin(oc_strbuf *b, const oc_json *p) {
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_jsonw_obj_begin(&w);
    for (size_t k = 0; k < p->n_fields; k++) {
        oc_jsonw_key(&w, p->keys[k]);
        const oc_json *val = p->vals[k];
        if (val->type == OC_JSON_STR)
            oc_jsonw_str(&w, val->str);
        else if (val->type == OC_JSON_NUM)
            oc_jsonw_float(&w, val->number);
        else if (val->type == OC_JSON_BOOL)
            oc_jsonw_bool(&w, val->boolean);
        else
            oc_jsonw_str(&w, NULL);
    }
    oc_jsonw_obj_end(&w);
    int ok = w.buf.data != NULL;
    if (ok)
        oc_strbuf_appends(b, w.buf.data);
    oc_jsonw_destroy(&w);
    return ok;
}

/* (SPRINT-26) the store rewrite head: the schema prefix, then every
 * stored pin comma-separated, then the comma before the new pin.
 * Returns 1 ok, 0 OOM. */
static int spine_rewrite_head(oc_strbuf *b, const oc_json *store, size_t n_pins) {
    if (oc_strbuf_appends(b, "{\"schema\":\"omnicheck.spine/v0\",\"pins\":[") == 0)
        return 0;
    if (n_pins == 0)
        return 1;
    const oc_json *pins = oc_json_get(store, "pins");
    for (size_t i = 0; i < pins->n_items; i++) {
        if (i > 0 && oc_strbuf_appendc(b, ',') == 0)
            return 0;
        if (!spine_rewrite_pin(b, pins->items[i]))
            return 0;
    }
    if (oc_strbuf_appendc(b, ',') == 0)
        return 0;
    return 1;
}

/* (SPRINT-26) one quoted-string field of the pin document; while *ok,
 * writes `,"key":value`. */
static void spine_field(oc_strbuf *b, const char *key, const char *val, int *ok) {
    if (!*ok)
        return;
    if (oc_strbuf_appends(b, ",\"") == 0 || oc_strbuf_appends(b, key) == 0 ||
        oc_strbuf_appends(b, "\":") == 0) {
        *ok = 0;
        return;
    }
    oc_strbuf_append_json_string(b, val);
}

/* (SPRINT-28) The shared store commit (SPRINT-28 dedup with the pin
 * add tail): OOM-check the assembled document, write it atomically,
 * report the named failure. Destroys the buffer on every path. */
static oc_code spine_store_commit(oc_strbuf *b, const char *path, oc_status *st) {
    if (!b->data || b->len == 0) {
        oc_strbuf_destroy(b);
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_WRITING_PIN_STORE);
        return OC_ERR_ALLOC;
    }
    if (!spine_atomic_write(path, b->data, b->len)) {
        oc_strbuf_destroy(b);
        oc_status_set(st, OC_ERR_IO, "failed to save the pin store '%s'", path);
        return OC_ERR_IO;
    }
    return OC_OK;
}

/* (SPRINT-26) the new pin document (the timestamp is a fixed 0: the
 * caller-supplied pin timestamp is part of the record; wall-clock time
 * would break byte determinism). Confidence serializes with %.17g as a
 * STRING: the store re-serializes through the JSON parser on every
 * append, and a %.6g float rewrite would silently degrade the
 * exact-confidence replay verdict. Returns 1 ok, 0 OOM. */
static int spine_pin_doc(oc_strbuf *b, const odk_spine_decision_pin *pin, const char *our_id,
                         const char *request, const char *replay_class, const char *current_fp) {
    int ok = 1;
    if (oc_strbuf_appends(b, "{\"id\":") == 0)
        return 0;
    oc_strbuf_append_json_string(b, our_id);
    spine_field(b, "spine_pin_id", pin->pin_id ? pin->pin_id : "", &ok);
    spine_field(b, "kernel_version",
                pin->kernel_version ? pin->kernel_version : ODK_SPINE_KERNEL_VERSION, &ok);
    spine_field(b, "schema_fp", pin->schema_fp ? pin->schema_fp : current_fp, &ok);
    spine_field(b, "request", pin->request_json ? pin->request_json : request, &ok);
    spine_field(b, "decision", pin->decision ? pin->decision : "", &ok);
    char conf[40];
    snprintf(conf, sizeof(conf), "%.17g", pin->confidence);
    spine_field(b, "confidence", conf, &ok);
    spine_field(b, "replay_class", replay_class, &ok);
    if (ok && oc_strbuf_appendf(b, ",\"timestamp\":%lld}", (long long)0) == 0)
        ok = 0;
    return ok;
}

/* (SPRINT-26) load the pin store for a replay (a missing store gets
 * the usage hint). Returns OC_OK, or the failure (status set). */
static oc_code spine_replay_store(const char *path, oc_arena *a, oc_status *st, oc_json **store) {
    *store = spine_load_store(path, a, st);
    if (*store)
        return OC_OK;
    if (!spine_file_exists(path)) {
        oc_status_set(st, OC_ERR_USAGE,
                      "no pin store at '%s' (pin a "
                      "decision first with 'oc pin add')",
                      path);
    }
    return st->code ? st->code : OC_ERR_USAGE;
}

/* (SPRINT-26) the pin lookup by id in the store. */
static const oc_json *spine_find_pin(const oc_json *store, const char *pin_id) {
    const oc_json *pins = oc_json_get(store, "pins");
    if (!pins || pins->type != OC_JSON_ARR)
        return NULL;
    for (size_t i = 0; i < pins->n_items; i++) {
        const oc_json *p = pins->items[i];
        const char *id = oc_json_as_str(oc_json_get(p, "id"), NULL);
        if (id && strcmp(id, pin_id) == 0)
            return p;
    }
    return NULL;
}

/* (SPRINT-26) the C3 schema-fingerprint guard: copies both
 * fingerprints into the caller's buffers BEFORE any owner is freed
 * (the message references arena- and spine-owned strings -- ASan
 * caught the use-after-free here). Returns 1 match, 0 mismatch. */
static int spine_fp_match(odk_spine *spine, const char *stored_fp, char *stored_buf,
                          size_t stored_cap, char *current_buf, size_t current_cap) {
    const char *current_fp = odk_spine_schema_fingerprint(spine);
    snprintf(stored_buf, stored_cap, "%s", stored_fp);
    snprintf(current_buf, current_cap, "%s", current_fp);
    return strcmp(stored_fp, current_fp) == 0;
}

/* (SPRINT-26) the foreign-class replay: recorded lineage only, not
 * re-derivable locally. */
static void spine_replay_foreign(FILE *out, const char *pin_id) {
    fprintf(out,
            "{\"schema\":\"omnicheck.spine.replay/v0\",\"id\":\"%s\","
            "\"verdict\":\"foreign\",\"note\":\"recorded lineage only; "
            "not re-derivable locally\",\"schema_fp_matches\":true}\n",
            pin_id);
}

/* (SPRINT-26) the re-derivation with the current kernel. Returns
 * OC_OK or the failure (status set; the kernel is freed here). */
static oc_code spine_replay_evaluate(const char *request_json, char **decision, double *confidence,
                                     char **result_json, oc_status *st) {
    odk_kernel_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.language = ODK_LANG_EN;
    odk_kernel *kernel = odk_kernel_create_ex(&cfg);
    if (!kernel) {
        oc_status_set(st, OC_ERR_INTERNAL, "kernel failed to start");
        return OC_ERR_INTERNAL;
    }
    odk_spine_error err;
    memset(&err, 0, sizeof(err));
    *decision = NULL;
    *confidence = 0.0;
    *result_json = NULL;
    odk_spine_status src =
        odk_spine_evaluate_request(kernel, request_json, decision, confidence, result_json, &err);
    odk_kernel_free(kernel);
    if (src != ODK_SPINE_OK) {
        free(*decision);
        free(*result_json);
        *decision = NULL;
        *result_json = NULL;
        oc_status_set(st, OC_ERR_INTERNAL, "replay evaluation failed: %s",
                      err.text[0] ? err.text : "unknown error");
        return OC_ERR_INTERNAL;
    }
    return OC_OK;
}

/* (SPRINT-26) the replay verdict: exact when the decision and the
 * %.17g confidence both match, semantic when only the decision does,
 * mismatch otherwise. */
static const char *spine_verdict(const char *stored_decision, const char *decision,
                                 double stored_conf, double confidence) {
    char ea[32], eb[32];
    snprintf(ea, sizeof(ea), "%.17g", stored_conf);
    snprintf(eb, sizeof(eb), "%.17g", confidence);
    if (strcmp(stored_decision, decision ? decision : "") == 0 && strcmp(ea, eb) == 0)
        return "exact";
    if (strcmp(stored_decision, decision ? decision : "") == 0)
        return "semantic";
    return "mismatch";
}

/* (SPRINT-26) the replay verdict document. */
static void spine_replay_emit(FILE *out, const char *pin_id, const char *verdict,
                              const char *stored_decision, double stored_conf, const char *decision,
                              double confidence) {
    fprintf(out,
            "{\"schema\":\"omnicheck.spine.replay/v0\",\"id\":\"%s\","
            "\"verdict\":\"%s\",\"expected\":",
            pin_id, verdict);
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_jsonw_str(&w, stored_decision);
    fprintf(out, "%s,\"actual\":", w.buf.data ? w.buf.data : "null");
    oc_jsonw_destroy(&w);
    oc_jsonw_init(&w);
    oc_jsonw_str(&w, decision ? decision : "");
    fprintf(out,
            "%s,\"expected_confidence\":%.17g,\"actual_confidence\":%.17g,"
            "\"schema_fp_matches\":true}\n",
            w.buf.data ? w.buf.data : "null", stored_conf, confidence);
    oc_jsonw_destroy(&w);
}

/* (SPRINT-26) the pin-store path: the default location or the
 * caller's --file override. */
static void spine_store_path(const char *file, char *path, size_t cap) {
    spine_file_path(path, cap);
    if (file && file[0])
        snprintf(path, cap, "%s", file);
}

/* (SPRINT-26) the pin decision of spine-add; on refusal the engine is
 * freed and the status carries the kernel's diagnostic. Returns
 * ODK_SPINE_OK or the refusal (the engine is freed on refusal). */
static odk_spine_status spine_add_pin(spine_engine *e, const char *request,
                                      const char *replay_class, odk_spine_decision_pin *pin,
                                      oc_status *st) {
    odk_spine_error err;
    memset(&err, 0, sizeof(err));
    odk_spine_decision_pin_init(pin);
    odk_spine_status src =
        odk_spine_pin(e->spine, e->kernel, request, "oc-pin", replay_class, 0, pin, &err);
    if (src != ODK_SPINE_OK) {
        spine_engine_free(e);
        oc_status_set(st, OC_ERR_USAGE, "kernel refused the pin request: %s",
                      err.text[0] ? err.text : "invalid request document");
    }
    return src;
}

/* (SPRINT-26) the C3 fingerprint guard body: on mismatch the spine is
 * freed and the status carries the fail-loud message. Returns 1
 * match, 0 mismatch (the spine is freed on mismatch). */
static int spine_fp_guard(odk_spine *spine, const char *stored_fp, const char *pin_id,
                          oc_status *st) {
    char stored_buf[128], current_buf[128];
    if (spine_fp_match(spine, stored_fp, stored_buf, sizeof(stored_buf), current_buf,
                       sizeof(current_buf)))
        return 1;
    odk_spine_free(spine);
    oc_status_set(st, OC_ERR_USAGE,
                  "schema fingerprint mismatch: pin '%s' was recorded "
                  "under %s, the running build is %s; replay refused "
                  "(fail loud -- pin the decision anew to move forward)",
                  pin_id, stored_buf, current_buf);
    return 0;
}

/* (SPRINT-26) the foreign-class shortcut: recorded lineage only, the
 * verdict flag is 0. The spine and the arena are consumed here. */
static oc_code spine_replay_foreign_path(odk_spine *spine, FILE *out, const char *pin_id,
                                         int *verdict_out, oc_arena *a) {
    odk_spine_free(spine);
    spine_replay_foreign(out, pin_id);
    oc_arena_destroy(a);
    if (verdict_out)
        *verdict_out = 0;
    return OC_OK;
}

/* (SPRINT-26) the replay tail: the verdict document, the engine
 * cleanup and the caller's verdict flag. */
static void spine_replay_finish(FILE *out, const char *pin_id, const char *verdict,
                                const char *stored_decision, double stored_conf, char *decision,
                                double confidence, char *result_json, int *verdict_out) {
    spine_replay_emit(out, pin_id, verdict, stored_decision, stored_conf, decision, confidence);
    free(decision);
    free(result_json);
    if (verdict_out)
        *verdict_out = (strcmp(verdict, "mismatch") == 0) ? 1 : 0;
}

/* (SPRINT-26) the stored pin fields of a replay. */
typedef struct {
    const char *stored_fp;
    const char *stored_decision;
    double stored_conf;
    const char *request_json;
    const char *stored_class;
} spine_stored;

static void spine_stored_read(spine_stored *s, const oc_json *hit) {
    s->stored_fp = oc_json_as_str(oc_json_get(hit, "schema_fp"), "");
    s->stored_decision = oc_json_as_str(oc_json_get(hit, "decision"), "");
    const char *conf_str = oc_json_as_str(oc_json_get(hit, "confidence"), "0");
    s->stored_conf = conf_str[0] ? strtod(conf_str, NULL) : 0.0;
    s->request_json = oc_json_as_str(oc_json_get(hit, "request"), "");
    s->stored_class = oc_json_as_str(oc_json_get(hit, "replay_class"), "exact");
}

/* Pins one replay decision: validates the request, stores the pin and writes the receipt. */
oc_code oc_spine_cmd_add(const char *file, const char *request, const char *replay_class, FILE *out,
                         oc_status *st) {
    oc_code rc = spine_add_validate(request, replay_class, st);
    if (rc != OC_OK)
        return rc;

    char path[512];
    spine_store_path(file, path, sizeof(path));

    spine_engine eng;
    if (spine_add_start(&eng, st) != OC_OK)
        return OC_ERR_INTERNAL;

    odk_spine_decision_pin pin;
    if (spine_add_pin(&eng, request, replay_class, &pin, st) != ODK_SPINE_OK)
        return OC_ERR_USAGE;

    oc_arena a;
    oc_arena_init(&a);
    oc_json *store = NULL;
    size_t n_pins = 0;
    rc = spine_store_ready(path, &a, st, &store, &n_pins);
    if (rc != OC_OK) {
        spine_add_cleanup(&pin, &eng, &a);
        return rc;
    }
    char our_id[32];
    snprintf(our_id, sizeof(our_id), "p%06zu", n_pins + 1);
    const char *current_fp = odk_spine_schema_fingerprint(eng.spine);
    oc_strbuf b;
    oc_strbuf_init(&b);
    int ok = spine_rewrite_head(&b, store, n_pins) &&
             spine_pin_doc(&b, &pin, our_id, request, replay_class, current_fp) &&
             oc_strbuf_appends(&b, "]}\n") != 0;

    spine_add_cleanup(&pin, &eng, &a);

    if (!ok) {
        oc_strbuf_destroy(&b);
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_WRITING_PIN_STORE);
        return OC_ERR_ALLOC;
    }
    if (spine_store_commit(&b, path, st) != OC_OK)
        return OC_ERR_IO;

    /* Emit the pin document. */
    fprintf(out, "{\"schema\":\"omnicheck.spine.pin/v0\",\"id\":\"%s\",\"file\":", our_id);
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_jsonw_str(&w, path);
    fprintf(out, "%s,\"saved\":true}\n", w.buf.data ? w.buf.data : "null");
    oc_jsonw_destroy(&w);
    oc_strbuf_destroy(&b);
    return OC_OK;
}

/* Replays a stored pin: loads the store, re-decides the request and compares against the pinned
 * verdict. */
oc_code oc_spine_cmd_replay(const char *file, const char *pin_id, FILE *out, int *verdict_out,
                            oc_status *st) {
    if (!pin_id || !pin_id[0]) {
        oc_status_set(st, OC_ERR_USAGE, "--id requires a pin id (see 'oc pin list')");
        return OC_ERR_USAGE;
    }
    char path[512];
    spine_store_path(file, path, sizeof(path));

    oc_arena a;
    oc_arena_init(&a);
    oc_json *store = NULL;
    oc_code rc = spine_replay_store(path, &a, st, &store);
    if (rc != OC_OK) {
        oc_arena_destroy(&a);
        return rc;
    }
    const oc_json *hit = spine_find_pin(store, pin_id);
    if (!hit) {
        oc_arena_destroy(&a);
        oc_status_set(st, OC_ERR_USAGE, "unknown pin id '%s' in '%s'", pin_id, path);
        return OC_ERR_USAGE;
    }

    spine_stored stored;
    spine_stored_read(&stored, hit);

    /* C3: schema fingerprint mismatch fails LOUD. */
    odk_spine *spine = odk_spine_create();
    if (!spine) {
        oc_arena_destroy(&a);
        oc_status_set(st, OC_ERR_INTERNAL, "spine failed to start");
        return OC_ERR_INTERNAL;
    }
    if (!spine_fp_guard(spine, stored.stored_fp, pin_id, st)) {
        oc_arena_destroy(&a);
        return OC_ERR_USAGE;
    }

    if (strcmp(stored.stored_class, "foreign") == 0)
        return spine_replay_foreign_path(spine, out, pin_id, verdict_out, &a);

    /* Re-derive with the current kernel. */
    char *decision = NULL;
    double confidence = 0.0;
    char *result_json = NULL;
    rc = spine_replay_evaluate(stored.request_json, &decision, &confidence, &result_json, st);
    odk_spine_free(spine);
    if (rc != OC_OK) {
        oc_arena_destroy(&a);
        return rc;
    }

    const char *verdict =
        spine_verdict(stored.stored_decision, decision, stored.stored_conf, confidence);
    spine_replay_finish(out, pin_id, verdict, stored.stored_decision, stored.stored_conf, decision,
                        confidence, result_json, verdict_out);
    oc_arena_destroy(&a);
    return OC_OK;
}

/* ---------------------------------------------------------------------
 * SPRINT-28: spine-gated suppression. Every silence carries a receipt
 * that replays: `oc suppress add` pins a score receipt through the REAL
 * spine (the request embeds the finding's exact message text), and
 * `oc check --spine-gate` re-derives every matched receipt under the
 * running kernel before it benefits from the opt-in exit-code policy.
 * Findings stay in the report -- suppression is an annotation, never a
 * deletion.
 * --------------------------------------------------------------------- */

/* (SPRINT-28) Composes the receipt request: a score primitive that pins
 * the exact finding message against the fixed "dismiss" instruction --
 * the decision is a deterministic number the store can replay forever. */
static oc_code spine_suppress_request(oc_strbuf *b, const char *message, oc_status *st) {
    if (oc_strbuf_appends(b, "{\"primitive\":\"score\","
                             "\"instruction\":\"dismiss\",\"options\":[") == 0) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory composing the receipt request");
        return OC_ERR_ALLOC;
    }
    oc_strbuf_append_json_string(b, message);
    if (oc_strbuf_appends(b, "]}") == 0) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory composing the receipt request");
        return OC_ERR_ALLOC;
    }
    return OC_OK;
}

/* (SPRINT-28) The suppress pin document: the standard decision-pin
 * fields, then the dismissal triple (kind, fingerprint, reason). The
 * store rewrite copies unknown fields verbatim, so the appended fields
 * survive every later append. Returns 1 ok, 0 OOM. */
static int spine_suppress_pin_doc(oc_strbuf *b, const odk_spine_decision_pin *pin,
                                  const char *our_id, const char *request, const char *current_fp,
                                  const char *fingerprint, const char *reason) {
    int ok = spine_pin_doc(b, pin, our_id, request, "exact", current_fp);
    if (!ok)
        return 0;
    /* spine_pin_doc closed the object with one trailing '}'; reopen the
     * object by trimming exactly that brace (the receipt fields append
     * inside it, the caller's close finishes the array + document). */
    if (b->len == 0 || b->data[b->len - 1] != '}')
        return 0;
    b->len--;
    spine_field(b, "kind", "dismiss", &ok);
    spine_field(b, "fingerprint", fingerprint, &ok);
    spine_field(b, "reason", reason, &ok);
    if (ok && oc_strbuf_appends(b, "}\n") == 0)
        ok = 0;
    return ok;
}

/* (SPRINT-28) The suppress argument gate (one helper keeps the command
 * body inside the complexity gate; the message is byte-stable). */
static oc_code spine_suppress_args_gate(const char *report_path, const char *fingerprint,
                                        const char *reason, oc_status *st) {
    if (!report_path || !report_path[0] || !fingerprint || !fingerprint[0] || !reason ||
        !reason[0]) {
        oc_status_set(st, OC_ERR_USAGE,
                      "suppress add requires --report REPORT.json --fingerprint FP --reason TEXT");
        return OC_ERR_USAGE;
    }
    return OC_OK;
}

/* (SPRINT-28) The receipt document: schema, id, store path, fingerprint
 * and the saved flag (the JSON writer's null-guard discipline). */
static void spine_suppress_emit(FILE *out, const char *our_id, const char *path,
                                const char *fingerprint) {
    fprintf(out, "{\"schema\":\"omnicheck.spine.suppress/v0\",\"id\":\"%s\",\"file\":", our_id);
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_jsonw_str(&w, path);
    fprintf(out, "%s,\"fingerprint\":", w.buf.data ? w.buf.data : "null");
    oc_jsonw_destroy(&w);
    oc_jsonw_init(&w);
    oc_jsonw_str(&w, fingerprint);
    fprintf(out, "%s,\"saved\":true}\n", w.buf.data ? w.buf.data : "null");
    oc_jsonw_destroy(&w);
}

/* (SPRINT-28) Composes the receipt request: resolves the finding from
 * the report (fail loud on an unknown fingerprint) and builds the score
 * request that pins the exact message text. *req owns the bytes. */
static oc_code spine_suppress_compose(const char *report_path, const char *fingerprint,
                                      oc_strbuf *req, oc_status *st) {
    oc_arena a;
    oc_arena_init(&a);
    const char *message = NULL;
    oc_code rc = oc_report_resolve_finding(&a, report_path, fingerprint, &message,
                                           "(fail loud: a receipt for an unknown finding would "
                                           "silence nothing and poison the store)",
                                           st);
    if (rc == OC_OK)
        rc = spine_suppress_request(req, message, st);
    oc_arena_destroy(&a);
    return rc;
}

/* Pins one dismissal receipt: composes the request, evaluates the score
 * receipt through the real spine, appends the pin and prints the
 * receipt. */
oc_code oc_spine_cmd_suppress_add(const char *file, const char *report_path,
                                  const char *fingerprint, const char *reason, FILE *out,
                                  oc_status *st) {
    oc_code arc = spine_suppress_args_gate(report_path, fingerprint, reason, st);
    if (arc != OC_OK)
        return arc;
    oc_strbuf req;
    oc_strbuf_init(&req);
    oc_code rc = spine_suppress_compose(report_path, fingerprint, &req, st);
    if (rc != OC_OK) {
        oc_strbuf_destroy(&req);
        return rc;
    }
    char path[512];
    spine_store_path(file, path, sizeof(path));
    spine_engine eng;
    if (spine_add_start(&eng, st) != OC_OK) {
        oc_strbuf_destroy(&req);
        return OC_ERR_INTERNAL;
    }
    odk_spine_decision_pin pin;
    if (spine_add_pin(&eng, req.data, "exact", &pin, st) != ODK_SPINE_OK) {
        oc_strbuf_destroy(&req);
        return OC_ERR_USAGE;
    }
    oc_arena sa;
    oc_arena_init(&sa);
    oc_json *store = NULL;
    size_t n_pins = 0;
    rc = spine_store_ready(path, &sa, st, &store, &n_pins);
    if (rc != OC_OK) {
        spine_add_cleanup(&pin, &eng, &sa);
        oc_strbuf_destroy(&req);
        return rc;
    }
    char our_id[32];
    snprintf(our_id, sizeof(our_id), "p%06zu", n_pins + 1);
    const char *current_fp = odk_spine_schema_fingerprint(eng.spine);
    oc_strbuf b;
    oc_strbuf_init(&b);
    int ok = spine_rewrite_head(&b, store, n_pins) &&
             spine_suppress_pin_doc(&b, &pin, our_id, req.data, current_fp, fingerprint, reason) &&
             oc_strbuf_appends(&b, "]}\n") != 0;
    spine_add_cleanup(&pin, &eng, &sa);
    oc_strbuf_destroy(&req);
    if (!ok) {
        oc_strbuf_destroy(&b);
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_WRITING_PIN_STORE);
        return OC_ERR_ALLOC;
    }
    rc = spine_store_commit(&b, path, st);
    if (rc != OC_OK)
        return rc;
    spine_suppress_emit(out, our_id, path, fingerprint);
    oc_strbuf_destroy(&b);
    return OC_OK;
}

/* (SPRINT-28) The store content hash for the gate outcome provenance
 * (the brain's file_sha256 shape; an empty hash on any read failure --
 * the outcome then carries "" and the reason explains the state). */
static int spine_file_sha256(const char *path, char *hex /* 65 bytes */) {
    char *data = NULL;
    size_t len = 0;
    oc_status hst;
    oc_status_clear(&hst);
    if (oc_read_file(path, &data, &len, &hst) != OC_OK)
        return 0;
    oc_sha256_hex((const unsigned char *)data, len, hex);
    free(data);
    return 1;
}

/* (SPRINT-28) The fail-open skip for the gate: records the named reason
 * and reports success (the scan continues without suppression). */
static oc_code spine_gate_skip(oc_spine_outcome *out, const char *reason) {
    snprintf(out->reason, sizeof(out->reason), "%s", reason);
    return OC_OK;
}

/* (SPRINT-28) Replays ONE stored dismissal receipt with the shared
 * engine (verdict string; NULL on a loud evaluation failure -- the
 * caller counts it refused). */
static const char *spine_gate_replay(spine_engine *eng, const spine_stored *stored,
                                     char *decision_buf, size_t decision_cap, double *conf_out) {
    (void)eng;
    char *decision = NULL;
    double confidence = 0.0;
    char *result_json = NULL;
    oc_status est;
    oc_status_clear(&est);
    if (spine_replay_evaluate(stored->request_json, &decision, &confidence, &result_json, &est) !=
        OC_OK) {
        free(decision);
        free(result_json);
        return NULL;
    }
    free(result_json);
    const char *verdict =
        spine_verdict(stored->stored_decision, decision, stored->stored_conf, confidence);
    snprintf(decision_buf, decision_cap, "%s", decision ? decision : "");
    if (conf_out)
        *conf_out = confidence;
    free(decision);
    return verdict;
}

/* (SPRINT-28) Annotates every finding whose fingerprint matches a
 * dismiss pin: the receipt replays and only exact/semantic/foreign
 * verifies. One engine for the whole store (the kernel start is the
 * expensive part). */
static oc_code spine_gate_annotate(spine_engine *eng, oc_arena *a, const oc_json *store,
                                   oc_finding_vec *v, oc_spine_outcome *out, oc_status *st) {
    const oc_json *pins = oc_json_get(store, "pins");
    size_t n_pins = (pins && pins->type == OC_JSON_ARR) ? pins->n_items : 0;
    for (size_t i = 0; i < n_pins; i++) {
        const oc_json *p = pins->items[i];
        const char *kind = oc_json_as_str(oc_json_get(p, "kind"), NULL);
        if (!kind || strcmp(kind, "dismiss") != 0)
            continue;
        out->pins++;
        const char *fp = oc_json_as_str(oc_json_get(p, "fingerprint"), NULL);
        const char *reason = oc_json_as_str(oc_json_get(p, "reason"), "");
        if (!fp)
            continue;
        spine_stored stored;
        spine_stored_read(&stored, p);
        char decision_buf[128];
        const char *verdict =
            spine_gate_replay(eng, &stored, decision_buf, sizeof(decision_buf), NULL);
        int verified = verdict && strcmp(verdict, "mismatch") != 0;
        if (!verified)
            out->refused++;
        else
            out->verified++;
        size_t matched = 0;
        for (size_t k = 0; k < v->n; k++) {
            if (strcmp(v->items[k].fingerprint, fp) != 0)
                continue;
            oc_finding *f = &v->items[k];
            f->suppressed = 1;
            f->suppression_verified = verified;
            snprintf(f->suppression_pin, sizeof(f->suppression_pin), "%s",
                     oc_json_as_str(oc_json_get(p, "id"), "?"));
            snprintf(f->suppression_reason, sizeof(f->suppression_reason), "%s", reason);
            out->suppressed++;
            matched++;
        }
        if (matched == 0)
            out->orphaned++; /* the finding resolved; the receipt lingers */
    }
    (void)a;
    (void)st;
    return OC_OK;
}

/* The spine gate: consults the dismiss pins and annotates (fail-open;
 * the explicit `oc gate` command is the loud verifier). */
oc_code oc_spine_gate_apply(const char *file, oc_finding_vec *v, oc_spine_outcome *out,
                            oc_status *st) {
    memset(out, 0, sizeof(*out));
    out->requested = 1;
    spine_store_path(file, out->file, sizeof(out->file));
    if (!spine_file_exists(out->file))
        return spine_gate_skip(out, "no spine store yet (pin dismissals with 'oc suppress add')");
    oc_arena a;
    oc_arena_init(&a);
    oc_status pst;
    oc_status_clear(&pst);
    char *data = NULL;
    size_t len = 0;
    oc_code rc = oc_read_file(out->file, &data, &len, &pst);
    oc_json *store = (rc == OC_OK) ? oc_json_parse(&a, data, len, &pst) : NULL;
    free(data);
    spine_file_sha256(out->file, out->sha256);
    if (!store || store->type != OC_JSON_OBJ) {
        oc_arena_destroy(&a);
        return spine_gate_skip(out, "spine store corrupt or unreadable; nothing suppressed");
    }
    spine_engine eng;
    if (spine_add_start(&eng, st) != OC_OK) {
        oc_arena_destroy(&a);
        return spine_gate_skip(out, "kernel failed to start; receipts not verifiable");
    }
    rc = spine_gate_annotate(&eng, &a, store, v, out, st);
    spine_engine_free(&eng);
    oc_arena_destroy(&a);
    if (rc != OC_OK)
        return rc;
    out->applied = 1;
    snprintf(out->reason, sizeof(out->reason), "ok");
    return OC_OK;
}

/* (SPRINT-28) The verify walk: replays EVERY pin (all kinds) under one
 * engine and counts the REPLAY.md verdict classes. cb (nullable) sees
 * each verdict -- the W5 document emitter appends per-pin rows. */
/* Loads and gates the verify store (absent = usage, corrupt = parse
 * loud); the arena returns the parsed document. */
static oc_code spine_verify_load(const char *path, oc_arena *a, oc_json **store, char *sha,
                                 oc_status *st) {
    if (!spine_file_exists(path)) {
        oc_status_set(st, OC_ERR_USAGE, "no pin store at '%s' (pin a decision first)", path);
        return OC_ERR_USAGE;
    }
    if (!spine_file_sha256(path, sha)) {
        oc_status_set(st, OC_ERR_IO, "failed to hash the pin store '%s'", path);
        return OC_ERR_IO;
    }
    oc_status pst;
    oc_status_clear(&pst);
    char *data = NULL;
    size_t len = 0;
    oc_code rc = oc_read_file(path, &data, &len, &pst);
    *store = (rc == OC_OK) ? oc_json_parse(a, data, len, &pst) : NULL;
    free(data);
    if (!*store || (*store)->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_PARSE,
                      "pin store '%s' is corrupt or foreign; verify refused (fail loud)", path);
        return OC_ERR_PARSE;
    }
    return OC_OK;
}

/* The verify walk: one engine, every pin replayed, the verdict classes
 * counted; cb (nullable) sees each per-pin verdict. */
static oc_code spine_verify_walk(const char *path, oc_spine_verify *out,
                                 void (*cb)(void *user, const char *id, const char *verdict),
                                 void *user, oc_status *st) {
    memset(out, 0, sizeof(*out));
    snprintf(out->file, sizeof(out->file), "%s", path);
    oc_arena a;
    oc_arena_init(&a);
    oc_json *store = NULL;
    oc_code rc = spine_verify_load(path, &a, &store, out->sha256, st);
    if (rc != OC_OK) {
        oc_arena_destroy(&a);
        return rc;
    }
    const oc_json *pins = oc_json_get(store, "pins");
    size_t n = (pins && pins->type == OC_JSON_ARR) ? pins->n_items : 0;
    spine_engine eng;
    oc_code erc = spine_add_start(&eng, st);
    if (erc != OC_OK) {
        oc_arena_destroy(&a);
        return OC_ERR_INTERNAL;
    }
    for (size_t i = 0; i < n; i++) {
        const oc_json *p = pins->items[i];
        const char *id = oc_json_as_str(oc_json_get(p, "id"), "?");
        spine_stored stored;
        spine_stored_read(&stored, p);
        out->total++;
        if (strcmp(stored.stored_class, "foreign") == 0) {
            out->foreign++;
            if (cb)
                cb(user, id, "foreign");
            continue;
        }
        char decision_buf[128];
        const char *verdict =
            spine_gate_replay(&eng, &stored, decision_buf, sizeof(decision_buf), NULL);
        if (!verdict)
            verdict = "mismatch";
        if (strcmp(verdict, "exact") == 0)
            out->exact++;
        else if (strcmp(verdict, "semantic") == 0)
            out->semantic++;
        else
            out->mismatch++;
        if (cb)
            cb(user, id, verdict);
    }
    spine_engine_free(&eng);
    oc_arena_destroy(&a);
    return OC_OK;
}

/* The verify-all command core: replays every pin of the store and
 * fills the aggregate verdict counts (data only; the W5 document
 * emitter wraps the same walk). */
oc_code oc_spine_verify_all(const char *file, oc_spine_verify *out, oc_status *st) {
    char path[512];
    spine_store_path(file, path, sizeof(path));
    return spine_verify_walk(path, out, NULL, NULL, st);
}

/* (SPRINT-28 U6) The replay-all callback: one per-pin row in a strbuf. */
static void spine_replayall_cb(void *user, const char *id, const char *verdict) {
    oc_strbuf *b = (oc_strbuf *)user;
    char row[128];
    snprintf(row, sizeof(row), "{\"id\":\"%s\",\"verdict\":\"%s\"}", id, verdict);
    if (b->len > 0)
        oc_strbuf_appends(b, ",");
    oc_strbuf_appends(b, row);
}

/* Replays every pin and emits the aggregate document (the upgrade
 * non-betrayal gate). */
oc_code oc_spine_cmd_replay_all(const char *file, FILE *out, int *verdict_out, oc_status *st) {
    char path[512];
    spine_store_path(file, path, sizeof(path));
    oc_spine_verify verify;
    oc_strbuf pins;
    oc_strbuf_init(&pins);
    oc_code rc = spine_verify_walk(path, &verify, spine_replayall_cb, &pins, st);
    if (rc != OC_OK) {
        oc_strbuf_destroy(&pins);
        return rc;
    }
    int pass = (verify.mismatch == 0);
    if (verdict_out)
        *verdict_out = pass ? 0 : 1;
    fprintf(out, "{\"schema\":\"omnicheck.spine.replayall/v0\",\"file\":");
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_jsonw_str(&w, path);
    fprintf(out, "%s,\"sha256\":", w.buf.data ? w.buf.data : "null");
    oc_jsonw_destroy(&w);
    oc_jsonw_init(&w);
    oc_jsonw_str(&w, verify.sha256);
    fprintf(out,
            "%s,\"total\":%zu,\"exact\":%zu,\"semantic\":%zu,\"foreign\":%zu,"
            "\"mismatch\":%zu,\"pass\":%s,\"pins\":[",
            w.buf.data ? w.buf.data : "null", verify.total, verify.exact, verify.semantic,
            verify.foreign, verify.mismatch, pass ? "true" : "false");
    oc_jsonw_destroy(&w);
    if (pins.data)
        fwrite(pins.data, 1, pins.len, out);
    fprintf(out, "]}\n");
    oc_strbuf_destroy(&pins);
    return OC_OK;
}

#endif /* OC_EMBED_OMNIDECIDE */

/* Lists the replay pins of the store (an empty pins array when the store does not exist yet). */
oc_code oc_spine_cmd_list(const char *file, FILE *out, oc_status *st) {
    char path[512];
    spine_file_path(path, sizeof(path));
    if (file && file[0])
        snprintf(path, sizeof(path), "%s", file);
    oc_arena a;
    oc_arena_init(&a);
    oc_json *store = spine_load_store(path, &a, st);
    if (!store) {
        if (!spine_file_exists(path)) {
            fprintf(out, "{\"schema\":\"omnicheck.spine.list/v0\",\"file\":");
            oc_jsonw w;
            oc_jsonw_init(&w);
            oc_jsonw_str(&w, path);
            fprintf(out, "%s,\"pins\":[]}\n", w.buf.data ? w.buf.data : "null");
            oc_jsonw_destroy(&w);
            oc_arena_destroy(&a);
            return OC_OK;
        }
        oc_arena_destroy(&a);
        return st->code ? st->code : OC_ERR_PARSE;
    }
    const oc_json *pins = oc_json_get(store, "pins");
    fprintf(out, "{\"schema\":\"omnicheck.spine.list/v0\",\"file\":");
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_jsonw_str(&w, path);
    fprintf(out, "%s,\"pins\":[", w.buf.data ? w.buf.data : "null");
    oc_jsonw_destroy(&w);
    if (pins && pins->type == OC_JSON_ARR) {
        for (size_t i = 0; i < pins->n_items; i++) {
            const oc_json *p = pins->items[i];
            const char *id = oc_json_as_str(oc_json_get(p, "id"), "?");
            const char *dec = oc_json_as_str(oc_json_get(p, "decision"), "");
            const char *cls = oc_json_as_str(oc_json_get(p, "replay_class"), "?");
            fprintf(out, "%s{\"id\":\"%s\",\"decision\":", i > 0 ? "," : "", id);
            oc_jsonw_init(&w);
            oc_jsonw_str(&w, dec);
            fprintf(out, "%s,\"replay_class\":\"%s\"}", w.buf.data ? w.buf.data : "null", cls);
            oc_jsonw_destroy(&w);
        }
    }
    fprintf(out, "]}\n");
    oc_arena_destroy(&a);
    return OC_OK;
}
