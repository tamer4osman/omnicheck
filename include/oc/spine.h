/*
 * T5: decision pins and replay (the spine memory).
 *
 * The kernel spine (odk_spine, F6) records an append-only DecisionPin
 * per pinned decision -- request bytes, decision, confidence, schema
 * fingerprint, kernel version, caller replay class. The spine's store
 * lives in memory only, so OmniCheck persists each pin document in its
 * OWN store file (OC_SPINE_FILE or .oc-spine.json) and replays from
 * there.
 *
 * Contract (C3 resolution):
 *   - pin add    : evaluates the request through the REAL spine
 *                  (odk_spine_pin), appends the pin document to the
 *                  store atomically, fails loud on bad requests.
 *   - replay     : FAILS LOUD when the pin's schema fingerprint differs
 *                  from the running build's -- the kernel or its schema
 *                  changed and old pins are no longer interpretable;
 *                  re-pin the request instead. Otherwise re-derives the
 *                  decision with the current kernel and reports one of
 *                  the REPLAY.md classes:
 *                    exact    same decision, bit-identical confidence
 *                    semantic same decision, different bytes
 *                    mismatch different decision (replay gate: exit 1)
 *                    foreign  recorded lineage only, not re-derivable
 *                  Verdicts exact/semantic/foreign exit 0.
 *   - determinism: no wall-clock anywhere (the caller-supplied pin
 *                  timestamp is 0); ids are store-order counters;
 *                  identical request + identical kernel => identical
 *                  verdict.
 */
#ifndef OC_SPINE_H
#define OC_SPINE_H

#include <stdio.h>

#include "common.h"
#include "finding.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Default pin store when OC_SPINE_FILE is unset (project-local, visible). */
#define OC_SPINE_DEFAULT_FILE ".oc-spine.json"

/* `oc pin add --request <json> [--class exact|semantic|foreign]`: pins
 * the decision and appends it to the store. Fails loud on invalid
 * requests. Prints the pin document on stdout with the save receipt schema:
 * {"schema":"omnicheck.spine.pin/v0","id":"<store-order-pin-id>","file":"<store-path>","saved":true}
 * The id is a deterministic counter (p000000, p000001, ...); file is the
 * store path used; saved is true on successful persistent storage. */
oc_code oc_spine_cmd_add(const char *file, const char *request, const char *replay_class, FILE *out,
                         oc_status *st);

/* `oc replay --id <pin-id>`: replay one pinned decision (see the class
 * contract above). *verdict_out (when non-NULL) receives 0 for
 * exact/semantic/foreign and 1 for mismatch (the CLI gate code). */
oc_code oc_spine_cmd_replay(const char *file, const char *pin_id, FILE *out, int *verdict_out,
                            oc_status *st);

/* `oc pin list`: deterministic listing of the store. */
oc_code oc_spine_cmd_list(const char *file, FILE *out, oc_status *st);

/* SPRINT-28: the spine-gate outcome (the brain-outcome shape). The
 * gate consults the dismiss pins of the store, replays every matched
 * receipt under the running kernel and annotates the findings. */
typedef struct oc_spine_outcome {
    int requested;     /* --spine-gate given (the report emits the block) */
    int applied;       /* store consulted and annotations merged */
    char file[512];    /* spine store path used */
    char reason[192];  /* human explanation when !applied */
    char sha256[65];   /* the store's content hash ("" when absent) */
    size_t pins;       /* dismiss pins in the store */
    size_t suppressed; /* findings carrying a suppression annotation */
    size_t verified;   /* receipts that replayed exact/semantic/foreign */
    size_t refused;    /* receipts that mismatched (suppression refused) */
    size_t orphaned;   /* dismiss pins that matched no current finding */
} oc_spine_outcome;

/* SPRINT-28 `oc suppress add --report R --fingerprint FP --reason TEXT
 * [--spine-file F]`: pins a dismissal receipt. Resolves the finding from
 * the report by fingerprint (fail loud on an unknown fingerprint -- the
 * same refusal as `oc brain record`), composes the receipt request
 * {"primitive":"score","instruction":"dismiss","options":["<message>"]},
 * evaluates it through the REAL spine and appends the pin document with
 * kind:"dismiss" + the fingerprint + the reason. Prints the
 * omnicheck.spine.suppress/v0 receipt on stdout. */
oc_code oc_spine_cmd_suppress_add(const char *file, const char *report_path,
                                  const char *fingerprint, const char *reason, FILE *out,
                                  oc_status *st);

/* SPRINT-28: the aggregate replay outcome (the gate's spine check and
 * `oc pin replay --all`). The walk replays EVERY pin under the running
 * kernel; the verdict classes follow REPLAY.md. */
typedef struct oc_spine_verify {
    char file[512];  /* store path used */
    char sha256[65]; /* the store's content hash */
    size_t total;    /* pins replayed (all kinds) */
    size_t exact;
    size_t semantic;
    size_t foreign;
    size_t mismatch; /* the non-betrayal gate: mismatch > 0 fails */
} oc_spine_verify;

/* SPRINT-28 `oc spine verify` core: replays every pin in the store and
 * fills the aggregate outcome (data only; the CLI document emitter in
 * W5 wraps the same walk with a per-pin callback). */
oc_code oc_spine_verify_all(const char *file, oc_spine_verify *out, oc_status *st);

/* SPRINT-28 U6 `oc pin replay --all [--spine-file F]`: replays EVERY
 * pin under the running build and emits the omnicheck.spine.replayall/v0
 * aggregate document (per-pin verdicts in store order -- the
 * deterministic listing never reorders). *verdict_out receives 1 when
 * mismatch > 0 (the upgrade non-betrayal gate: exit 1). */
oc_code oc_spine_cmd_replay_all(const char *file, FILE *out, int *verdict_out, oc_status *st);

/* SPRINT-28 `oc check --spine-gate`: consults the store's dismiss pins
 * and annotates the matching findings (suppressed stays in the report).
 * Every matched receipt is REPLAYED under the running kernel; only
 * exact/semantic/foreign verdicts verify. Fail-open: an absent or
 * corrupt store suppresses nothing and the named reason lands in the
 * outcome (the explicit `oc gate` command is the loud verifier). */
oc_code oc_spine_gate_apply(const char *file, oc_finding_vec *v, oc_spine_outcome *out,
                            oc_status *st);

#ifdef __cplusplus
}
#endif
#endif /* OC_SPINE_H */
