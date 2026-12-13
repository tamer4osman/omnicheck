#include "oc/roadmap.h"

#include "oc/brain.h"
#include "oc/json.h"
#include "oc/str.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * SPRINT-28 U5 implementation. The roadmap is a fusion VIEW over an
 * existing report: every input is a pinned artifact (the report, the
 * churn snapshot) or an explicit experience store (the brain), every
 * constant is published, every tie-break is total. No wall-clock, no
 * environment reads inside the engine.
 */

#define OC_ROADMAP_MAX_ITEMS 50000u

/* One roadmap row: the report identity + the fused components. */
typedef struct roadmap_item {
    const char *fingerprint;
    const char *rule_id;
    const char *rule_name;
    const char *file;
    size_t line;
    const char *symbol;
    double fused;
    double sev;
    double churn;
    double brain;
} roadmap_item;

/* The severity component (the published constants). */
static double roadmap_sev_component(const char *severity) {
    if (strcmp(severity, "error") == 0)
        return 1.0;
    if (strcmp(severity, "warn") == 0)
        return 0.6;
    return 0.3;
}

/* The churn component over the churn snapshot (0.0 without a file). */
static double roadmap_churn_component(const char *file, const oc_json *churn_files, double cmax) {
    if (!churn_files)
        return 0.0;
    for (size_t i = 0; i < churn_files->n_items; i++) {
        const oc_json *e = churn_files->items[i];
        if (!e || e->type != OC_JSON_OBJ)
            continue;
        const char *p = oc_json_as_str(oc_json_get(e, "path"), NULL);
        if (p && strcmp(p, file) == 0) {
            double c = oc_json_as_num(oc_json_get(e, "commits"), 0.0);
            if (cmax <= 0.0)
                return 0.0;
            double v = log1p(c) / log1p(cmax);
            return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
        }
    }
    return 0.0;
}

/* The report columns: one row per finding with its fingerprint + message. */
typedef struct roadmap_rows {
    const char **fps;
    const char **messages;
    const char **severities;
    const char **rule_ids;
    const char **rule_names;
    const char **files;
    const char **symbols;
    size_t *lines;
    size_t n;
} roadmap_rows;

static void roadmap_rows_free(roadmap_rows *r) {
    free(r->fps);
    free(r->messages);
    free(r->severities);
    free(r->rule_ids);
    free(r->rule_names);
    free(r->files);
    free(r->symbols);
    free(r->lines);
}

static int roadmap_rows_alloc(roadmap_rows *r, size_t n) {
    size_t cap = n ? n : 1;
    r->fps = (const char **)calloc(cap, sizeof(*r->fps));
    r->messages = (const char **)calloc(cap, sizeof(*r->messages));
    r->severities = (const char **)calloc(cap, sizeof(*r->severities));
    r->rule_ids = (const char **)calloc(cap, sizeof(*r->rule_ids));
    r->rule_names = (const char **)calloc(cap, sizeof(*r->rule_names));
    r->files = (const char **)calloc(cap, sizeof(*r->files));
    r->symbols = (const char **)calloc(cap, sizeof(*r->symbols));
    r->lines = (size_t *)calloc(cap, sizeof(*r->lines));
    if (!r->fps || !r->messages || !r->severities || !r->rule_ids || !r->rule_names || !r->files ||
        !r->symbols || !r->lines) {
        roadmap_rows_free(r);
        return 0;
    }
    return 1;
}

/* Copies the report findings into the rows (fail loud on a missing
 * fingerprint or message -- a roadmap without identity is a guess). */
static oc_code roadmap_rows_collect(const oc_json *findings, roadmap_rows *r, oc_status *st) {
    for (size_t i = 0; i < findings->n_items; i++) {
        const oc_json *f = findings->items[i];
        if (!f || f->type != OC_JSON_OBJ)
            continue;
        const char *fp = oc_json_as_str(oc_json_get(f, "fingerprint"), NULL);
        const char *msg = oc_json_as_str(oc_json_get(f, "message"), NULL);
        const char *sev = oc_json_as_str(oc_json_get(f, "severity"), NULL);
        if (!fp || !msg || !sev) {
            oc_status_set(st, OC_ERR_PARSE,
                          "a finding lacks fingerprint/message/severity; roadmap refused");
            return OC_ERR_PARSE;
        }
        if (r->n >= OC_ROADMAP_MAX_ITEMS)
            break;
        r->fps[r->n] = fp;
        r->messages[r->n] = msg;
        r->severities[r->n] = sev;
        r->rule_ids[r->n] = oc_json_as_str(oc_json_get(f, "rule"), "?");
        r->rule_names[r->n] = oc_json_as_str(oc_json_get(f, "name"), "?");
        r->files[r->n] = oc_json_as_str(oc_json_get(f, "file"), "?");
        {
            const oc_json *ln = oc_json_get(f, "line");
            r->lines[r->n] = (ln && ln->type == OC_JSON_NUM) ? (size_t)ln->number : 0;
        }
        r->symbols[r->n] = oc_json_as_str(oc_json_get(f, "symbol"), NULL);
        r->n++;
    }
    return OC_OK;
}

