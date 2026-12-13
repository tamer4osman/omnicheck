/* Internal declarations of the built-in analysis passes. */
#ifndef OC_PASSES_H
#define OC_PASSES_H

#include "oc/pass.h"

extern const oc_pass oc_pass_long_function;
extern const oc_pass oc_pass_todo_comment;
extern const oc_pass oc_pass_import_cycle;
extern const oc_pass oc_pass_complexity;
extern const oc_pass oc_pass_unused_export;
extern const oc_pass oc_pass_unreferenced_module;
extern const oc_pass oc_pass_crap_hotspot;
extern const oc_pass oc_pass_duplicate_code;
extern const oc_pass oc_pass_dep_vuln;
extern const oc_pass oc_pass_licence;
extern const oc_pass oc_pass_secret;
/* SPRINT-27: OC012-OC024 (W1 lands the registry slots; the analysis
 * bodies arrive with their waves W2-W6). */
extern const oc_pass oc_pass_dep_unused;
extern const oc_pass oc_pass_dep_missing;
extern const oc_pass oc_pass_unreachable_stmt;
extern const oc_pass oc_pass_self_reference;
extern const oc_pass oc_pass_duplicate_condition;
extern const oc_pass oc_pass_unparen_assign_cond;
extern const oc_pass oc_pass_insecure_api;
extern const oc_pass oc_pass_commented_out_code;
extern const oc_pass oc_pass_stale_doc_param;
extern const oc_pass oc_pass_missing_doc_export;
extern const oc_pass oc_pass_deep_nesting;
extern const oc_pass oc_pass_long_param_list;
extern const oc_pass oc_pass_cognitive_complexity;
/* SPRINT-30: OC025-OC036 (W2 lands the comparison tier OC025-OC029;
 * the structure and scope/file tiers arrive with their waves). */
extern const oc_pass oc_pass_identical_operands;
extern const oc_pass oc_pass_bool_ternary;
extern const oc_pass oc_pass_literal_condition;
extern const oc_pass oc_pass_bool_compare;
extern const oc_pass oc_pass_float_equality;
/* SPRINT-30 W3: the structure tier (OC030-OC032). */
extern const oc_pass oc_pass_empty_block;
extern const oc_pass oc_pass_identical_branches;
extern const oc_pass oc_pass_switch_default;
/* SPRINT-30 W4: the scope and file tier (OC033-OC036). */
extern const oc_pass oc_pass_unused_local;
extern const oc_pass oc_pass_shadowed_local;
extern const oc_pass oc_pass_duplicate_import;
extern const oc_pass oc_pass_duplicate_string;
/* SPRINT-31 W2: the proven-state tier (OC037/OC038). */
extern const oc_pass oc_pass_proven_null;
extern const oc_pass oc_pass_dead_store;
/* SPRINT-31 W3: the structure facts (OC039/OC040). */
extern const oc_pass oc_pass_switch_fallthrough;
extern const oc_pass oc_pass_assign_in_arg;
/* SPRINT-32 W2: the naming tier (OC041). */
extern const oc_pass oc_pass_ident_convention;

#endif /* OC_PASSES_H */
