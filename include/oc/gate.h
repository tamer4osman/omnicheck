/* SPRINT-28 U4: the decision gate -- one command that PROVES the run's
 * honesty and emits the ledger (omnicheck.evidence/v0).
 *
 * Checks (all measured, none severity-gamed):
 *   determinism : the scan runs TWICE through oc_scan_run; the two
 *                 rendered report documents must be byte-identical.
 *   spine       : every pin in the store replays under the running
 *                 kernel; ANY mismatch fails the gate (the upgrade
 *                 non-betrayal contract).
 *   receipts    : every suppression receipt verified (refused == 0
 *                 fails); orphaned receipts are counted and reported,
 *                 never hidden.
 *   brain       : with --triage-brain, the advisory outcome must be
 *                 deterministic across the double scan and the store
 *                 file must hash (the provenance contract).
 *
 * Exit 0 iff every check passes, 1 on any gate failure, 2 on tool
 * error. No wall-clock anywhere; the ledger is byte-deterministic.
 */
#ifndef OC_GATE_H
#define OC_GATE_H

#include "common.h"
#include "scan.h"

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct oc_gate_check {
    char id[32];
    int pass;
    char note[192];
} oc_gate_check;

typedef struct oc_gate_outcome {
    char spine_file[512];
    char spine_sha256[65];
    size_t spine_total;
    size_t spine_exact;
    size_t spine_semantic;
    size_t spine_foreign;
    size_t spine_mismatch;
    size_t suppressed;
    size_t verified;
    size_t refused;
    size_t orphaned;
    char report_sha256[65];
    int brain_requested;
    int brain_deterministic;
    char brain_file[512];
    char brain_sha256[65];
    /* SPRINT-29 D: the baseline ratchet check (present only when
     * --baseline was given; the ledger stays byte-identical otherwise). */
    int baseline_requested;
    char baseline_file[512];
    char baseline_sha256[65];
    size_t baseline_total;
    size_t baseline_matched;
    size_t baseline_new;
    oc_gate_check checks[8];
    size_t n_checks;
    int pass;
} oc_gate_outcome;

/* Runs the decision gate: two full scans, the spine replay, the receipt
 * verification and the advisory determinism, then emits the ledger
 * document on `out`. `base` carries the analysis roots and flags; the
 * gate forces the spine gate on (its whole point). */
oc_code oc_gate_run(const oc_scan_options *base, FILE *out, oc_gate_outcome *outcome,
                    oc_status *st);

#ifdef __cplusplus
}
#endif
#endif /* OC_GATE_H */