/* Loads and gates the report document into the arena. */
static oc_code roadmap_report_load(oc_arena *a, const char *report_path, oc_json **root,
                                   oc_status *st) {
    char *data = NULL;
    size_t len = 0;
    oc_code rc = oc_read_file(report_path, &data, &len, st);
    if (rc != OC_OK)
        return rc;
    oc_status pst;
    oc_status_clear(&pst);
    *root = oc_json_parse(a, data, len, &pst);
    free(data);
    const char *schema =
        *root ? oc_json_as_str(oc_json_get(oc_json_get(*root, "meta"), "schema"), NULL) : NULL;
    if (!*root || (*root)->type != OC_JSON_OBJ || !schema ||
        strcmp(schema, "omnicheck.report/v0") != 0) {
        oc_status_set(st, OC_ERR_PARSE, "'%s' is not an omnicheck.report/v0 document", report_path);
        return OC_ERR_PARSE;
    }
    const oc_json *findings = oc_json_get(*root, "findings");
    if (!findings || findings->type != OC_JSON_ARR) {
        oc_status_set(st, OC_ERR_PARSE, "'%s' has no findings array", report_path);
        return OC_ERR_PARSE;
    }
    return OC_OK;
}

/* Loads the churn snapshot and derives the corpus max (fail loud on a
 * foreign document). */
static oc_code roadmap_churn_load(oc_arena *a, const char *churn_file, oc_json **churn,
                                  double *cmax, oc_status *st) {
    *churn = NULL;
    *cmax = 0.0;
    if (!churn_file || !churn_file[0])
        return OC_OK;
    char *data = NULL;
    size_t len = 0;
    oc_code rc = oc_read_file(churn_file, &data, &len, st);
    if (rc != OC_OK)
        return rc;
    oc_status pst;
    oc_status_clear(&pst);
    *churn = oc_json_parse(a, data, len, &pst);
    free(data);
    const char *schema = *churn ? oc_json_as_str(oc_json_get(*churn, "schema"), NULL) : NULL;
    if (!*churn || (*churn)->type != OC_JSON_OBJ || !schema ||
        strcmp(schema, "omnicheck.churn/v0") != 0) {
        oc_status_set(st, OC_ERR_PARSE, "'%s' is not an omnicheck.churn/v0 document", churn_file);
        return OC_ERR_PARSE;
    }
    const oc_json *cf = oc_json_get(*churn, "files");
    if (cf && cf->type == OC_JSON_ARR)
        for (size_t i = 0; i < cf->n_items; i++) {
            double c = oc_json_as_num(oc_json_get(cf->items[i], "commits"), 0.0);
            if (c > *cmax)
                *cmax = c;
        }
    return OC_OK;
}

/* The fusion pass: severity + churn + the dual-grain brain blend. */
static void roadmap_fuse(const roadmap_rows *rows, const double *combined, const oc_json *churn,
                         double cmax, roadmap_item *items) {
    const oc_json *churn_files = churn ? oc_json_get(churn, "files") : NULL;
    for (size_t i = 0; i < rows->n; i++) {
        roadmap_item *it = &items[i];
        it->fingerprint = rows->fps[i];
        it->rule_id = rows->rule_ids[i];
        it->rule_name = rows->rule_names[i];
        it->file = rows->files[i];
        it->line = rows->lines[i];
        it->symbol = rows->symbols[i];
        it->sev = roadmap_sev_component(rows->severities[i]);
        it->churn = roadmap_churn_component(rows->files[i], churn_files, cmax);
        it->brain = (combined[i] + 1.0) / 2.0;
        it->fused = OC_ROADMAP_W_SEV * it->sev + OC_ROADMAP_W_CHURN * it->churn +
                    OC_ROADMAP_W_BRAIN * it->brain;
    }
}

