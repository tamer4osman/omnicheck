#include "oc/gate.h"

#include "oc/json.h"
#include "oc/report.h"
#include "oc/sha256.h"
#include "oc/spine.h"
#include "oc/str.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * SPRINT-28 U4 implementation. The gate owns NO analysis: it runs the
 * shared pipeline twice and verifies the decision artifacts (the spine
 * store, the suppression receipts, the advisory determinism). Every
 * check is measured, the ledger carries the sha256 of every artifact,
 * and a failing check never changes the findings -- the gate is a
 * verifier, not a filter.
 */

static oc_gate_check *gate_add_check(oc_gate_outcome *o, const char *id) {
    if (o->n_checks >= sizeof(o->checks) / sizeof(o->checks[0]))
        return &o->checks[o->n_checks - 1];
    oc_gate_check *c = &o->checks[o->n_checks++];
    snprintf(c->id, sizeof(c->id), "%s", id);
    c->pass = 0;
    c->note[0] = '\0';
    return c;
}

/* Renders one scan result into a heap buffer (the report document is
 * the determinism artifact; the caller frees). */
static char *gate_render_report(const oc_scan_result *res, size_t *len) {
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_report_write_json(&w, res);
    char *data = NULL;
    if (w.buf.data) {
        *len = strlen(w.buf.data) + 1;
        data = (char *)malloc(*len);
        if (data)
            memcpy(data, w.buf.data, *len);
    }
    oc_jsonw_destroy(&w);
    return data;
}

/* The spine check: replay every pin; mismatch > 0 fails. An absent
 * store is a vacuous pass (nothing pinned, nothing to betray); a
 * CORRUPT store fails (an untrustworthy ledger is the gate's job to
 * catch). */
static void gate_check_spine(oc_gate_outcome *o, const oc_scan_options *opt, oc_status *st) {
    oc_spine_verify verify;
    memset(&verify, 0, sizeof(verify));
    oc_code rc = oc_spine_verify_all(opt->spine_file, &verify, st);
    snprintf(o->spine_file, sizeof(o->spine_file), "%s", verify.file);
    snprintf(o->spine_sha256, sizeof(o->spine_sha256), "%s", verify.sha256);
    o->spine_total = verify.total;
    o->spine_exact = verify.exact;
    o->spine_semantic = verify.semantic;
    o->spine_foreign = verify.foreign;
    o->spine_mismatch = verify.mismatch;
    oc_gate_check *c = gate_add_check(o, "spine");
    if (rc == OC_OK) {
        c->pass = (verify.mismatch == 0);
        snprintf(c->note, sizeof(c->note),
                 "%zu pins: %zu exact, %zu semantic, %zu foreign, %zu mismatch", verify.total,
                 verify.exact, verify.semantic, verify.foreign, verify.mismatch);
        return;
    }
    if (st->code == OC_ERR_PARSE) {
        c->pass = 0;
        snprintf(c->note, sizeof(c->note),
                 "the pin store is corrupt or foreign; the ledger is untrustworthy");
        return;
    }
    c->pass = 1;
    snprintf(c->note, sizeof(c->note), "no pin store yet (nothing pinned, nothing to replay)");
}

/* The receipts check: the scan's spine outcome (the gate always runs
 * with the spine gate on); refused receipts fail, orphans are counted. */
static void gate_check_receipts(oc_gate_outcome *o, const oc_scan_result *res) {
    o->suppressed = res->spine.suppressed;
    o->verified = res->spine.verified;
    o->refused = res->spine.refused;
    o->orphaned = res->spine.orphaned;
    oc_gate_check *c = gate_add_check(o, "receipts");
    if (!res->spine.applied) {
        /* fail-open states are the documented contract -- recorded, not
         * hidden, and not a gate failure (the spine check is the loud
         * verifier of the store). */
        c->pass = 1;
        snprintf(c->note, sizeof(c->note), "no verified receipts (%.150s)", res->spine.reason);
        return;
    }
    c->pass = (res->spine.refused == 0);
    snprintf(c->note, sizeof(c->note),
             "%zu suppressed, %zu verified, %zu refused, %zu orphaned", res->spine.suppressed,
             res->spine.verified, res->spine.refused, res->spine.orphaned);
}

/* The brain check: the advisory outcome must be identical across the
 * double scan and the store file must hash. */
