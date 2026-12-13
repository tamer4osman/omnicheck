#include "oc/occonfig.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "oc/arena.h"
#include "oc/common.h"
#include "oc/json.h"

/* The pinned preset policies (SPRINT-29 spec): strict tightens every
 * budget, balanced makes the registry defaults explicit, legacy records
 * the engine's own dogfood gate policies. Order in the table is the
 * order in the written document (deterministic by construction). */
static const struct oc_projconf_preset_entry {
    const char *preset;
    const char *key;
    const char *val;
} PRESETS[] = {
    {"strict", "OC001.max_lines", "30"},
    {"strict", "OC022.max_depth", "3"},
    {"strict", "OC023.max_params", "4"},
    {"strict", "OC024.max_complexity", "10"},
    {"balanced", "OC001.max_lines", "80"},
    {"balanced", "OC022.max_depth", "4"},
    {"balanced", "OC023.max_params", "5"},
    {"balanced", "OC024.max_complexity", "15"},
    {"legacy", "OC023.max_params", "9"},
    {"legacy", "OC022.max_depth", "6"},
    {"legacy", "OC024.max_complexity", "32"},
};

/* Frees the policy arrays; safe on an unloaded projconf. */
void oc_projconf_destroy(oc_projconf *pc) {
    oc_config_destroy(&pc->policy);
    memset(pc, 0, sizeof(*pc));
}

/* Reads a bounded file into a malloc'd buffer (NUL-terminated); NULL on
 * any error (the caller reports the loud message with the path). */
static char *projconf_read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0 || sz > OC_PROJECT_CONFIG_MAX_BYTES) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = '\0';
    *len = n;
    return buf;
}

/* Head-preserving bounded copy (the snprintf("%s") truncation semantics,
 * written as a loop so the compiler can see the bound: dest keeps the
 * first cap-1 bytes of src). */
static void projconf_copy(char *dest, size_t cap, const char *src) {
    size_t i = 0;
    for (; src[i] != '\0' && i + 1 < cap; i++)
        dest[i] = src[i];
    dest[i] = '\0';
}

/* Resolves `value` against `dir` when relative (absolute values pass
 * through); bounded copy into dest. */
static void projconf_resolve_path(char *dest, size_t cap, const char *dir, const char *value) {
    if (value[0] == '/') {
        snprintf(dest, cap, "%s", value);
        return;
    }
    /* dir + '/' + value joined by hand: the fixed-size path fields make
     * truncation a documented possibility, and the loop keeps the head
     * exactly as snprintf would (and stays warning-clean under -Werror). */
    size_t n = 0;
    for (; dir[n] != '\0' && n + 1 < cap; n++)
        dest[n] = dir[n];
    if (n + 1 < cap)
        dest[n++] = '/';
    for (size_t i = 0; value[i] != '\0' && n + 1 < cap; i++)
        dest[n++] = value[i];
    dest[n] = '\0';
}

/* The deterministic upward walk: from start_dir to the filesystem root,
 * the first .omnicheck.json wins. Writes the winning path into found
 * (empty when no file exists anywhere). */
static void projconf_walk_up(const char *start_dir, char *found, size_t cap) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", start_dir);
    found[0] = '\0';
    for (;;) {
        char candidate[1024];
        snprintf(candidate, sizeof(candidate), "%s/%s", dir, OC_PROJECT_CONFIG_NAME);
        struct stat sb;
        if (stat(candidate, &sb) == 0 && S_ISREG(sb.st_mode)) {
            projconf_copy(found, cap, candidate);
            return;
        }
        /* walk one directory up; the filesystem root stops the walk */
        if (strlen(dir) <= 1)
            return;
        char *slash = strrchr(dir, '/');
        if (!slash || slash == dir) {
            snprintf(dir, sizeof(dir), "/");
            continue;
        }
        *slash = '\0';
    }
}

