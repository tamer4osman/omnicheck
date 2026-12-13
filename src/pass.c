#include "oc/pass.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "passes/passes.h"
/* ---------------------------------------------------------------- config */

/* Initializes an empty key/value config. */
void oc_config_init(oc_config *c) {
    c->keys = NULL;
    c->vals = NULL;
    c->n = 0;
    c->cap = 0;
}

/* Sets or overwrites one config key (values capped at 64 chars); 0 on allocation failure. */
int oc_config_set(oc_config *c, const char *key, const char *val) {
    for (size_t i = 0; i < c->n; i++) {
        if (strcmp(c->keys[i], key) == 0) {
            snprintf(c->vals[i], sizeof(c->vals[0]), "%s", val);
            return 1;
        }
    }
    if (c->n == c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 8;
        char (*nk)[64] = (char (*)[64])realloc(c->keys, cap * sizeof(*nk));
        if (!nk)
            return 0;
        c->keys = nk; /* commit keys growth; oversized buffer stays safe */
        char (*nv)[64] = (char (*)[64])realloc(c->vals, cap * sizeof(*nv));
        if (!nv)
            return 0; /* vals realloc failed: original buffer still valid */
        c->vals = nv;
        c->cap = cap;
    }
    snprintf(c->keys[c->n], sizeof(c->keys[0]), "%s", key);
    snprintf(c->vals[c->n], sizeof(c->vals[0]), "%s", val);
    c->n++;
    return 1;
}

/* Reads a config key as an integer (the strict full-string parse), or the fallback when absent,
 * malformed or NULL. */
long long oc_config_get_int(const oc_config *c, const char *key, long long fallback) {
    /* NULL config is legal (library seam: "no options" = all defaults);
     * found by the WBS 5.1 fuzz harness -- oc_scan_run accepts
     * opt.cfg == NULL and the dup index read through it unguarded. */
    if (!c)
        return fallback;
    for (size_t i = 0; i < c->n; i++) {
        if (strcmp(c->keys[i], key) == 0) {
            char *end = NULL;
            long long v = strtoll(c->vals[i], &end, 10);
            if (end && *end == '\0' && end != c->vals[i])
                return v;
            return fallback;
        }
    }
    return fallback;
}

/* Frees the config's key and value arrays. */
void oc_config_destroy(oc_config *c) {
    free(c->keys);
    free(c->vals);
    c->keys = NULL;
    c->vals = NULL;
    c->n = 0;
    c->cap = 0;
}

/* ------------------------------------------------------------- registry */

static const oc_pass *const BUILTIN_PASSES[] = {
    &oc_pass_long_function,
    &oc_pass_todo_comment,
    &oc_pass_import_cycle,
    &oc_pass_complexity,
    &oc_pass_unused_export,
    &oc_pass_unreferenced_module,
    &oc_pass_crap_hotspot,
    &oc_pass_duplicate_code,
    &oc_pass_dep_vuln,
    &oc_pass_licence,
    &oc_pass_secret,
    /* SPRINT-27: OC012-OC024 (the deterministic thirteen). */
    &oc_pass_dep_unused,
    &oc_pass_dep_missing,
    &oc_pass_unreachable_stmt,
    &oc_pass_self_reference,
    &oc_pass_duplicate_condition,
    &oc_pass_unparen_assign_cond,
    &oc_pass_insecure_api,
    &oc_pass_commented_out_code,
    &oc_pass_stale_doc_param,
    &oc_pass_missing_doc_export,
    &oc_pass_deep_nesting,
    &oc_pass_long_param_list,
    &oc_pass_cognitive_complexity,
    /* SPRINT-30: OC025-OC036 (the comparison tier first). */
    &oc_pass_identical_operands,
    &oc_pass_bool_ternary,
    &oc_pass_literal_condition,
    &oc_pass_bool_compare,
    &oc_pass_float_equality,
    /* SPRINT-30 W3: the structure tier. */
    &oc_pass_empty_block,
    &oc_pass_identical_branches,
    &oc_pass_switch_default,
    /* SPRINT-30 W4: the scope and file tier. */
    &oc_pass_unused_local,
    &oc_pass_shadowed_local,
    &oc_pass_duplicate_import,
    &oc_pass_duplicate_string,
    /* SPRINT-31 W2: the proven-state tier. */
    &oc_pass_proven_null,
    &oc_pass_dead_store,
    /* SPRINT-31 W3: the structure facts. */
    &oc_pass_switch_fallthrough,
    &oc_pass_assign_in_arg,
    /* SPRINT-32 W2: the naming tier. */
    &oc_pass_ident_convention,
};