/* The total order: fused desc, fingerprint asc. */
static void roadmap_sort(roadmap_item *items, size_t n) {
    for (size_t i = 0; i < n; i++) {
        size_t best = i;
        for (size_t t = i + 1; t < n; t++)
            if (items[t].fused > items[best].fused ||
                (items[t].fused == items[best].fused &&
                 strcmp(items[t].fingerprint, items[best].fingerprint) < 0))
                best = t;
        if (best != i) {
            roadmap_item tmp = items[i];
            items[i] = items[best];
            items[best] = tmp;
        }
    }
}

/* The document head (schema, inputs, the published weights). */
static void roadmap_emit_head(oc_jsonw *w, const char *report_path, const char *brain_file,
                              int existed, long long epoch, const char *churn_file) {
    oc_jsonw_key(w, "schema");
    oc_jsonw_str(w, "omnicheck.roadmap/v0");
    oc_jsonw_key(w, "report");
    oc_jsonw_str(w, report_path);
    oc_jsonw_key(w, "brain_file");
    oc_jsonw_str(w, (brain_file && brain_file[0]) ? brain_file : (existed ? "(default)" : NULL));
    oc_jsonw_key(w, "brain_epoch");
    if (epoch >= 0)
        oc_jsonw_int(w, epoch);
    else
        oc_jsonw_str(w, NULL);
    oc_jsonw_key(w, "churn_file");
    oc_jsonw_str(w, (churn_file && churn_file[0]) ? churn_file : NULL);
    oc_jsonw_key(w, "weights");
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "sev");
    oc_jsonw_float(w, OC_ROADMAP_W_SEV);
    oc_jsonw_key(w, "churn");
    oc_jsonw_float(w, OC_ROADMAP_W_CHURN);
    oc_jsonw_key(w, "brain");
    oc_jsonw_float(w, OC_ROADMAP_W_BRAIN);
    oc_jsonw_obj_end(w);
}

/* The --explain focus block (the fusion narrative of item N). */
static void roadmap_emit_focus(oc_jsonw *w, const roadmap_item *it, long explain_index) {
    oc_jsonw_key(w, "explain_focus");
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "rank");
    oc_jsonw_uint(w, (unsigned)explain_index);
    oc_jsonw_key(w, "fingerprint");
    oc_jsonw_str(w, it->fingerprint);
    oc_jsonw_key(w, "why");
    char why[320];
    snprintf(why, sizeof(why),
             "sev %.2f (%.0f%%) + churn %.2f (%.0f%%) + brain %.2f (%.0f%%) -> fused %.4f; "
             "the published weights decide, the fingerprint breaks ties",
             it->sev, OC_ROADMAP_W_SEV * 100.0, it->churn, OC_ROADMAP_W_CHURN * 100.0, it->brain,
             OC_ROADMAP_W_BRAIN * 100.0, it->fused);
    oc_jsonw_str(w, why);
    oc_jsonw_obj_end(w);
}

/* Emits one item object (identity + fusion components). */
static void roadmap_emit_item(oc_jsonw *w, const roadmap_item *it) {
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "fingerprint");
    oc_jsonw_str(w, it->fingerprint);
    oc_jsonw_key(w, "rule_id");
    oc_jsonw_str(w, it->rule_id);
    oc_jsonw_key(w, "rule_name");
    oc_jsonw_str(w, it->rule_name);
    oc_jsonw_key(w, "file");
    oc_jsonw_str(w, it->file);
    oc_jsonw_key(w, "line");
    oc_jsonw_uint(w, it->line);
    oc_jsonw_key(w, "symbol");
    oc_jsonw_str(w, it->symbol);
    oc_jsonw_key(w, "fused");
    oc_jsonw_float(w, it->fused);
    oc_jsonw_key(w, "components");
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "sev");
    oc_jsonw_float(w, it->sev);
    oc_jsonw_key(w, "churn");
    oc_jsonw_float(w, it->churn);
    oc_jsonw_key(w, "brain");
    oc_jsonw_float(w, it->brain);
    oc_jsonw_obj_end(w);
    oc_jsonw_obj_end(w);
}

/* The consult + fuse + sort phase (the brain store is consulted once
 * per roadmap run; the caller owns *items_out and frees it). */
