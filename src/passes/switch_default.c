/* OC032 switch-default-missing (SPRINT-30 W3) -- a switch statement
 * with no default arm. Sonar S131, gcc -Wswitch-default: the default
 * arm is the switch's own "else" -- without it every unlisted value
 * falls through silently, and a new enumerator added to the source
 * type is invisible to this switch.
 *
 * The default-arm classification is per-grammar-fact:
 *   - c, cpp, php: a case_statement without its `value` field;
 *   - the js family: a switch_case without its `value` field;
 *   - go: the default_case KIND itself (expression/type switches);
 *   - java: a switch_label with no named child (case labels carry
 *     expression/guard/pattern children);
 *   - c-sharp: a switch_section with no expression and no pattern
 *     child (case sections carry one or the other).
 * The NULL rows are the documented absence: python's match default is
 * a wildcard pattern arm, rust's match is compiler-exhaustive, kotlin's
 * when default is an else entry, ruby's case default is an else node,
 * swift's switch_entry default shape and scala's match differ -- the
 * C-family switch fact is unambiguous, the others are deferred, not
 * guessed.
 *
 * The arm collection is a bounded walk (depth 4) that never descends
 * into a nested switch (a nested switch's default is its own fact);
 * a switch with zero arms fires (no arms includes no default). */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

#define OC032_DEPTH 4

/* The default-arm classification (the per-grammar facts above): the
 * dedicated default-arm KINDS first (go's default_case, the js
 * family's switch_default, php's default_statement), then the
 * field-absence and label-shape facts. */
static int arm_is_default(oc_syn_node arm) {
    const char *k = oc_syn_kind(arm);
    if (strcmp(k, "default_case") == 0 || strcmp(k, "switch_default") == 0 ||
        strcmp(k, "default_statement") == 0)
        return 1;
    if (!oc_syn_is_null(syn_child_field(arm, "value")) ||
        !oc_syn_is_null(syn_child_field(arm, "test")))
        return 0;
    if (strcmp(k, "switch_label") == 0)
        return oc_syn_children(arm) == 0;
    if (strcmp(k, "switch_section") == 0) {
        uint32_t cnt = oc_syn_children(arm);
        for (uint32_t i = 0; i < cnt; i++) {
            const char *ck = oc_syn_kind(oc_syn_child(arm, i));
            if (strncmp(ck, "expression", 10) == 0 || strncmp(ck, "pattern", 7) == 0)
                return 0;
        }
        return 1;
    }
    return 1; /* a case arm without its value/test field IS the default */
}

typedef struct {
    const syn_lang *L;
    int has_arm;
    int has_default;
} oc032_state;

static int collect_arms(oc032_state *s, oc_syn_node n, int depth) {
    if (oc_syn_is_null(n) || depth > OC032_DEPTH)
        return 1;
    const char *k = oc_syn_kind(n);
    if (syn_is_comment(k))
        return 1;
    if (depth > 0 && syn_kind_in(k, s->L->switches))
        return 1; /* the nested switch: its own fact */
    if (strcmp(k, "default_case") == 0 || strcmp(k, "switch_default") == 0 ||
        strcmp(k, "default_statement") == 0) {
        s->has_arm = 1;
        s->has_default = 1;
        return 1;
    }
    if (syn_kind_in(k, s->L->cases)) {
        s->has_arm = 1;
        if (arm_is_default(n))
            s->has_default = 1;
        /* java's switch_rule is a WRAPPER (children include the label
         * itself): descend; every other arm kind is a leaf arm whose
         * inside is the arm's own body (a nested switch there is its
         * own fact) */
        if (strcmp(k, "switch_rule") != 0)
            return 1;
    }
    uint32_t cnt = oc_syn_children(n);
    for (uint32_t i = 0; i < cnt; i++)
        if (!collect_arms(s, oc_syn_child(n, i), depth + 1))
            return 0;
    return 1;
}

static int visit_switch_default(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                oc_syn_node n, void *ud) {
    (void)ud;
    if (!syn_kind_in(oc_syn_kind(n), L->switches))
        return 1;
    oc032_state s = {L, 0, 0};
    if (!collect_arms(&s, n, 0))
        return 0;
    if (s.has_default)
        return 1;
    char *msg = oc_arena_sprintf(ctx->arena, "The switch has no default arm%s",
                                 s.has_arm ? " (every unlisted value falls through silently)"
                                           : " (and no arms at all)");
    if (!msg)
        return 0;
    if (!syn_finding(ctx, st, "OC032", "switch-default-missing", n, NULL, msg))
        return 0;
    return 1;
}

static oc_code run_switch_default(const oc_pass_ctx *ctx, oc_status *st) {
    return syn_run_shape(ctx, st, ctx->pack ? ctx->pack->grammar : NULL, visit_switch_default,
                         NULL);
}

const oc_pass oc_pass_switch_default = {
    "OC032",
    "switch-default-missing",
    OC_SEV_WARN,
    "a switch statement carries no default arm (Sonar S131, gcc "
    "-Wswitch-default; per-grammar default classification; nested "
    "switches are their own fact)",
    run_switch_default,
};