/* The built-in pass with the given stable id, or NULL. */
const oc_pass *oc_pass_lookup(const char *id) {
    for (size_t i = 0; i < sizeof(BUILTIN_PASSES) / sizeof(BUILTIN_PASSES[0]); i++) {
        if (strcmp(BUILTIN_PASSES[i]->id, id) == 0)
            return BUILTIN_PASSES[i];
    }
    return NULL;
}

/* The built-in pass registry (order-stable); n receives the count. */
const oc_pass *const *oc_pass_all(size_t *n) {
    *n = sizeof(BUILTIN_PASSES) / sizeof(BUILTIN_PASSES[0]);
    return BUILTIN_PASSES;
}

/* SPRINT-31 W1: the budget table -- every rule's real config keys,
 * adjacent to the registry it mirrors (a new rule edits both, one
 * file). The consumers are the oc_config_get_int call sites; a key
 * here that no pass reads is as wrong as a key a pass reads but this
 * table lacks -- the unit test walks the table against the source
 * grep discipline, and the validator refuses anything outside it. */
static const struct oc_budget_entry {
    const char *id;
    const char *keys[8];
} BUDGETS[] = {
    {"OC001", {"max_lines", NULL}},
    {"OC004", {"max_complexity", NULL}},
    {"OC007", {"max_crap", NULL}},
    {"OC008", {"min_block", "max_file_bytes", "max_groups", NULL}},
    {"OC022", {"max_depth", NULL}},
    {"OC023", {"max_params", NULL}},
    {"OC024", {"max_complexity", NULL}},
    {"OC036", {"min_count", "min_length", NULL}},
    {"OC041", {"function_shape", NULL}},
};

/* The budget entry for a rule id, or NULL when the id carries no
 * budgets (every registered rule without config keys — the common
 * shape; only the size/dup/scope families read budgets today). */
static const struct oc_budget_entry *budget_for(const char *id) {
    for (size_t b = 0; b < sizeof(BUDGETS) / sizeof(BUDGETS[0]); b++)
        if (strcmp(BUDGETS[b].id, id) == 0)
            return &BUDGETS[b];
    return NULL;
}

/* 1 when `suffix` is one of the entry's budget keys. */
static int budget_has(const struct oc_budget_entry *e, const char *suffix) {
    for (size_t k = 0; e->keys[k]; k++)
        if (strcmp(e->keys[k], suffix) == 0)
            return 1;
    return 0;
}

/* The rule-id portion of one budget key, split at the first '.'; 0
 * when the key cannot split into prefix.rule (the invalid shape:
 * no dot, an empty prefix, an empty rule, or a prefix no id field
 * could hold). */
static int budget_key_split(const char *key, char *id, size_t idcap) {
    const char *dot = strchr(key, '.');
    if (!dot || dot == key || !dot[1])
        return 0;
    size_t idlen = (size_t)(dot - key);
    if (idlen >= idcap)
        return 0;
    memcpy(id, key, idlen);
    id[idlen] = '\0';
    return 1;
}

/* SPRINT-31 W1: the fail-loud validator (the SPRINT-29 re-verification
 * reported OC999.x as silently accepted through --config and the
 * project-config policy object; silent acceptance of a key no rule
 * reads is a misconfiguration that pretends to be one). Every entry
 * must split at the first '.' into a REGISTERED pass id and one of
 * that pass's budget keys; the offending key is named in err. */
int oc_config_validate(const oc_config *c, char *err, size_t errcap) {
    if (err && errcap)
        err[0] = '\0';
    if (!c)
        return 0;
    for (size_t i = 0; i < c->n; i++) {
        const char *key = c->keys[i];
        char id[16];
        int ok = budget_key_split(key, id, sizeof(id));
        if (ok)
            ok = oc_pass_lookup(id) != NULL;
        const struct oc_budget_entry *e = ok ? budget_for(id) : NULL;
        if (ok)
            ok = e && budget_has(e, strchr(key, '.') + 1);
        if (!ok) {
            if (err && errcap)
                snprintf(err, errcap, "%s", key);
            return -1;
        }
    }
    return 0;
}