/* The policy object: every entry must be a string under 64 bytes (the
 * --config value budget); entries load in document order. */
static oc_code projconf_apply_policy(oc_projconf *out, const char *found, const oc_json *val,
                                     oc_status *st) {
    if (val->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE, "config '%s': policy must be an object", found);
        return OC_ERR_USAGE;
    }
    for (size_t k = 0; k < val->n_fields; k++) {
        const char *pkey = val->keys[k];
        const oc_json *pval = val->vals[k];
        if (pval->type != OC_JSON_STR || strlen(pkey) >= 64 || strlen(pval->str) >= 64) {
            oc_status_set(st, OC_ERR_USAGE,
                          "config '%s': policy['%s'] must be a string under 64 bytes", found,
                          pkey);
            return OC_ERR_USAGE;
        }
        if (!oc_config_set(&out->policy, pkey, pval->str)) {
            oc_status_set(st, OC_ERR_IO, "config '%s': out of memory", found);
            return OC_ERR_IO;
        }
    }
    return OC_OK;
}

/* One scalar field of the config object: packs_dir, fail_on, preset
 * (informational). Returns 1 when the field was handled, 0 when the
 * caller owns it; a wrong-shaped value refuses loud (OC_ERR_USAGE). */
static int projconf_apply_scalar(oc_projconf *out, const char *found, const char *key,
                                 const oc_json *val, oc_status *st, oc_code *rc) {
    if (strcmp(key, "packs_dir") == 0) {
        if (val->type != OC_JSON_STR || !val->str[0]) {
            oc_status_set(st, OC_ERR_USAGE, "config '%s': packs_dir must be a non-empty string",
                          found);
            *rc = OC_ERR_USAGE;
            return 1;
        }
        /* resolve against the directory the FILE lives in */
        char file_dir[512];
        snprintf(file_dir, sizeof(file_dir), "%s", found);
        char *slash = strrchr(file_dir, '/');
        if (slash)
            *slash = '\0';
        else
            snprintf(file_dir, sizeof(file_dir), "/");
        projconf_resolve_path(out->packs_dir, sizeof(out->packs_dir), file_dir, val->str);
        return 1;
    }
    if (strcmp(key, "fail_on") == 0) {
        if (val->type != OC_JSON_STR ||
            (strcmp(val->str, "info") != 0 && strcmp(val->str, "warn") != 0 &&
             strcmp(val->str, "error") != 0)) {
            oc_status_set(st, OC_ERR_USAGE, "config '%s': fail_on must be info|warn|error", found);
            *rc = OC_ERR_USAGE;
            return 1;
        }
        snprintf(out->fail_on, sizeof(out->fail_on), "%s", val->str);
        return 1;
    }
    if (strcmp(key, "preset") == 0) {
        /* informational (what `oc init` wrote); must be a string */
        if (val->type != OC_JSON_STR || !val->str[0]) {
            oc_status_set(st, OC_ERR_USAGE, "config '%s': preset must be a non-empty string",
                          found);
            *rc = OC_ERR_USAGE;
            return 1;
        }
        return 1;
    }
    return 0;
}

/* Validates one config document (already parsed) into `out`; the
 * schema must match exactly, unknown keys refuse loud. */
static oc_code projconf_parse_fields(oc_projconf *out, const char *found, const oc_json *root,
                                     oc_status *st) {
    for (size_t i = 0; i < root->n_fields; i++) {
        const char *key = root->keys[i];
        const oc_json *val = root->vals[i];
        if (strcmp(key, "schema") == 0)
            continue;
        oc_code rc = OC_OK;
        if (projconf_apply_scalar(out, found, key, val, st, &rc) == 1) {
            if (rc != OC_OK)
                return rc;
            continue;
        }
        if (strcmp(key, "policy") == 0) {
            rc = projconf_apply_policy(out, found, val, st);
            if (rc != OC_OK)
                return rc;
            continue;
        }
        oc_status_set(st, OC_ERR_USAGE, "config '%s': unknown key \"%s\"", found, key);
        return OC_ERR_USAGE;
    }
    return OC_OK;
}

