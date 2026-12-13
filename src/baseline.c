#include "oc/baseline.h"

#include <stdlib.h>
#include <string.h>

#include "oc/arena.h"
#include "oc/common.h"
#include "oc/json.h"
#include "oc/sha256.h"

#include "sorted_set.h"

/* The fingerprint comparator for qsort (fixed-size arrays; strcmp on
 * the hex strings gives the deterministic lexicographic order). */
static int baseline_fp_cmp(const void *a, const void *b) {
    return memcmp(a, b, OC_FINGERPRINT_HEX_LEN + 1);
}

/* The file's own sha256 (the provenance the report meta and the gate
 * ledger carry); empty hash on any read failure (loud path handles the
 * error before this matters). */
static void baseline_file_sha256(const char *path, char *hex /* 65 bytes */) {
    hex[0] = '\0';
    FILE *f = fopen(path, "rb");
    if (!f)
        return;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return;
    }
    rewind(f);
    unsigned char *data = (unsigned char *)malloc((size_t)sz);
    if (!data) {
        fclose(f);
        return;
    }
    size_t n = fread(data, 1, (size_t)sz, f);
    fclose(f);
    oc_sha256_hex(data, n, hex);
    free(data);
}

/* The fixed-stride fingerprint comparator (the shared walk's callback). */
static int baseline_fp_elem_cmp(const void *elem, const void *key) {
    return memcmp(elem, key, OC_FINGERPRINT_HEX_LEN + 1);
}

/* Reads the bounded artifact bytes and hashes the file (the provenance
 * the report meta and the gate ledger carry); NULL text on any error
 * (the caller reports the loud message with the path). */
static char *baseline_read_file(const char *path, size_t *len, char *sha_hex /* 65 */) {
    sha_hex[0] = '\0';
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0 || sz > OC_BASELINE_MAX_BYTES) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char *text = (char *)malloc((size_t)sz + 1);
    if (!text) {
        fclose(f);
        return NULL;
    }
    size_t n = fread(text, 1, (size_t)sz, f);
    fclose(f);
    text[n] = '\0';
    *len = n;
    baseline_file_sha256(path, sha_hex);
    return text;
}

/* Validates one parsed baseline document into `b` (schema, the
 * fingerprints array, the fixed-width hex shape); loud on any refusal. */
static oc_code baseline_parse(const char *path, const char *text, size_t len, oc_baseline *b,
                              oc_status *st) {
    oc_arena a;
    oc_arena_init(&a);
    oc_code rc = OC_OK;
    oc_json *root = oc_json_parse(&a, text, len, st);
    if (!root || root->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE, "baseline '%s' is not a valid JSON object", path);
        rc = OC_ERR_USAGE;
        goto out;
    }
    const oc_json *schema = oc_json_get(root, "schema");
    if (!schema || schema->type != OC_JSON_STR || strcmp(schema->str, OC_BASELINE_SCHEMA) != 0) {
        oc_status_set(st, OC_ERR_USAGE, "baseline '%s' must declare schema \"%s\"", path,
                      OC_BASELINE_SCHEMA);
        rc = OC_ERR_USAGE;
        goto out;
    }
    const oc_json *fps = oc_json_get(root, "fingerprints");
    if (!fps || fps->type != OC_JSON_ARR) {
        oc_status_set(st, OC_ERR_USAGE, "baseline '%s' must carry a fingerprints array", path);
        rc = OC_ERR_USAGE;
        goto out;
    }
    b->n = fps->n_items;
    if (b->n > 0) {
        b->fps = (char(*)[OC_FINGERPRINT_HEX_LEN + 1]) malloc(b->n * sizeof(*b->fps));
        if (!b->fps) {
            oc_status_set(st, OC_ERR_ALLOC, "out of memory reading baseline '%s'", path);
            rc = OC_ERR_ALLOC;
            goto out;
        }
        for (size_t i = 0; i < fps->n_items; i++) {
            const oc_json *item = fps->items[i];
            if (item->type != OC_JSON_STR || strlen(item->str) != OC_FINGERPRINT_HEX_LEN) {
                oc_status_set(st, OC_ERR_USAGE,
                              "baseline '%s': fingerprint %zu is not a %d-hex string", path, i,
                              OC_FINGERPRINT_HEX_LEN);
                rc = OC_ERR_USAGE;
                goto out;
            }
            snprintf(b->fps[i], sizeof(b->fps[i]), "%s", item->str);
        }
        qsort(b->fps, b->n, sizeof(*b->fps), baseline_fp_cmp);
    }
    b->loaded = 1;
out:
    oc_arena_destroy(&a);
    return rc;
}

/* Loads + validates + sorts the baseline artifact. Missing file, corrupt
 * JSON, wrong schema, or a malformed fingerprint: loud (st set). */
