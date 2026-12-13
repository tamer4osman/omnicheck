/* Shared report-finding lookup (SPRINT-28 dedup): the brain record and
 * the spine suppress receipt resolve a report fingerprint to its
 * message text the same way -- the fail-loud missing-finding text is
 * the only per-caller difference. */
#ifndef OC_REPORT_RESOLVE_H
#define OC_REPORT_RESOLVE_H

#include "oc/arena.h"
#include "oc/common.h"
#include "oc/json.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Loads and gates the report document, then resolves the first finding
 * with the given fingerprint (arena-owned message). Fail loud on a
 * foreign document, a missing findings array or an unknown fingerprint
 * (missing_reason completes the loud message). */
oc_code oc_report_resolve_finding(oc_arena *a, const char *report_path, const char *fingerprint,
                                  const char **message, const char *missing_reason,
                                  oc_status *st);

#ifdef __cplusplus
}
#endif
#endif /* OC_REPORT_RESOLVE_H */