static oc_code roadmap_consult_and_fuse(roadmap_rows *rows, const char *brain_file,
                                        const oc_json *churn, double cmax, roadmap_item **items_out,
                                        long long *epoch, int *existed, oc_status *st) {
    double *combined = (double *)calloc(rows->n ? rows->n : 1, sizeof(*combined));
    if (!combined) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory preparing the roadmap");
        return OC_ERR_ALLOC;
    }
    oc_code rc = oc_brain_combined_bonuses(brain_file, rows->messages, rows->fps, rows->n, combined,
                                           epoch, existed, st);
    if (rc != OC_OK) {
        free(combined);
        return rc;
    }
    roadmap_item *items = (roadmap_item *)calloc(rows->n ? rows->n : 1, sizeof(*items));
    if (!items) {
        free(combined);
        oc_status_set(st, OC_ERR_ALLOC, "out of memory preparing the roadmap");
        return OC_ERR_ALLOC;
    }
    roadmap_fuse(rows, combined, churn, cmax, items);
    roadmap_sort(items, rows->n);
    free(combined);
    *items_out = items;
    return OC_OK;
}

/* The document emission (the ordered items + the optional focus). */
static void roadmap_emit_doc(FILE *out, const char *report_path, const char *brain_file,
                             int existed, long long epoch, const char *churn_file,
                             const roadmap_item *items, size_t n, long explain_index) {
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_jsonw_obj_begin(&w);
    roadmap_emit_head(&w, report_path, brain_file, existed, epoch, churn_file);
    oc_jsonw_key(&w, "items");
    oc_jsonw_arr_begin(&w);
    for (size_t i = 0; i < n; i++)
        roadmap_emit_item(&w, &items[i]);
    oc_jsonw_arr_end(&w);
    if (explain_index >= 1 && (size_t)explain_index <= n)
        roadmap_emit_focus(&w, &items[explain_index - 1], explain_index);
    oc_jsonw_obj_end(&w);
    if (w.buf.data)
        fputs(w.buf.data, out);
    fputc('\n', out);
    oc_jsonw_destroy(&w);
}

/* Runs the roadmap: loads the pinned inputs, consults the experience
 * store, fuses with the published weights and emits the document.
 * Every input is a pinned artifact or an explicit store; every constant
 * is published; the order is total (fused desc, fingerprint asc). */
oc_code oc_roadmap_cmd_run(const char *report_path, const char *brain_file, const char *churn_file,
                           long explain_index, FILE *out, oc_status *st) {
    if (!report_path || !report_path[0]) {
        oc_status_set(st, OC_ERR_USAGE, "roadmap requires --report REPORT.json");
        return OC_ERR_USAGE;
    }
    oc_arena a;
    oc_arena_init(&a);
    oc_json *root = NULL;
    oc_code rc = roadmap_report_load(&a, report_path, &root, st);
    if (rc != OC_OK) {
        oc_arena_destroy(&a);
        return rc;
    }
    const oc_json *findings = oc_json_get(root, "findings");

    roadmap_rows rows;
    memset(&rows, 0, sizeof(rows));
    if (!roadmap_rows_alloc(&rows, findings->n_items)) {
        oc_arena_destroy(&a);
        oc_status_set(st, OC_ERR_ALLOC, "out of memory preparing the roadmap rows");
        return OC_ERR_ALLOC;
    }
    rc = roadmap_rows_collect(findings, &rows, st);
    if (rc != OC_OK) {
        roadmap_rows_free(&rows);
        oc_arena_destroy(&a);
        return rc;
    }

    oc_json *churn = NULL;
    double cmax = 0.0;
    rc = roadmap_churn_load(&a, churn_file, &churn, &cmax, st);
    if (rc != OC_OK) {
        roadmap_rows_free(&rows);
        oc_arena_destroy(&a);
        return rc;
    }

    long long epoch = -1;
    int existed = 0;
    roadmap_item *items = NULL;
    rc = roadmap_consult_and_fuse(&rows, brain_file, churn, cmax, &items, &epoch, &existed, st);
    if (rc != OC_OK) {
        roadmap_rows_free(&rows);
        oc_arena_destroy(&a);
        return rc;
    }

    roadmap_emit_doc(out, report_path, brain_file, existed, epoch, churn_file, items, rows.n,
                     explain_index);
    free(items);
    roadmap_rows_free(&rows);
    oc_arena_destroy(&a);
    return OC_OK;
}