oc_code oc_baseline_load(const char *path, oc_baseline *b, oc_status *st) {
    memset(b, 0, sizeof(*b));
    size_t len = 0;
    char sha[65];
    char *text = baseline_read_file(path, &len, sha);
    if (!text) {
        oc_status_set(st, OC_ERR_IO, "baseline '%s' does not exist or exceeds %d bytes", path,
                      OC_BASELINE_MAX_BYTES);
        return OC_ERR_IO;
    }
    snprintf(b->path, sizeof(b->path), "%s", path);
    snprintf(b->sha256, sizeof(b->sha256), "%s", sha);
    oc_code rc = baseline_parse(path, text, len, b, st);
    free(text);
    if (rc != OC_OK)
        oc_baseline_destroy(b);
    return rc;
}

/* Binary search over the sorted set (the shared oc_sorted_contains
 * walk with the fixed-stride fingerprint comparator). */
int oc_baseline_contains(const oc_baseline *b, const char *fp) {
    if (!b->loaded || b->n == 0)
        return 0;
    return oc_sorted_contains(b->fps, b->n, sizeof(*b->fps), baseline_fp_elem_cmp, fp);
}

/* Frees the fingerprint array; safe on an unloaded baseline. */
void oc_baseline_destroy(oc_baseline *b) {
    free(b->fps);
    memset(b, 0, sizeof(*b));
}

/* The scan-pipeline seam: load (fail-closed), annotate, count. The
 * transient fingerprint array never outlives this call; the meta
 * counters and the file hash are all the report needs. */
oc_code oc_scan_baseline_apply(const char *path, oc_finding_vec *findings, oc_scan_baseline *meta,
                               oc_status *st) {
    oc_baseline b;
    oc_code rc = oc_baseline_load(path, &b, st);
    if (rc != OC_OK) {
        memset(meta, 0, sizeof(*meta));
        meta->requested = 1;
        return rc;
    }
    memset(meta, 0, sizeof(*meta));
    meta->requested = 1;
    meta->applied = 1;
    snprintf(meta->file, sizeof(meta->file), "%s", b.path);
    snprintf(meta->sha256, sizeof(meta->sha256), "%s", b.sha256);
    meta->total = b.n;
    for (size_t i = 0; i < findings->n; i++) {
        oc_finding *f = &findings->items[i];
        if (oc_baseline_contains(&b, f->fingerprint)) {
            f->in_baseline = 1;
            meta->matched++;
        } else {
            meta->new_count++;
        }
    }
    oc_baseline_destroy(&b);
    return OC_OK;
}

/* Collects the findings' fingerprints, sorts + dedupes them, and writes
 * the pinned artifact to out_path (deterministic bytes). The summary
 * line goes to out ("wrote PATH (N fingerprints)"). */
oc_code oc_baseline_write_from_findings(const oc_finding_vec *findings, const char *out_path,
                                        FILE *out, oc_status *st) {
    size_t n = findings->n;
    char(*fps)[OC_FINGERPRINT_HEX_LEN + 1] = NULL;
    if (n > 0) {
        fps = (char(*)[OC_FINGERPRINT_HEX_LEN + 1]) malloc(n * sizeof(*fps));
        if (!fps) {
            oc_status_set(st, OC_ERR_ALLOC, "out of memory collecting the baseline");
            return OC_ERR_ALLOC;
        }
        for (size_t i = 0; i < n; i++)
            snprintf(fps[i], sizeof(fps[i]), "%s", findings->items[i].fingerprint);
        qsort(fps, n, sizeof(*fps), baseline_fp_cmp);
    }
    /* the unique count over the sorted array (a fingerprint is a finding
     * identity; duplicates are deduped honestly, never double-counted) */
    size_t unique = 0;
    for (size_t i = 0; i < n; i++) {
        if (i == 0 || memcmp(fps[i], fps[i - 1], sizeof(*fps)) != 0)
            unique++;
    }
    FILE *f = fopen(out_path, "wb");
    if (!f) {
        free(fps);
        oc_status_set(st, OC_ERR_IO, "cannot write '%s'", out_path);
        return OC_ERR_IO;
    }
    fprintf(f,
            "{\"schema\":\"%s\",\"tool\":\"omnicheck\",\"version\":\"%s\","
            "\"fingerprint_count\":%zu,\"fingerprints\":[",
            OC_BASELINE_SCHEMA, OC_VERSION_STRING, unique);
    int written = 0;
    for (size_t i = 0; i < n; i++) {
        if (i > 0 && memcmp(fps[i], fps[i - 1], sizeof(*fps)) == 0)
            continue; /* duplicate: the first occurrence is already written */
        if (written)
            fputc(',', f);
        fprintf(f, "\"%s\"", fps[i]);
        written = 1;
    }
    fprintf(f, "]}\n");
    fclose(f);
    free(fps);
    fprintf(out, "wrote %s (%zu fingerprints)\n", out_path, unique);
    return OC_OK;
}
