/*
 * SPRINT-29 A: the rule cards -- the pinned WHAT/WHY/FIX prose behind
 * `oc explain`. The card table is data, not logic: the pass registry
 * (include/oc/pass.h) stays the single source of id/name/severity/
 * description, and each card adds the three prose fields the README
 * table cannot carry. Cards are fixed strings (no wall-clock, no
 * configuration), so `oc explain` is byte-deterministic by construction.
 */
#ifndef OC_RULECARD_H
#define OC_RULECARD_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct oc_rulecard {
    const char *id;   /* "OC001" -- the pass registry key */
    const char *what; /* what the rule detects (the mechanism) */
    const char *why;  /* why it matters (the defect/maintenance cost) */
    const char *fix;  /* how to fix it (and the honest policy-key way out) */
} oc_rulecard;

/* The card for the rule id, or NULL when the id is not in the registry. */
const oc_rulecard *oc_rulecard_lookup(const char *id);

/* The full card table in registry order (OC_PASS_COUNT entries); n
 * receives the count. */
const oc_rulecard *oc_rulecard_all(size_t *n);

#ifdef __cplusplus
}
#endif
#endif /* OC_RULECARD_H */