/* Discover .omnicheck.json from start_dir upward (the first file wins;
 * no file anywhere is NOT an error -- loaded stays 0). A found file
 * that fails validation is loud. */
oc_code oc_projconf_discover(const char *start_dir, oc_projconf *out, oc_status *st) {
    char found[512];
    projconf_walk_up(start_dir, found, sizeof(found));
    if (!found[0])
        return OC_OK;

    memset(out, 0, sizeof(*out));
    out->loaded = 1;
    snprintf(out->path, sizeof(out->path), "%s", found);

    size_t len = 0;
    char *text = projconf_read_file(found, &len);
    if (!text) {
        oc_status_set(st, OC_ERR_IO, "config '%s' could not be read (or exceeds %d bytes)",
                      found, OC_PROJECT_CONFIG_MAX_BYTES);
        return OC_ERR_IO;
    }
    oc_arena a;
    oc_arena_init(&a);
    oc_code rc = OC_OK;
    oc_json *root = oc_json_parse(&a, text, len, st);
    if (!root || root->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE, "config '%s' is not a valid JSON object", found);
        rc = OC_ERR_USAGE;
        goto out;
    }
    const oc_json *schema = oc_json_get(root, "schema");
    if (!schema || schema->type != OC_JSON_STR ||
        strcmp(schema->str, OC_PROJECT_CONFIG_SCHEMA) != 0) {
        oc_status_set(st, OC_ERR_USAGE, "config '%s' must declare schema \"%s\"", found,
                      OC_PROJECT_CONFIG_SCHEMA);
        rc = OC_ERR_USAGE;
        goto out;
    }
    rc = projconf_parse_fields(out, found, root, st);
out:
    oc_arena_destroy(&a);
    free(text);
    return rc;
}

/* `oc init`: write the starter config for the preset to out_path
 * (refuses to overwrite an existing file unless force; the written
 * bytes are pinned per preset, in PRESETS order). */
oc_code oc_projconf_write_preset(const char *preset, int force, const char *out_path,
                                 FILE *out, oc_status *st) {
    struct stat sb;
    if (stat(out_path, &sb) == 0 && !force) {
        oc_status_set(st, OC_ERR_USAGE, "%s already exists (use --force to overwrite)",
                      out_path);
        return OC_ERR_USAGE;
    }
    /* the preset name is validated here (the CLI passes it through) */
    size_t n_entries = 0;
    for (size_t i = 0; i < sizeof(PRESETS) / sizeof(PRESETS[0]); i++) {
        if (strcmp(PRESETS[i].preset, preset) == 0)
            n_entries++;
    }
    if (n_entries == 0) {
        oc_status_set(st, OC_ERR_USAGE, "unknown preset '%s' (strict|balanced|legacy)", preset);
        return OC_ERR_USAGE;
    }
    FILE *f = fopen(out_path, "wb");
    if (!f) {
        oc_status_set(st, OC_ERR_IO, "cannot write '%s'", out_path);
        return OC_ERR_IO;
    }
    fprintf(f, "{\"schema\":\"%s\",\"preset\":\"%s\",\"policy\":{",
            OC_PROJECT_CONFIG_SCHEMA, preset);
    int first = 1;
    for (size_t i = 0; i < sizeof(PRESETS) / sizeof(PRESETS[0]); i++) {
        if (strcmp(PRESETS[i].preset, preset) != 0)
            continue;
        if (!first)
            fputc(',', f);
        fprintf(f, "\"%s\":\"%s\"", PRESETS[i].key, PRESETS[i].val);
        first = 0;
    }
    fprintf(f, "}}\n");
    fclose(f);
    fprintf(out, "wrote %s (preset %s)\n", out_path, preset);
    return OC_OK;
}
