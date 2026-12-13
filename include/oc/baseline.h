/*
 * SPRINT-29 D: the baseline ratchet -- the adoption contract that makes
 * "adopt without drowning" a checked claim. A baseline is a pinned,
 * byte-deterministic artifact (omnicheck.baseline/v0): the sorted
 * fingerprint set of one scan. `oc check --baseline F` annotates every
 * finding whose fingerprint is in the set and EXCLUDES baselined
 * findings from the --fail-on computation (only NEW findings gate the
 * exit code); `oc gate --baseline F` fails when the scan carries any
 * finding beyond the set (fix it, or pin a dismissal receipt). The
 * baseline is an annotation, never deletion; a missing or corrupt
 * baseline file fails CLOSED (you asked for the contract explicitly --
 * the deliberate opposite of the spine store's fail-open annotation
 * layer).
 */
#ifndef OC_BASELINE_H
#define OC_BASELINE_H

#include "finding.h"
#include "pass.h"

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OC_BASELINE_SCHEMA    "omnicheck.baseline/v0"
#define OC_BASELINE_MAX_BYTES (64 * 1024 * 1024)

/* The scan pipeline's baseline meta (the report emits the baseline
 * block only when requested -- flag-off byte-identity). */
typedef struct oc_scan_baseline {
    int requested;
    int applied;
    char file[512];
    char sha256[65];
    size_t total;     /* fingerprints in the baseline */
    size_t matched;   /* findings annotated as in_baseline */
    size_t new_count; /* findings NOT in the baseline (the ratchet) */
} oc_scan_baseline;

typedef struct oc_baseline {
    int loaded;
    char path[512];
    char sha256[65];                         /* the artifact file's own hash (the provenance) */
    char (*fps)[OC_FINGERPRINT_HEX_LEN + 1]; /* sorted, heap-owned */
    size_t n;
} oc_baseline;

/* Loads + validates + sorts the baseline artifact. Missing file, corrupt
 * JSON, wrong schema, or a malformed fingerprint: loud (st set). */
oc_code oc_baseline_load(const char *path, oc_baseline *b, oc_status *st);

/* Binary search over the sorted set (the shared oc_sorted_contains
 * walk with the fixed-stride fingerprint comparator). */
int oc_baseline_contains(const oc_baseline *b, const char *fp);

/* Frees the fingerprint array; safe on an unloaded baseline. */
void oc_baseline_destroy(oc_baseline *b);

/* Collects the findings' fingerprints, sorts + dedupes them, and writes
 * the pinned artifact to out_path (deterministic bytes). The summary
 * line goes to out ("wrote PATH (N fingerprints)"). */
oc_code oc_baseline_write_from_findings(const oc_finding_vec *findings, const char *out_path,
                                        FILE *out, oc_status *st);

/* The scan-pipeline seam (SPRINT-29 D): loads the baseline, annotates
 * every matched finding (in_baseline) and fills the meta counters.
 * Fail-closed: any load/validation error is a hard scan error. */
oc_code oc_scan_baseline_apply(const char *path, oc_finding_vec *findings, oc_scan_baseline *meta,
                               oc_status *st);

#ifdef __cplusplus
}
#endif
#endif /* OC_BASELINE_H */
