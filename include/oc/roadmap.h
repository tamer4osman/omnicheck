/* SPRINT-28 U5: the experience-weighted fix roadmap.
 *
 * `oc roadmap` is a read-only consumer of an omnicheck.report/v0 (the
 * discipline of `oc brain advise`): it fuses three deterministic
 * components into a fix order and publishes EVERY component so the
 * roadmap is a table of WHY, not a bare list. It never produces or
 * mutates findings and never touches the report itself.
 *
 * Fusion (the constants are the contract, fixed in v0):
 *   fused = 0.5 * sev + 0.3 * churn + 0.2 * brain
 *   sev   : error 1.0 / warn 0.6 / info 0.3
 *   churn : min(1, ln(1 + commits) / ln(1 + cmax)) over the file's
 *           commit count from an omnicheck.churn/v0 snapshot; 0.0
 *           without a churn file (a pinned artifact, never a live
 *           heuristic inside the engine).
 *   brain : (combined_bonus + 1) / 2 -- the dual-grain blend of
 *           oc/brain.h; 0.5 without a brain (neutral).
 * Order: fused desc, fingerprint asc (total, stable).
 */
#ifndef OC_ROADMAP_H
#define OC_ROADMAP_H

#include "common.h"

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OC_ROADMAP_W_SEV   0.5
#define OC_ROADMAP_W_CHURN 0.3
#define OC_ROADMAP_W_BRAIN 0.2

/* `oc roadmap --report R [--brain-file B] [--churn-file C] [--explain N]`:
 * emits the omnicheck.roadmap/v0 document on stdout. Fails loud on a
 * foreign report, a corrupt brain store or a foreign churn file. */
oc_code oc_roadmap_cmd_run(const char *report_path, const char *brain_file, const char *churn_file,
                           long explain_index, FILE *out, oc_status *st);

#ifdef __cplusplus
}
#endif
#endif /* OC_ROADMAP_H */