static void gate_check_brain(oc_gate_outcome *o, const oc_scan_result *r1,
                             const oc_scan_result *r2) {
    o->brain_requested = r1->brain.requested;
    if (!r1->brain.requested) {
        oc_gate_check *c = gate_add_check(o, "brain");
        c->pass = 1;
        snprintf(c->note, sizeof(c->note), "advisory not requested");
        return;
    }
    o->brain_deterministic =
        (memcmp(&r1->brain, &r2->brain, sizeof(oc_brain_outcome)) == 0) ? 1 : 0;
    snprintf(o->brain_file, sizeof(o->brain_file), "%s", r1->brain.file);
    char sha[65] = "";
    FILE *f = fopen(r1->brain.file, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        char *data = (char *)malloc((size_t)sz + 1);
        if (data && fread(data, 1, (size_t)sz, f) == (size_t)sz)
            oc_sha256_hex((const unsigned char *)data, (size_t)sz, sha);
        free(data);
        fclose(f);
    }
    snprintf(o->brain_sha256, sizeof(o->brain_sha256), "%s", sha);
    oc_gate_check *c = gate_add_check(o, "brain");
    c->pass = o->brain_deterministic && sha[0] != '\0';
    snprintf(c->note, sizeof(c->note),
             "advisory %s across the double scan (adjusted %zu, epoch %lld)",
             o->brain_deterministic ? "deterministic" : "DRIFTED", r1->brain.adjusted,
             r1->brain.epoch);
}

/* The baseline ratchet check (SPRINT-29 D): the scan already annotated
 * against the artifact (fail-closed); the gate fails when any finding
 * lies beyond the set. The check row exists ONLY when --baseline was
 * given (the ledger stays byte-identical otherwise). */
static void gate_check_baseline(oc_gate_outcome *o, const oc_scan_result *r1) {
    if (!r1->baseline.requested)
        return;
    o->baseline_requested = 1;
    snprintf(o->baseline_file, sizeof(o->baseline_file), "%s", r1->baseline.file);
    snprintf(o->baseline_sha256, sizeof(o->baseline_sha256), "%s", r1->baseline.sha256);
    o->baseline_total = r1->baseline.total;
    o->baseline_matched = r1->baseline.matched;
    o->baseline_new = r1->baseline.new_count;
    oc_gate_check *c = gate_add_check(o, "baseline");
    c->pass = (r1->baseline.new_count == 0);
    snprintf(c->note, sizeof(c->note),
             "%zu of %zu fingerprints matched, %zu NEW finding(s) beyond the baseline%s",
             r1->baseline.matched, r1->baseline.total, r1->baseline.new_count,
             r1->baseline.new_count ? " (fix them, or pin a dismissal receipt)" : "");
}

/* The artifact blocks of the ledger (spine + suppression + brain + the
 * conditional baseline; the fixed key order is the schema). */
static void gate_emit_ledger_artifacts(oc_jsonw *w, const oc_gate_outcome *o) {
    oc_jsonw_key(w, "spine");
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "file");
    oc_jsonw_str(w, o->spine_file);
    oc_jsonw_key(w, "sha256");
    oc_jsonw_str(w, o->spine_sha256);
    oc_jsonw_key(w, "total");
    oc_jsonw_uint(w, o->spine_total);
    oc_jsonw_key(w, "exact");
    oc_jsonw_uint(w, o->spine_exact);
    oc_jsonw_key(w, "semantic");
    oc_jsonw_uint(w, o->spine_semantic);
    oc_jsonw_key(w, "foreign");
    oc_jsonw_uint(w, o->spine_foreign);
    oc_jsonw_key(w, "mismatch");
    oc_jsonw_uint(w, o->spine_mismatch);
    oc_jsonw_obj_end(w);
    oc_jsonw_key(w, "suppression");
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "suppressed");
    oc_jsonw_uint(w, o->suppressed);
    oc_jsonw_key(w, "verified");
    oc_jsonw_uint(w, o->verified);
    oc_jsonw_key(w, "refused");
    oc_jsonw_uint(w, o->refused);
    oc_jsonw_key(w, "orphaned");
    oc_jsonw_uint(w, o->orphaned);
    oc_jsonw_obj_end(w);
    oc_jsonw_key(w, "brain");
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "requested");
    oc_jsonw_bool(w, o->brain_requested);
    oc_jsonw_key(w, "file");
    oc_jsonw_str(w, o->brain_file);
    oc_jsonw_key(w, "sha256");
    oc_jsonw_str(w, o->brain_sha256);
    oc_jsonw_key(w, "deterministic");
    oc_jsonw_bool(w, o->brain_deterministic);
    oc_jsonw_obj_end(w);
    if (o->baseline_requested) {
        oc_jsonw_key(w, "baseline");
        oc_jsonw_obj_begin(w);
        oc_jsonw_key(w, "file");
        oc_jsonw_str(w, o->baseline_file);
        oc_jsonw_key(w, "sha256");
        oc_jsonw_str(w, o->baseline_sha256);
        oc_jsonw_key(w, "total");
        oc_jsonw_uint(w, o->baseline_total);
        oc_jsonw_key(w, "matched");
        oc_jsonw_uint(w, o->baseline_matched);
        oc_jsonw_key(w, "new");
        oc_jsonw_uint(w, o->baseline_new);
        oc_jsonw_obj_end(w);
    }
}

/* The ledger document (fixed key order; byte-deterministic). */
static void gate_emit_ledger(FILE *out, const oc_gate_outcome *o) {
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_jsonw_obj_begin(&w);
    oc_jsonw_key(&w, "schema");
    oc_jsonw_str(&w, "omnicheck.evidence/v0");
    oc_jsonw_key(&w, "audit");
    oc_jsonw_str(&w, "omnicheck decision gate (SPRINT-28 U4)");
    oc_jsonw_key(&w, "checks");
    oc_jsonw_arr_begin(&w);
    for (size_t i = 0; i < o->n_checks; i++) {
        oc_jsonw_obj_begin(&w);
        oc_jsonw_key(&w, "id");
        oc_jsonw_str(&w, o->checks[i].id);
        oc_jsonw_key(&w, "pass");
        oc_jsonw_bool(&w, o->checks[i].pass);
        oc_jsonw_key(&w, "note");
        oc_jsonw_str(&w, o->checks[i].note);
        oc_jsonw_obj_end(&w);
    }
    oc_jsonw_arr_end(&w);
    gate_emit_ledger_artifacts(&w, o);
    oc_jsonw_key(&w, "report_sha256");
    oc_jsonw_str(&w, o->report_sha256);
    oc_jsonw_key(&w, "pass");
    oc_jsonw_bool(&w, o->pass);
    oc_jsonw_obj_end(&w);
    if (w.buf.data)
        fputs(w.buf.data, out);
    fputc('\n', out);
    oc_jsonw_destroy(&w);
}

/* Runs the gate: two full scans through the shared pipeline (the spine
 * gate forced on), the byte-determinism proof over the two report
 * renders, the full spine replay, the receipt verification and the
 * advisory determinism -- then emits the ledger. Fails loud on tool
 * errors; a gate FAILURE is an honest exit-1 ledger, not an error. */
oc_code oc_gate_run(const oc_scan_options *base, FILE *out, oc_gate_outcome *o, oc_status *st) {
    memset(o, 0, sizeof(*o));
    oc_scan_options sopt = *base;
    sopt.want_spine_gate = 1; /* the gate IS the receipt verifier */

    oc_scan_result r1;
    memset(&r1, 0, sizeof(r1));
    oc_scan_result r2;
    memset(&r2, 0, sizeof(r2));
    oc_code rc = oc_scan_run(&sopt, &r1, st);
    if (rc != OC_OK)
        return rc;
    rc = oc_scan_run(&sopt, &r2, st);
    if (rc != OC_OK) {
        oc_scan_result_destroy(&r1);
        return rc;
    }

    size_t l1 = 0, l2 = 0;
    char *d1 = gate_render_report(&r1, &l1);
    char *d2 = gate_render_report(&r2, &l2);
    oc_gate_check *dc = gate_add_check(o, "determinism");
    if (d1 && d2 && l1 == l2 && memcmp(d1, d2, l1) == 0) {
        dc->pass = 1;
        snprintf(dc->note, sizeof(dc->note), "%zu report bytes, byte-identical double scan", l1);
        oc_sha256_hex((const unsigned char *)d1, l1, o->report_sha256);
    } else {
        snprintf(dc->note, sizeof(dc->note), "the two report renders differ (%zu vs %zu bytes)",
                 l1, l2);
    }

    gate_check_spine(o, &sopt, st);
    gate_check_receipts(o, &r1);
    gate_check_brain(o, &r1, &r2);
    gate_check_baseline(o, &r1);

    o->pass = 1;
    for (size_t i = 0; i < o->n_checks; i++)
        if (!o->checks[i].pass)
            o->pass = 0;

    gate_emit_ledger(out, o);
    free(d1);
    free(d2);
    oc_scan_result_destroy(&r1);
    oc_scan_result_destroy(&r2);
    return OC_OK;
}
