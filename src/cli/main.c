#include "oc/cli.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "oc/baseline.h"
#include "oc/compat.h"
#include "oc/coverage.h"
#include "oc/discover.h"
#include "oc/dup.h"
#include "oc/finding.h"
#include "oc/gate.h"
#include "oc/graph.h"
#include "oc/imports.h"
#include "oc/json.h"
#include "oc/lsp.h"
#include "oc/mcp.h"
#include "oc/mutate.h"
#include "oc/occonfig.h"
#include "oc/pack.h"
#include "oc/parser.h"
#include "oc/pass.h"
#include "oc/report.h"
#include "oc/reportdiff.h"
#include "oc/roadmap.h"
#include "oc/rulecard.h"
#include "oc/scan.h"
#include "oc/spine.h"
#include "oc/surface.h"
#include "oc/triage.h"

/* SPRINT-30 W4 dogfood: the repeated literals this file's gate named. */
static const char *const MSG_OMNICHECK_ERROR_S_N = "omnicheck: error: %s\n";
static const char *const MSG_OMNICHECK_OUT_MEMORY_RECORDING_DEFAULT =
    "omnicheck: out of memory recording default path";

/*
 * OmniCheck CLI (working name; see docs/SPRINT-0.md for sprint scope).
 *
 * Commands:
 *   oc check [paths...]   analyze files, emit deterministic JSON report
 *   oc graph [paths...]   dump the unified graph as JSON
 *   oc packs              list loaded language packs as JSON
 *
 * Exit codes: 0 = clean, 1 = findings at/above --fail-on, 2 = tool error
 * or files that did not parse cleanly (see parse_errors in the report).
 */

static void print_usage_commands(FILE *out) {
    /* The command + options block (SPRINT-28 split: the usage
     * outgrew the 60-line gate; the tail is the second fprintf). */
    fprintf(out,
            "omnicheck %s -- deterministic multi-language static analysis\n"
            "\n"
            "Usage:\n"
            "  oc check [paths...] [options]\n"
            "  oc graph [paths...] [--packs-dir DIR] [--coverage FILE]...\n"
            "  oc packs [--packs-dir DIR]\n"
            "  oc lsp [--packs-dir DIR] [--config K=V]      LSP 3.17 server over stdio\n"
            "  oc mcp [--packs-dir DIR] [--config K=V]      MCP tools server over stdio\n"
            "  oc compat --baseline DIR --current DIR       breaking-change gate (WBS 4.6)\n"
            "  oc diff --baseline R1.json --current R2.json introduced/resolved/persistent\n"
            "      report diff by fingerprint; --semantic adds advisory kernel scores (T3)\n"
            "  oc brain create|record|advise|merge|info|entries|discard|reset|save\n"
            "      advisory experience memory (T4)\n"
            "  oc gate [paths...] [check flags]   the decision ledger (SPRINT-28)\n"
            "      double-scan determinism + spine replay + receipt verification\n"
            "  oc suppress add --report R --fingerprint FP --reason TEXT\n"
            "      dismissal receipt into the spine store (SPRINT-28)\n"
            "  oc explain <ID> | --list [--format json|human]\n"
            "      the rule cards: what / why / how to fix (SPRINT-29)\n"
            "  oc init [--preset strict|balanced|legacy] [--force]  the starter config\n"
            "  oc baseline [paths...] --out FILE   write the ratchet artifact (SPRINT-29;\n"
            "      check/gate --baseline F gate on NEW findings only, fail-closed)\n"
            "  oc pin create --request JSON [--class C]   decision pin (T5)\n"
            "  oc pin replay --id PIN | oc replay --id PIN  replay per REPLAY.md\n"
            "  oc pin list                                  deterministic listing\n"
            "  oc mutate [paths...] --test-cmd CMD          mutation engine (WBS 4.5)\n"
            "  oc --version | --help\n"
            "\n"
            "Options:\n"
            "  --packs-dir DIR   language pack directory (default: $OC_PACKS_DIR or ./packs)\n"
            "  --config K=V      pass option, e.g. --config OC001.max_lines=40\n"
            "  --triage          enable the OmniDecide rank-only sidecar (fail-open)\n"
            "  --triage-embedded run triage with the in-process embedded kernel\n"
            "                    (byte-identical protocol-v0; the sidecar keeps\n"
            "                    absolute precedence when OC_OMNIDECIDE_BIN is set)\n"
            "  --triage-explain  attach the 9 kernel rationale channels per\n"
            "                    finding (requires --triage-embedded; fail-open)\n"
            "  --triage-brain    consult the brain memory for advisory\n"
            "  --spine-gate      dismiss receipts annotate + gate the exit code\n"
            "  --spine-file F    spine store override (.oc-spine.json default)\n"
            "  --baseline F      the ratchet artifact: baselined findings skip the\n"
            "                    exit policy (check) or fail the gate on a NEW\n"
            "                    finding (SPRINT-29; missing/corrupt F fails closed)\n"
            "  --out FILE        the baseline artifact destination (oc baseline)\n"
            "                    experience-adjusted ranks (fail-open)\n"
            "  --fail-on LEVEL   info|warn|error (default warn) exit-1 threshold\n"
            "  --format FMT      json|human|llm|sarif (default json; llm = kernel-minified\n"
            "                    Markdown, T6; sarif = the reproducible SARIF 2.1.0, SPRINT-29)\n"
            "  (scan inputs and kernel resources: see below)\n"
            "\n",
            OC_VERSION_STRING);
}

static void print_usage(FILE *out) {
    print_usage_commands(out);
    fprintf(out, "scan inputs and kernel resources:\n"
                 "  --coverage FILE   compose a coverage report (Istanbul, V8 or coverage.py\n"
                 "                    JSON, go test -coverprofile text); repeatable;\n"
                 "                    enables OC007 and graph coverage\n"
                 "                    fields plus the CRAP leaderboard\n"
                 "  --osv-snapshot FILE  vendored OSV snapshot for OC009 dep-vuln\n"
                 "  --triage-lexicon FILE  kernel lexicon pack for triage (repeatable;\n"
                 "                    sha256 recorded in the report; a kernel refusal\n"
                 "                    is loud)\n"
                 "  --triage-model FILE    kernel scoring-model file (128-byte v1);\n"
                 "                    sha256 recorded; a kernel refusal is loud\n"
                 "\n"
                 "mutate options:\n"
                 "  --test-cmd CMD    suite command run per mutant (required)\n"
                 "  --timeout S       per-mutant timeout in seconds (default 30)\n"
                 "  --cache FILE      per-mutant verdict cache (content-hash keyed)\n"
                 "  --max-mutants N   cap executed mutants (0 = all; default 0)\n"
                 "\n"
                 "Exit codes: 0 clean, 1 findings >= threshold (check) or BREAKING\n"
                 "            (compat) or surviving mutants (mutate),\n"
                 "            2 tool error or file(s) that failed to parse cleanly.\n");
}

static int fail_with_status(const oc_status *st) {
    if (st && st->msg[0])
        fprintf(stderr, MSG_OMNICHECK_ERROR_S_N, st->msg);
    else
        fprintf(stderr, MSG_OMNICHECK_ERROR_S_N, st ? oc_code_str(st->code) : "unknown");
    return 2;
}

/* --------------------------------------------------------------- report */

typedef struct check_options {
    const char *packs_dir;
    int want_triage;
    int want_triage_embedded;
    int want_triage_explain;
    int want_triage_brain;
    int want_spine_gate;
    const char *spine_file;
    const char *const *triage_lexicons;
    size_t n_triage_lexicons;
    const char *triage_model;
    oc_severity fail_on;
    oc_config cfg;
    const char *const *paths;
    size_t n_paths;
    const char *const *coverage;
    size_t n_coverage;
    const char *osv_snapshot;
    const char *format; /* "json" | "human" */
    /* SPRINT-29 D: the baseline ratchet artifact (from --baseline; NULL
     * = off). The exit-code policy skips only baselined findings. */
    const char *baseline_file;
    /* SPRINT-29 D: the baseline artifact destination (oc baseline --out). */
    const char *out_path;
    /* SPRINT-29 B: which options the command line EXPLICITLY set (the
     * project config fills only the gaps -- the explicit flag wins). */
    int packs_dir_set;
    int fail_on_set;
} check_options;

/* (SPRINT-26) Maps the CLI check options onto the shared scan pipeline
 * options (the pipeline lives in oc_scan_run, shared with the LSP and
 * MCP servers). Pure field motion. */
static void check_options_to_scan(const check_options *opt, oc_scan_options *sopt) {
    memset(sopt, 0, sizeof(*sopt));
    sopt->packs_dir = opt->packs_dir;
    sopt->paths = opt->paths;
    sopt->n_paths = opt->n_paths;
    sopt->coverage = opt->coverage;
    sopt->n_coverage = opt->n_coverage;
    sopt->osv_snapshot = opt->osv_snapshot;
    sopt->cfg = &opt->cfg;
    sopt->want_triage = opt->want_triage;
    sopt->want_triage_embedded = opt->want_triage_embedded;
    sopt->want_triage_explain = opt->want_triage_explain;
    sopt->want_triage_brain = opt->want_triage_brain;
    sopt->want_spine_gate = opt->want_spine_gate;
    sopt->spine_file = opt->spine_file;
    sopt->baseline_file = opt->baseline_file;
    sopt->triage_lexicons = opt->triage_lexicons;
    sopt->n_triage_lexicons = opt->n_triage_lexicons;
    sopt->triage_model = opt->triage_model;
}

/* (SPRINT-26) Renders the scan result in the requested format and
 * returns the format's own exit-code contribution (json/human leave it
 * 0 -- the caller applies the shared exit-code precedence below).
 * --format llm refuses loud without the embedded kernel: returns the
 * REFUSED sentinel (-1, never a real exit code) so the caller can fail
 * before the precedence block, byte-identically to the inline form. */
#define CHECK_RENDER_REFUSED (-1)
/* (SPRINT-28) The gate-aware severity ceiling: with the spine gate
 * applied, findings whose suppression receipt VERIFIED are skipped in
 * the --fail-on computation; unverified or refused receipts count.
 * Without the gate this is exactly oc_findings_max_severity. */
static oc_severity check_gate_max_severity(const oc_scan_result *res) {
    if (!res->spine.applied && !res->baseline.applied)
        return oc_findings_max_severity(&res->findings);
    oc_severity max = OC_SEV_INFO;
    for (size_t i = 0; i < res->findings.n; i++) {
        const oc_finding *f = &res->findings.items[i];
        if (f->suppressed && f->suppression_verified)
            continue; /* a verified dismissal receipt (SPRINT-28) */
        if (f->in_baseline)
            continue; /* baselined: not new, not the ratchet's business */
        if (f->severity > max)
            max = f->severity;
    }
    return max;
}

static int check_render(const check_options *opt, const oc_scan_result *res) {
    if (strcmp(opt->format, "human") == 0) {
        oc_report_write_human(stdout, res);
        return 0;
    }
    if (strcmp(opt->format, "sarif") == 0) {
        /* SPRINT-29 C: SARIF 2.1.0; the shared exit-code precedence
         * applies exactly as for json (render returns 0). */
        oc_report_write_sarif(stdout, res);
        return 0;
    }
    if (strcmp(opt->format, "llm") == 0) {
        /* T6: kernel-minified Markdown with token estimates. An explicit
         * request on a build without the embedded kernel refuses loud. */
        if (!oc_report_llm_available())
            return CHECK_RENDER_REFUSED;
        oc_report_write_llm(stdout, res);
        /* Same exit-code policy as the JSON render below. */
        if (res->n_parse_errors > 0)
            return 2;
        if (res->findings.n > 0 && check_gate_max_severity(res) >= opt->fail_on)
            return 1;
        return 0;
    }
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_report_write_json(&w, res);
    if (w.buf.data)
        fputs(w.buf.data, stdout);
    fputc('\n', stdout);
    oc_jsonw_destroy(&w);
    return 0;
}

static int cmd_check(const check_options *opt, oc_status *st) {
    /* Sprint 4: the pipeline lives in oc_scan_run (shared with the LSP
     * and MCP servers); this command renders the result and applies the
     * exit-code policy. Byte output is unchanged. */
    oc_scan_options sopt;
    check_options_to_scan(opt, &sopt);

    oc_scan_result res;
    memset(&res, 0, sizeof(res));
    if (oc_scan_run(&sopt, &res, st) != OC_OK)
        return fail_with_status(st);

    int exit_code = check_render(opt, &res);
    if (exit_code == CHECK_RENDER_REFUSED) {
        fprintf(stderr, "omnicheck: --format llm requires the embedded OmniDecide "
                        "kernel (rebuild with -DOC_EMBED_OMNIDECIDE=ON)\n");
        oc_scan_result_destroy(&res);
        return 2;
    }

    /* Exit-code precedence (BUG-1 fix): a run with unparsed files can never
     * report "clean" (0) or findings-only (1) -- partial analysis is a tool
     * honesty failure and dominates. M1 kill-switch criterion #2. */
    if (res.n_parse_errors > 0) {
        fprintf(stderr,
                "omnicheck: warning: %zu file(s) did not parse cleanly; "
                "findings cover only the parseable portions (see parse_errors)\n",
                res.n_parse_errors);
        exit_code = 2;
    } else if (res.findings.n > 0 && check_gate_max_severity(&res) >= opt->fail_on) {
        exit_code = 1;
    }

    oc_scan_result_destroy(&res);
    return exit_code;
}

/* ------------------------------------------------------------------- pin */

/* T5: `oc pin create|add|list|replay` + `oc replay --id`. The spine owns
 * decision semantics and ids; the store is OmniCheck's own document.
 * Own flag namespace: dispatches before the flat parser. */

/* (SPRINT-26) Consumes "--flag VALUE" for the pin/replay own-namespace
 * parsers: stores argv[i+1] into *out. Returns 0 when the value is
 * missing (the byte-identical per-flag message was already printed).
 * Same-shape arms call this one helper. */
static int ns_flag_value(int argc, char **argv, int *i, const char *missing_msg, const char **out) {
    if (*i + 1 >= argc) {
        fprintf(stderr, "omnicheck: %s\n", missing_msg);
        return 0;
    }
    *out = argv[++*i];
    return 1;
}

/* (SPRINT-26) The pin flag walk (--spine-file, --request, --class,
 * --id). Returns 0 on success, 2 on a bad argument (usage errors print
 * their exact byte-identical message). */
static int pin_parse_flags(int argc, char **argv, const char **spine_file, const char **request,
                           const char **cls, const char **id, int *all) {
    for (int i = 3; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--spine-file") == 0) {
            if (!ns_flag_value(argc, argv, &i, "--spine-file requires a path", spine_file))
                return 2;
        } else if (strcmp(a, "--request") == 0) {
            if (!ns_flag_value(argc, argv, &i, "--request requires a JSON document", request))
                return 2;
        } else if (strcmp(a, "--class") == 0) {
            if (!ns_flag_value(argc, argv, &i, "--class requires exact|semantic|foreign", cls))
                return 2;
        } else if (strcmp(a, "--id") == 0) {
            if (!ns_flag_value(argc, argv, &i, "--id requires a pin id", id))
                return 2;
        } else if (strcmp(a, "--all") == 0) {
            *all = 1;
        } else {
            fprintf(stderr, "omnicheck: unexpected pin argument '%s'\n", a);
            return 2;
        }
    }
    return 0;
}

/* (SPRINT-26) The pin dispatch (subcommand already validated by
 * cmd_pin): list / replay / create ("add" alias resolved upstream). */
static int pin_dispatch(const char *sub, const char *spine_file, const char *request,
                        const char *cls, const char *id, oc_status *st) {
    if (strcmp(sub, "list") == 0)
        return oc_spine_cmd_list(spine_file, stdout, st) == OC_OK ? 0 : 2;
    if (strcmp(sub, "replay") == 0) {
        int verdict = 0;
        oc_code rc = oc_spine_cmd_replay(spine_file, id, stdout, &verdict, st);
        if (rc != OC_OK)
            return 2;
        return verdict; /* 0 = exact/semantic/foreign, 1 = mismatch */
    }
    if (!request) {
        fprintf(stderr, "omnicheck: pin create requires --request '{\"primitive\":...}'\n");
        return 2;
    }
    return oc_spine_cmd_add(spine_file, request, cls ? cls : "exact", stdout, st) == OC_OK ? 0 : 2;
}

static int cmd_pin(int argc, char **argv, oc_status *st) {
    /* oc pin create --request JSON [--class C] [--spine-file F]
       oc pin list [--spine-file F]
       oc pin replay --id PIN_ID [--spine-file F]  (the create alias
       "add" is accepted for compatibility with the reference generation) */
    const char *sub = (argc >= 3) ? argv[2] : NULL;
    const char *spine_file = NULL, *request = NULL, *cls = NULL, *id = NULL;
    int all = 0;
    if (!sub || (strcmp(sub, "add") != 0 && strcmp(sub, "create") != 0 &&
                 strcmp(sub, "list") != 0 && strcmp(sub, "replay") != 0)) {
        fprintf(stderr, "omnicheck: pin requires a subcommand: create|replay|list\n");
        return 2;
    }
    if (pin_parse_flags(argc, argv, &spine_file, &request, &cls, &id, &all) != 0)
        return 2;
    if (strcmp(sub, "replay") == 0 && all) {
        int verdict = 0;
        oc_code rc = oc_spine_cmd_replay_all(spine_file, stdout, &verdict, st);
        if (rc != OC_OK)
            return 2;
        return verdict;
    }
    return pin_dispatch(sub, spine_file, request, cls, id, st);
}

static int cmd_replay(int argc, char **argv, oc_status *st) {
    /* oc replay --id PIN_ID [--spine-file F] */
    const char *spine_file = NULL, *id = NULL;
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--spine-file") == 0) {
            if (!ns_flag_value(argc, argv, &i, "--spine-file requires a path", &spine_file))
                return 2;
        } else if (strcmp(a, "--id") == 0) {
            if (!ns_flag_value(argc, argv, &i, "--id requires a pin id", &id))
                return 2;
        } else {
            fprintf(stderr, "omnicheck: unexpected replay argument '%s'\n", a);
            return 2;
        }
    }
    int verdict = 0;
    oc_code rc = oc_spine_cmd_replay(spine_file, id, stdout, &verdict, st);
    if (rc != OC_OK)
        return 2;
    return verdict; /* 0 = exact/semantic/foreign, 1 = mismatch */
}

/* ------------------------------------------------------------------ brain */

/* T4: `oc brain` subcommand dispatcher. Explicit commands fail loud
 * (they are the human interface, not pipeline components). */

/* (SPRINT-28) The merge path triple (one struct keeps every brain
 * signature inside the max-params gate). */
typedef struct {
    const char *left;
    const char *right;
    const char *out;
} brain_merge_args;

/* (SPRINT-26) The brain subcommand roster. */
static const char *const BRAIN_SUBS[] = {"create",  "record",  "advise", "info", "merge",
                                         "entries", "discard", "reset",  "save"};

/* (SPRINT-26) `sub` membership in the brain subcommand roster (NULL is
 * never known -- the caller prints the roster on failure). */
static int brain_sub_known(const char *sub) {
    for (size_t k = 0; k < sizeof(BRAIN_SUBS) / sizeof(*BRAIN_SUBS); k++)
        if (sub && strcmp(sub, BRAIN_SUBS[k]) == 0)
            return 1;
    return 0;
}

/* (SPRINT-26) Parses one --index value with the strict strtol gate
 * (ERANGE / trailing junk / negative all refuse). Returns 0 when the
 * value is acceptable. */
static int brain_parse_index(const char *arg, long *index) {
    char *end = NULL;
    errno = 0;
    *index = strtol(arg, &end, 10);
    if (errno == ERANGE || !end || end == arg || *end != '\0' || *index < 0)
        return 0;
    return 1;
}

/* (SPRINT-26) The --index arm: missing value and malformed value carry
 * their two distinct byte-identical messages. */
static int brain_parse_index_arg(int argc, char **argv, int *i, long *index, int *have_index) {
    const char *arg = NULL;
    if (!ns_flag_value(argc, argv, i, "--index requires a number", &arg))
        return 2;
    if (!brain_parse_index(arg, index)) {
        fprintf(stderr, "omnicheck: --index requires a non-negative number\n");
        return 2;
    }
    *have_index = 1;
    return 0;
}

/* (SPRINT-26/28) One brain value-flag arm, table-driven: the flag name,
 * its byte-identical message and the value target. Returns 1 = matched
 * and consumed, 0 = not this flag, 2 = malformed value. */
typedef struct brain_flag_spec {
    const char *flag;
    const char *message;
    const char **target;
} brain_flag_spec;

static int brain_parse_value_flag(int argc, char **argv, int *i, const char *a,
                                  const brain_flag_spec *specs, size_t n_specs) {
    for (size_t k = 0; k < n_specs; k++) {
        if (strcmp(a, specs[k].flag) != 0)
            continue;
        return ns_flag_value(argc, argv, i, specs[k].message, specs[k].target) ? 1 : 2;
    }
    return 0;
}

/* (SPRINT-28) The merge-flag arms of the brain walk (one tri-state
 * helper keeps brain_parse_flags inside the complexity gate): 1 =
 * handled, 0 = not a merge flag, 2 = malformed value. */
static int brain_parse_merge_flag(int argc, char **argv, int *i, const char *a,
                                  brain_merge_args *merge) {
    if (strcmp(a, "--left") == 0)
        return ns_flag_value(argc, argv, i, "--left requires a path", &merge->left) ? 1 : 2;
    if (strcmp(a, "--right") == 0)
        return ns_flag_value(argc, argv, i, "--right requires a path", &merge->right) ? 1 : 2;
    if (strcmp(a, "--out") == 0)
        return ns_flag_value(argc, argv, i, "--out requires a path", &merge->out) ? 1 : 2;
    return 0;
}

/* (SPRINT-26) The brain flag walk (--brain-file, --report,
 * --fingerprint, --outcome, --index, and the SPRINT-28 merge triple
 * --left/--right/--out): every arm consumes its value and the walk
 * CONTINUES (a flag never short-circuits the remaining arguments).
 * Returns 0 on success, 2 on a bad argument. */
static int brain_parse_flags(int argc, char **argv, const char **brain_file, const char **report,
                             const char **fp, const char **outcome, long *index, int *have_index,
                             brain_merge_args *merge) {
    const brain_flag_spec specs[] = {
        {"--brain-file", "--brain-file requires a path", brain_file},
        {"--report", "--report requires a path", report},
        {"--fingerprint", "--fingerprint requires a value", fp},
        {"--outcome", "--outcome requires accepted|fixed|dismissed", outcome},
    };
    for (int i = 3; i < argc; i++) {
        const char *a = argv[i];
        int vrc = brain_parse_value_flag(argc, argv, &i, a, specs, 4);
        if (vrc == 2)
            return 2;
        if (vrc == 1)
            continue;
        int mrc = brain_parse_merge_flag(argc, argv, &i, a, merge);
        if (mrc == 2)
            return 2;
        if (mrc == 1)
            continue;
        if (strcmp(a, "--index") == 0) {
            if (brain_parse_index_arg(argc, argv, &i, index, have_index) != 0)
                return 2;
            continue;
        }
        fprintf(stderr, "omnicheck: unexpected brain argument '%s'\n", a);
        return 2;
    }
    return 0;
}

/* (SPRINT-26) The brain dispatch arms (subcommand already validated by
 * cmd_brain): the five store commands, then discard / advise / record
 * with their per-command argument gates. */
static int brain_dispatch_store(const char *sub, const char *brain_file, oc_status *st) {
    if (strcmp(sub, "create") == 0)
        return oc_brain_cmd_create(brain_file, stdout, st) == OC_OK ? 0 : 2;
    if (strcmp(sub, "info") == 0)
        return oc_brain_cmd_info(brain_file, stdout, st) == OC_OK ? 0 : 2;
    if (strcmp(sub, "entries") == 0)
        return oc_brain_cmd_entries(brain_file, stdout, st) == OC_OK ? 0 : 2;
    if (strcmp(sub, "reset") == 0)
        return oc_brain_cmd_reset(brain_file, stdout, st) == OC_OK ? 0 : 2;
    if (strcmp(sub, "save") == 0)
        return oc_brain_cmd_save(brain_file, stdout, st) == OC_OK ? 0 : 2;
    return -1; /* not a store command */
}

static int brain_dispatch_discard(const char *brain_file, long index, int have_index,
                                  oc_status *st) {
    if (!have_index) {
        fprintf(stderr, "omnicheck: brain discard requires --index N (see 'oc brain "
                        "entries')\n");
        return 2;
    }
    return oc_brain_cmd_discard(brain_file, index, stdout, st) == OC_OK ? 0 : 2;
}

static int brain_dispatch_advise(const char *brain_file, const char *report, oc_status *st) {
    if (!report) {
        fprintf(stderr, "omnicheck: brain advise requires --report REPORT.json\n");
        return 2;
    }
    return oc_brain_cmd_advise(brain_file, report, stdout, st) == OC_OK ? 0 : 2;
}

static int brain_dispatch_record(const char *brain_file, const char *report, const char *fp,
                                 const char *outcome, oc_status *st) {
    if (!report || !fp || !outcome) {
        fprintf(stderr, "omnicheck: brain record requires --report REPORT.json "
                        "--fingerprint FP --outcome accepted|fixed|dismissed\n");
        return 2;
    }
    return oc_brain_cmd_record(brain_file, report, fp, outcome, stdout, st) == OC_OK ? 0 : 2;
}

/* (SPRINT-28) The merge arm: all three paths required (the deeper
 * distinctness gate lives in oc_brain_cmd_merge). */
static int brain_dispatch_merge(const brain_merge_args *m, oc_status *st) {
    if (!m->left || !m->right || !m->out) {
        fprintf(stderr, "omnicheck: brain merge requires --left A --right B --out C\n");
        return 2;
    }
    return oc_brain_cmd_merge(m->left, m->right, m->out, stdout, st) == OC_OK ? 0 : 2;
}

/* (SPRINT-26) The brain dispatch chain: store commands first, then the
 * argument-carrying arms (discard / advise / record / merge). */
static int brain_dispatch(const char *sub, const char *brain_file, const char *report,
                          const char *fp, const char *outcome, long index, int have_index,
                          const brain_merge_args *merge, oc_status *st) {
    int store_rc = brain_dispatch_store(sub, brain_file, st);
    if (store_rc >= 0)
        return store_rc;
    if (strcmp(sub, "discard") == 0)
        return brain_dispatch_discard(brain_file, index, have_index, st);
    if (strcmp(sub, "advise") == 0)
        return brain_dispatch_advise(brain_file, report, st);
    if (strcmp(sub, "merge") == 0)
        return brain_dispatch_merge(merge, st);
    /* record */
    return brain_dispatch_record(brain_file, report, fp, outcome, st);
}

static int cmd_brain(int argc, char **argv, oc_status *st) {
    const char *sub = (argc >= 3) ? argv[2] : NULL;
    const char *brain_file = NULL, *report = NULL, *fp = NULL, *outcome = NULL;
    brain_merge_args merge = {NULL, NULL, NULL};
    long index = -1;
    int have_index = 0;
    if (!brain_sub_known(sub)) {
        fprintf(stderr, "omnicheck: brain requires a subcommand: "
                        "create|record|advise|merge|info|entries|discard|reset|save\n");
        return 2;
    }
    if (brain_parse_flags(argc, argv, &brain_file, &report, &fp, &outcome, &index, &have_index,
                          &merge) != 0)
        return 2;
    return brain_dispatch(sub, brain_file, report, fp, outcome, index, have_index, &merge, st);
}

/* SPRINT-28: `oc roadmap` -- the experience-weighted fix order (U5).
 * Own-namespace early dispatch; the brain/churn inputs are explicit
 * flags (pinned artifacts, never environment reads). */
static int cmd_roadmap(int argc, char **argv, oc_status *st) {
    const char *report = NULL, *brain_file = NULL, *churn = NULL, *explain = NULL;
    const brain_flag_spec specs[] = {
        {"--report", "--report requires a path", &report},
        {"--brain-file", "--brain-file requires a path", &brain_file},
        {"--churn-file", "--churn-file requires a path", &churn},
        {"--explain", "--explain requires an item number", &explain},
    };
    long explain_index = -1;
    for (int i = 2; i < argc; i++) {
        int vrc = brain_parse_value_flag(argc, argv, &i, argv[i], specs, 4);
        if (vrc == 2)
            return 2;
        if (vrc == 1)
            continue;
        fprintf(stderr, "omnicheck: unexpected roadmap argument '%s'\n", argv[i]);
        return 2;
    }
    if (!report || !report[0]) {
        fprintf(stderr, "omnicheck: roadmap requires --report REPORT.json\n");
        return 2;
    }
    if (explain) {
        char *end = NULL;
        errno = 0;
        explain_index = strtol(explain, &end, 10);
        if (errno == ERANGE || !end || end == explain || *end != '\0' || explain_index < 1) {
            fprintf(stderr, "omnicheck: --explain requires a positive item number\n");
            return 2;
        }
    }
    return oc_roadmap_cmd_run(report, brain_file, churn, explain_index, stdout, st) == OC_OK ? 0
                                                                                             : 2;
}

/* SPRINT-28: `oc suppress add` -- the dismissal receipt (the spine owns
 * the semantics; the CLI owns the argument gate). Own-namespace early
 * dispatch like pin/replay/brain. */
static int cmd_suppress(int argc, char **argv, oc_status *st) {
    const char *sub = (argc >= 3) ? argv[2] : NULL;
    const char *report = NULL, *fp = NULL, *reason = NULL, *spine_file = NULL;
    if (!sub || strcmp(sub, "add") != 0) {
        fprintf(stderr, "omnicheck: suppress requires a subcommand: add\n");
        return 2;
    }
    const brain_flag_spec specs[] = {
        {"--report", "--report requires a path", &report},
        {"--fingerprint", "--fingerprint requires a value", &fp},
        {"--reason", "--reason requires text", &reason},
        {"--spine-file", "--spine-file requires a path", &spine_file},
    };
    for (int i = 3; i < argc; i++) {
        int vrc = brain_parse_value_flag(argc, argv, &i, argv[i], specs, 4);
        if (vrc == 2)
            return 2;
        if (vrc == 1)
            continue;
        fprintf(stderr, "omnicheck: unexpected suppress argument '%s'\n", argv[i]);
        return 2;
    }
    if (!report || !fp || !reason) {
        fprintf(stderr, "omnicheck: suppress add requires --report REPORT.json "
                        "--fingerprint FP --reason TEXT\n");
        return 2;
    }
    return oc_spine_cmd_suppress_add(spine_file, report, fp, reason, stdout, st) == OC_OK ? 0 : 2;
}

/* (SPRINT-29) The JSON card render (one card object per oc_jsonw call). */
static void explain_write_card_json(oc_jsonw *w, const oc_rulecard *card) {
    const oc_pass *pass = oc_pass_lookup(card->id);
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "id");
    oc_jsonw_str(w, card->id);
    oc_jsonw_key(w, "name");
    oc_jsonw_str(w, pass ? pass->name : NULL);
    oc_jsonw_key(w, "severity");
    oc_jsonw_str(w, pass ? oc_severity_str(pass->default_severity) : NULL);
    oc_jsonw_key(w, "description");
    oc_jsonw_str(w, pass ? pass->description : NULL);
    oc_jsonw_key(w, "what");
    oc_jsonw_str(w, card->what);
    oc_jsonw_key(w, "why");
    oc_jsonw_str(w, card->why);
    oc_jsonw_key(w, "fix");
    oc_jsonw_str(w, card->fix);
    oc_jsonw_obj_end(w);
}

/* (SPRINT-29) The explain argument gate: --list, --format json|human, at
 * most one rule id; anything else refuses loud with a byte-stable
 * message. Returns 0 on success, 2 on a usage error. */
static int explain_parse_args(int argc, char **argv, const char **id, int *want_list,
                              int *want_json) {
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--list") == 0) {
            *want_list = 1;
            continue;
        }
        if (strcmp(a, "--format") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "omnicheck: --format requires a value\n");
                return 2;
            }
            a = argv[++i];
            if (strcmp(a, "json") == 0) {
                *want_json = 1;
                continue;
            }
            if (strcmp(a, "human") == 0) {
                *want_json = 0;
                continue;
            }
            fprintf(stderr, "omnicheck: unknown explain format '%s' (json|human)\n", a);
            return 2;
        }
        if (a[0] == '-' && a[1] != '\0') {
            fprintf(stderr, "omnicheck: unknown explain option '%s'\n", a);
            return 2;
        }
        if (*id) {
            fprintf(stderr, "omnicheck: explain takes exactly one rule id\n");
            return 2;
        }
        *id = a;
    }
    if (*want_list && *id) {
        fprintf(stderr, "omnicheck: --list takes no rule id\n");
        return 2;
    }
    if (!*want_list && !*id) {
        fprintf(stderr, "omnicheck: explain requires a rule id (OC001..OC024) or --list\n");
        return 2;
    }
    return 0;
}

/* (SPRINT-29) The human card render. */
static void explain_write_card_human(const oc_rulecard *card, const oc_pass *pass) {
    printf("%s %s -- default severity: %s\n", card->id, pass->name,
           oc_severity_str(pass->default_severity));
    printf("  %s\n", pass->description);
    printf("  WHAT: %s\n", card->what);
    printf("  WHY: %s\n", card->why);
    printf("  HOW TO FIX: %s\n", card->fix);
}

/* (SPRINT-29) The card walk: --list selects every card, otherwise the
 * one rule id. JSON wraps the selected cards in the one rulecard
 * document; both renders are byte-deterministic. An unselected id (no
 * card matched) refuses loud, and so does a card naming no registered
 * rule (a build-data bug, never silenced). */
static int explain_emit(const char *id, int want_list, int want_json) {
    size_t n_cards = 0;
    const oc_rulecard *cards = oc_rulecard_all(&n_cards);
    if (want_json)
        printf("{\"schema\":\"omnicheck.rulecard/v0\",\"tool\":\"omnicheck\","
               "\"version\":\"%s\",\"cards\":[",
               OC_VERSION_STRING);
    int emitted = 0;
    for (size_t i = 0; i < n_cards; i++) {
        const oc_rulecard *card = &cards[i];
        if (!want_list && strcmp(card->id, id) != 0)
            continue;
        const oc_pass *pass = oc_pass_lookup(card->id);
        if (!pass) {
            fprintf(stderr, "omnicheck: rule card '%s' names no registered rule\n", card->id);
            return 2;
        }
        if (want_json) {
            if (emitted)
                putchar(',');
            oc_jsonw w;
            oc_jsonw_init(&w);
            explain_write_card_json(&w, card);
            fputs(w.buf.data, stdout);
            oc_jsonw_destroy(&w);
        } else {
            explain_write_card_human(card, pass);
        }
        emitted = 1;
    }
    if (want_json)
        printf("]}\n");
    if (!emitted)
        fprintf(stderr, "omnicheck: unknown rule id '%s' (try: oc explain --list)\n", id);
    return emitted ? 0 : 2;
}

/* SPRINT-29 A: `oc explain` -- the rule cards (own-namespace early
 * dispatch; the command carries its own --format). The registry owns
 * id/name/severity/description; the card table owns what/why/fix.
 * Unknown ids and flags refuse loud; --list emits the full table in
 * registry order; both renders are byte-deterministic. */
static int cmd_explain(int argc, char **argv, oc_status *st) {
    (void)st; /* every refusal is a byte-stable fprintf, no status text */
    const char *id = NULL;
    int want_list = 0;
    int want_json = 0;
    int prc = explain_parse_args(argc, argv, &id, &want_list, &want_json);
    if (prc != 0)
        return prc;
    return explain_emit(id, want_list, want_json);
}

/* ----------------------------------------------------------------- graph */

/* (SPRINT-26) The graph command's arena-rooted pipeline state. The
 * init/destroy pairs preserve the original construction and teardown
 * order (arena -> graph -> vecs -> coverage -> packs; reverse on
 * destroy with the parser freed between graph and arena). */
typedef struct graph_ctx {
    oc_arena arena;
    oc_graph graph;
    oc_path_vec files;
    oc_import_vec imports;
    oc_bind_vec binds;
    oc_export_vec exports;
    oc_hint_vec hints;
    oc_coverage cov;
    oc_pack_set packs;
    oc_parser *parser;
    size_t parse_error_files; /* init before any goto cleanup */
} graph_ctx;

static void graph_ctx_init(graph_ctx *g) {
    oc_arena_init(&g->arena);
    oc_graph_init(&g->graph, &g->arena);
    oc_paths_init(&g->files);
    oc_imports_init(&g->imports);
    oc_surface_binds_init(&g->binds);
    oc_surface_exports_init(&g->exports);
    oc_surface_hints_init(&g->hints);
    oc_coverage_init(&g->cov);
    oc_packs_init(&g->packs, &g->arena);
    g->parser = NULL;
    g->parse_error_files = 0;
}

static void graph_ctx_destroy(graph_ctx *g) {
    oc_surface_exports_destroy(&g->exports);
    oc_surface_binds_destroy(&g->binds);
    oc_surface_hints_destroy(&g->hints);
    oc_coverage_destroy(&g->cov);
    oc_imports_destroy(&g->imports);
    oc_packs_destroy(&g->packs);
    oc_paths_destroy(&g->files);
    oc_graph_destroy(&g->graph);
    oc_parser_free(g->parser);
    oc_arena_destroy(&g->arena);
}

/* (SPRINT-26) The per-file parse loop: pack match, read, header routing
 * (SPRINT-21: one routing decision per file everywhere -- the scan's
 * grammar choice is authoritative, so `oc graph` edges agree with
 * `oc check`), parse into the graph, count files with parse errors.
 * Returns 0 on the first pipeline failure (status set; the caller fails
 * loud and runs the shared cleanup). */
/* (SPRINT-27 W6) the per-file parse loop takes the graph context as one
 * struct (the OC023 self-scan finding): every field it threads is a
 * graph_ctx member already. */
static int graph_parse_files(graph_ctx *g, oc_status *st) {
    for (size_t i = 0; i < g->files.n; i++) {
        const oc_pack *pack = oc_packs_match_path(&g->packs, g->files.items[i]);
        if (!pack)
            continue;
        char *data = NULL;
        size_t len = 0;
        if (oc_read_file(g->files.items[i], &data, &len, st) != OC_OK)
            return 0;
        pack =
            oc_packs_route_source(&g->packs, g->files.items[i], data, len,
                                  (const char *const *)g->files.items, g->files.n, &g->arena, NULL);
        if (!pack) {
            free(data);
            continue;
        }
        oc_parser_input in;
        memset(&in, 0, sizeof(in));
        /* the graph consumes the same parse inputs as the scan: path,
         * source bytes and the routed pack's grammar */
        in.path = g->files.items[i];
        in.source = data;
        in.len = len;
        in.grammar = pack->grammar;
        oc_parse_out out;
        memset(&out, 0, sizeof(out));
        out.imports = &g->imports;
        out.binds = &g->binds;
        out.exports = &g->exports;
        out.hints = &g->hints;
        oc_code rc = oc_parser_parse_file(g->parser, &in, &g->graph, &out, st);
        free(data);
        if (rc != OC_OK)
            return 0;
        if (out.diag.had_error)
            g->parse_error_files++;
    }
    return 1;
}

static int cmd_graph(const char *packs_dir, const char *const *paths, size_t n_paths,
                     const char *const *coverage, size_t n_coverage, oc_status *st) {
    graph_ctx g;
    graph_ctx_init(&g);
    int exit_code = 0;

    if (oc_packs_load_dir(&g.packs, packs_dir, st) != OC_OK) {
        exit_code = fail_with_status(st);
        goto cleanup;
    }
    if (oc_discover_files(paths, n_paths, &g.packs, &g.arena, &g.files, NULL, st) != OC_OK) {
        exit_code = fail_with_status(st);
        goto cleanup;
    }
    g.parser = oc_parser_new(&g.arena, st);
    if (!g.parser) {
        exit_code = fail_with_status(st);
        goto cleanup;
    }
    if (!graph_parse_files(&g, st)) {
        exit_code = fail_with_status(st);
        goto cleanup;
    }

    long n_edges =
        oc_imports_resolve_ex_hints(&g.graph, &g.imports, &g.arena, paths, n_paths, &g.hints);
    if (n_edges < 0) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory resolving imports");
        exit_code = fail_with_status(st);
        goto cleanup;
    }

    if (n_coverage > 0 && oc_coverage_load(&g.cov, coverage, n_coverage, &g.arena, st) != OC_OK) {
        exit_code = fail_with_status(st);
        goto cleanup;
    }

    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_graph_write_json(&g.graph, n_coverage > 0 ? &g.cov : NULL, &w);
    if (w.buf.data)
        fputs(w.buf.data, stdout);
    fputc('\n', stdout);
    oc_jsonw_destroy(&w);

    if (g.parse_error_files > 0) {
        fprintf(stderr,
                "omnicheck: warning: %zu file(s) did not parse cleanly; "
                "the graph covers only the parseable portions\n",
                g.parse_error_files);
        exit_code = 2;
    }

cleanup:
    graph_ctx_destroy(&g);
    return exit_code;
}

/* ----------------------------------------------------------------- packs */

static int cmd_packs(const char *packs_dir, oc_status *st) {
    oc_arena arena;
    oc_arena_init(&arena);
    int exit_code = 0;

    oc_pack_set packs;
    oc_packs_init(&packs, &arena);
    if (oc_packs_load_dir(&packs, packs_dir, st) != OC_OK) {
        exit_code = fail_with_status(st);
        goto cleanup;
    }
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_packs_write_json(&packs, &w);
    if (w.buf.data)
        fputs(w.buf.data, stdout);
    fputc('\n', stdout);
    oc_jsonw_destroy(&w);

cleanup:
    oc_packs_destroy(&packs);
    oc_arena_destroy(&arena);
    return exit_code;
}

/* ------------------------------------------------------------------ main */

/* Appends one path to a dynamically grown array (BUGFIX N-1). The
 * previous fixed 256-slot array SILENTLY DROPPED every path past the
 * cap: `oc check f0 ... f300` analyzed 256 roots with no diagnostic at
 * all. Growth failures are reported loudly and abort with exit 2 --
 * never a silent truncation. */
static int push_path(const char ***paths, size_t *n, size_t *cap, const char *p) {
    if (*n == *cap) {
        size_t nc = *cap ? *cap * 2 : 16;
        const char **np = (const char **)realloc(*paths, nc * sizeof(*np));
        if (!np)
            return 0;
        *paths = np;
        *cap = nc;
    }
    (*paths)[(*n)++] = p;
    return 1;
}

/* (SPRINT-26) The flat parser's shared state: the check options plus the
 * repeatable-file arrays (fixed capacities; they travel with their
 * counts explicitly -- array parameters decay) and the per-command
 * scalars. cli_state_init keeps the original defaults (packs dir from
 * the environment, fail-on warn, json output). */
#define OC_CLI_MAX_COVERAGE 64
#define OC_CLI_MAX_LEXICONS 16

typedef struct cli_state {
    check_options opt;
    oc_projconf pc;     /* SPRINT-29 B: the discovered project config */
    const char **paths; /* dynamically grown (BUGFIX N-1) */
    size_t n_paths, paths_cap;
    const char *cov_files[OC_CLI_MAX_COVERAGE];
    size_t n_cov;
    const char *lex_files[OC_CLI_MAX_LEXICONS];
    size_t n_lex;
    const char *default_path;
    const char *opt_baseline, *opt_current, *opt_test_cmd, *opt_model, *opt_cache;
    long opt_timeout;
    size_t opt_max_mutants;
    int opt_semantic;
} cli_state;

static void cli_state_init(cli_state *cs) {
    memset(cs, 0, sizeof(*cs));
    const char *packs_dir = getenv("OC_PACKS_DIR");
    if (!packs_dir || packs_dir[0] == '\0')
        packs_dir = "./packs";
    cs->opt.packs_dir = packs_dir;
    cs->opt.fail_on = OC_SEV_WARN;
    cs->opt.format = "json";
    oc_config_init(&cs->opt.cfg);
    cs->default_path = ".";
}

/* (SPRINT-26) Flat-parser flag arms, grouped by command surface. Each
 * helper consumes exactly its own flags and returns: 1 consumed,
 * 0 not mine, -1 usage error (byte-identical message printed; the walk
 * exits 2). Every flag string matches exactly one arm of the original
 * if/else chain, so the group split is behavior-identical. */

/* Output shape: --packs-dir, --format, --fail-on. */
static int cli_parse_output_flag(int argc, char **argv, int *i, const char *a, check_options *opt) {
    if (strcmp(a, "--packs-dir") == 0) {
        if (*i + 1 >= argc) {
            fprintf(stderr, "omnicheck: --packs-dir requires a value\n");
            return -1;
        }
        opt->packs_dir = argv[++*i];
        opt->packs_dir_set = 1;
        return 1;
    }
    if (strcmp(a, "--format") == 0) {
        if (*i + 1 >= argc ||
            (strcmp(argv[*i + 1], "json") != 0 && strcmp(argv[*i + 1], "human") != 0 &&
             strcmp(argv[*i + 1], "llm") != 0 && strcmp(argv[*i + 1], "sarif") != 0)) {
            fprintf(stderr, "omnicheck: --format expects json|human|llm|sarif\n");
            return -1;
        }
        opt->format = argv[++*i];
        return 1;
    }
    if (strcmp(a, "--fail-on") == 0) {
        if (*i + 1 >= argc || !oc_severity_from_str(argv[*i + 1], &opt->fail_on)) {
            fprintf(stderr, "omnicheck: --fail-on expects info|warn|error\n");
            return -1;
        }
        (*i)++;
        opt->fail_on_set = 1;
        return 1;
    }
    if (strcmp(a, "--out") == 0) {
        /* SPRINT-29 D: the baseline artifact destination (oc baseline). */
        if (*i + 1 >= argc) {
            fprintf(stderr, "omnicheck: --out requires a file path\n");
            return -1;
        }
        opt->out_path = argv[++*i];
        return 1;
    }
    return 0;
}

/* Coverage inputs: --coverage (repeatable, capped), --osv-snapshot. */
static int cli_parse_input_flag(int argc, char **argv, int *i, const char *a,
                                const char *cov_files[], size_t *n_cov, check_options *opt) {
    if (strcmp(a, "--coverage") == 0) {
        if (*i + 1 >= argc) {
            fprintf(stderr, "omnicheck: --coverage requires a file path\n");
            return -1;
        }
        if (*n_cov < OC_CLI_MAX_COVERAGE)
            cov_files[(*n_cov)++] = argv[++*i];
        else {
            fprintf(stderr, "omnicheck: too many --coverage files (max 64)\n");
            return -1;
        }
        return 1;
    }
    if (strcmp(a, "--osv-snapshot") == 0) {
        if (*i + 1 >= argc) {
            fprintf(stderr, "omnicheck: --osv-snapshot requires a file path\n");
            return -1;
        }
        opt->osv_snapshot = argv[++*i];
        return 1;
    }
    return 0;
}

/* Rule configuration: --config K=V (repeatable, kernel-capped). */
static int cli_parse_config_flag(int argc, char **argv, int *i, const char *a, check_options *opt) {
    if (strcmp(a, "--config") != 0)
        return 0;
    if (*i + 1 >= argc) {
        fprintf(stderr, "omnicheck: --config requires K=V\n");
        return -1;
    }
    const char *kv = argv[++*i];
    const char *eq = strchr(kv, '=');
    if (!eq || eq == kv) {
        fprintf(stderr, "omnicheck: --config expects KEY=VALUE, got '%s'\n", kv);
        return -1;
    }
    char key[64], val[64];
    size_t klen = (size_t)(eq - kv);
    if (klen >= sizeof(key) || strlen(eq + 1) >= sizeof(val)) {
        fprintf(stderr, "omnicheck: --config key/value too long\n");
        return -1;
    }
    memcpy(key, kv, klen);
    key[klen] = '\0';
    snprintf(val, sizeof(val), "%s", eq + 1);
    if (!oc_config_set(&opt->cfg, key, val)) {
        fprintf(stderr, "omnicheck: too many --config options\n");
        return -1;
    }
    return 1;
}

/* Triage flags: the four switches plus the repeatable lexicon pack and
 * the scoring-model file. */
static int cli_parse_triage_flag(int argc, char **argv, int *i, const char *a, check_options *opt,
                                 const char *lex_files[], size_t *n_lex, const char **opt_model) {
    if (strcmp(a, "--triage") == 0) {
        opt->want_triage = 1;
        return 1;
    }
    if (strcmp(a, "--triage-embedded") == 0) {
        opt->want_triage = 1;
        opt->want_triage_embedded = 1;
        return 1;
    }
    if (strcmp(a, "--triage-explain") == 0) {
        opt->want_triage = 1;
        opt->want_triage_explain = 1;
        return 1;
    }
    if (strcmp(a, "--triage-brain") == 0) {
        opt->want_triage = 1;
        opt->want_triage_brain = 1;
        return 1;
    }
    if (strcmp(a, "--spine-gate") == 0) {
        opt->want_spine_gate = 1;
        return 1;
    }
    if (strcmp(a, "--spine-file") == 0) {
        if (*i + 1 >= argc) {
            fprintf(stderr, "omnicheck: --spine-file requires a path\n");
            return -1;
        }
        opt->spine_file = argv[++*i];
        return 1;
    }
    if (strcmp(a, "--triage-lexicon") == 0) {
        if (*i + 1 >= argc) {
            fprintf(stderr, "omnicheck: --triage-lexicon requires a path\n");
            return -1;
        }
        if (*n_lex >= OC_CLI_MAX_LEXICONS) {
            fprintf(stderr, "omnicheck: too many --triage-lexicon options (max %zu)\n",
                    (size_t)OC_CLI_MAX_LEXICONS);
            return -1;
        }
        lex_files[(*n_lex)++] = argv[++*i];
        return 1;
    }
    if (strcmp(a, "--triage-model") == 0) {
        if (*i + 1 >= argc) {
            fprintf(stderr, "omnicheck: --triage-model requires a path\n");
            return -1;
        }
        *opt_model = argv[++*i];
        return 1;
    }
    return 0;
}

/* Report-diff flags: --baseline, --current, --semantic. */
static int cli_parse_diff_flag(int argc, char **argv, int *i, const char *a,
                               const char **opt_baseline, const char **opt_current,
                               int *opt_semantic) {
    if (strcmp(a, "--baseline") == 0) {
        if (*i + 1 >= argc) {
            fprintf(stderr, "omnicheck: --baseline requires a directory\n");
            return -1;
        }
        *opt_baseline = argv[++*i];
        return 1;
    }
    if (strcmp(a, "--current") == 0) {
        if (*i + 1 >= argc) {
            fprintf(stderr, "omnicheck: --current requires a directory\n");
            return -1;
        }
        *opt_current = argv[++*i];
        return 1;
    }
    if (strcmp(a, "--semantic") == 0) {
        *opt_semantic = 1;
        return 1;
    }
    return 0;
}

/* Mutation-engine flags: --test-cmd, --timeout, --cache, --max-mutants. */
static int cli_parse_mutate_flag(int argc, char **argv, int *i, const char *a,
                                 const char **opt_test_cmd, long *opt_timeout,
                                 const char **opt_cache, size_t *opt_max_mutants) {
    if (strcmp(a, "--test-cmd") == 0) {
        if (*i + 1 >= argc) {
            fprintf(stderr, "omnicheck: --test-cmd requires a command\n");
            return -1;
        }
        *opt_test_cmd = argv[++*i];
        return 1;
    }
    if (strcmp(a, "--timeout") == 0) {
        if (*i + 1 >= argc) {
            fprintf(stderr, "omnicheck: --timeout requires seconds\n");
            return -1;
        }
        *opt_timeout = atol(argv[++*i]);
        return 1;
    }
    if (strcmp(a, "--cache") == 0) {
        if (*i + 1 >= argc) {
            fprintf(stderr, "omnicheck: --cache requires a file path\n");
            return -1;
        }
        *opt_cache = argv[++*i];
        return 1;
    }
    if (strcmp(a, "--max-mutants") == 0) {
        if (*i + 1 >= argc) {
            fprintf(stderr, "omnicheck: --max-mutants requires a number\n");
            return -1;
        }
        *opt_max_mutants = (size_t)atol(argv[++*i]);
        return 1;
    }
    return 0;
}

/* (SPRINT-26) The flat option walk over argv[2..]: each token visits the
 * group helpers in the original arm order; the unknown-option and
 * positional-path arms come last. Returns 0 on success, 2 on usage
 * error (exit-2 discipline preserved). */
static int cli_parse_flags(cli_state *cs, int argc, char **argv) {
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        int hit = cli_parse_output_flag(argc, argv, &i, a, &cs->opt);
        if (hit == 0)
            hit = cli_parse_input_flag(argc, argv, &i, a, cs->cov_files, &cs->n_cov, &cs->opt);
        if (hit == 0)
            hit = cli_parse_config_flag(argc, argv, &i, a, &cs->opt);
        if (hit == 0)
            hit = cli_parse_triage_flag(argc, argv, &i, a, &cs->opt, cs->lex_files, &cs->n_lex,
                                        &cs->opt_model);
        if (hit == 0)
            hit = cli_parse_diff_flag(argc, argv, &i, a, &cs->opt_baseline, &cs->opt_current,
                                      &cs->opt_semantic);
        if (hit == 0)
            hit = cli_parse_mutate_flag(argc, argv, &i, a, &cs->opt_test_cmd, &cs->opt_timeout,
                                        &cs->opt_cache, &cs->opt_max_mutants);
        if (hit < 0)
            return 2;
        if (hit > 0)
            continue;
        if (a[0] == '-' && a[1] != '\0') {
            fprintf(stderr, "omnicheck: unknown option '%s'\n", a);
            return 2;
        }
        if (!push_path(&cs->paths, &cs->n_paths, &cs->paths_cap, a)) {
            fprintf(stderr, "omnicheck: out of memory recording path '%s'\n", a);
            return 2;
        }
    }
    return 0;
}

/* (SPRINT-26) The pin/replay/brain commands carry their OWN flag
 * namespaces (--request/--class/--id/--spine-file; --brain-file/
 * --report/--fingerprint/--outcome/--index), so they dispatch BEFORE
 * the flat parser -- the same early-dispatch discipline the reference
 * generation used. Exit 2 with a set status prints the loud message. */
static int cmd_init(int argc, char **argv, oc_status *st);

static int cli_run_own_namespace(const char *cmd, int argc, char **argv) {
    oc_status st;
    oc_status_clear(&st);
    int exit_code;
    if (strcmp(cmd, "pin") == 0)
        exit_code = cmd_pin(argc, argv, &st);
    else if (strcmp(cmd, "replay") == 0)
        exit_code = cmd_replay(argc, argv, &st);
    else if (strcmp(cmd, "suppress") == 0)
        exit_code = cmd_suppress(argc, argv, &st);
    else if (strcmp(cmd, "explain") == 0)
        exit_code = cmd_explain(argc, argv, &st);
    else if (strcmp(cmd, "init") == 0)
        exit_code = cmd_init(argc, argv, &st);
    else if (strcmp(cmd, "roadmap") == 0)
        exit_code = cmd_roadmap(argc, argv, &st);
    else
        exit_code = cmd_brain(argc, argv, &st);
    if (exit_code == 2 && st.code != OC_OK)
        fail_with_status(&st);
    return exit_code;
}

/* SPRINT-29 B: the project config loads BEFORE the flag walk, so the
 * file's policy entries land in the pass-option list first and an
 * explicit --config K=V (which replaces the first match of a key)
 * always wins. Only the commands that consume packs/policy honor the
 * config (documented): check, gate, graph, packs. No file anywhere is
 * NOT an error -- every other command and every absent-file run stays
 * byte-identical. */
static int cli_load_projconf(cli_state *cs, const char *cmd, oc_status *st) {
    if (strcmp(cmd, "check") != 0 && strcmp(cmd, "gate") != 0 && strcmp(cmd, "graph") != 0 &&
        strcmp(cmd, "packs") != 0)
        return 0;
    char cwd[1024];
    if (!getcwd(cwd, sizeof(cwd)))
        return 0; /* no discoverable CWD: no config, not an error */
    oc_status_clear(st);
    if (oc_projconf_discover(cwd, &cs->pc, st) != OC_OK) {
        fprintf(stderr, MSG_OMNICHECK_ERROR_S_N, st->msg);
        return 2;
    }
    if (!cs->pc.loaded)
        return 0;
    for (size_t i = 0; i < cs->pc.policy.n; i++) {
        if (!oc_config_set(&cs->opt.cfg, cs->pc.policy.keys[i], cs->pc.policy.vals[i])) {
            fprintf(stderr, "omnicheck: out of memory merging the project config\n");
            return 2;
        }
    }
    return 0;
}

/* SPRINT-29 B: the config fills only the GAPS the command line left
 * (called after the flag walk, so an explicit flag wins by its own
 * recorded marker, not by order). The fail_on value was validated at
 * discovery time; oc_severity_from_str cannot fail here. */
static void cli_finish_projconf(cli_state *cs) {
    if (!cs->pc.loaded)
        return;
    if (!cs->opt.packs_dir_set && cs->pc.packs_dir[0])
        cs->opt.packs_dir = cs->pc.packs_dir;
    if (!cs->opt.fail_on_set && cs->pc.fail_on[0])
        (void)oc_severity_from_str(cs->pc.fail_on, &cs->opt.fail_on);
}

/* SPRINT-29 B: `oc init` -- write the starter .omnicheck.json (own
 * namespace: the command carries --preset/--force). The written bytes
 * are pinned per preset; an existing file refuses without --force. */
static int cmd_init(int argc, char **argv, oc_status *st) {
    const char *preset = "balanced";
    int force = 0;
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--force") == 0) {
            force = 1;
            continue;
        }
        if (strcmp(a, "--preset") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "omnicheck: --preset requires strict|balanced|legacy\n");
                return 2;
            }
            preset = argv[++i];
            continue;
        }
        fprintf(stderr, "omnicheck: unknown init option '%s'\n", a);
        return 2;
    }
    return oc_projconf_write_preset(preset, force, OC_PROJECT_CONFIG_NAME, stdout, st) == OC_OK ? 0
                                                                                                : 2;
}

/* (SPRINT-26) LSP server (Sprint 4, WBS 3.3): JSON-RPC over stdio until
 * the client exits. Config and packs dir carry over from the CLI. */
static int cli_cmd_lsp(const check_options *opt, oc_status *st) {
    oc_lsp_options lopt;
    memset(&lopt, 0, sizeof(lopt));
    lopt.packs_dir = opt->packs_dir;
    lopt.cfg = &opt->cfg;
    int exit_code = oc_lsp_run(&lopt, stdin, stdout, st);
    if (exit_code == 2)
        fail_with_status(st);
    return exit_code;
}

/* (SPRINT-26) MCP server (Sprint 4, WBS 3.4): newline-delimited JSON-RPC
 * tools server over stdio until the client closes stdin. */
static int cli_cmd_mcp(const check_options *opt, oc_status *st) {
    oc_mcp_options mopt;
    memset(&mopt, 0, sizeof(mopt));
    mopt.packs_dir = opt->packs_dir;
    mopt.cfg = &opt->cfg;
    int exit_code = oc_mcp_run(&mopt, stdin, stdout, st);
    if (exit_code == 2)
        fail_with_status(st);
    return exit_code;
}

/* (SPRINT-26) Breaking-change gate (Sprint 5, WBS 4.6): pure surface
 * diff of two analysis roots; exit 1 on BREAKING makes it a drop-in CI
 * gate. */
static int cli_cmd_compat(const cli_state *cs, oc_status *st) {
    if (!cs->opt_baseline || !cs->opt_current) {
        fprintf(stderr, "omnicheck: compat requires --baseline DIR and --current DIR\n");
        return 2;
    }
    int exit_code = oc_compat_run(cs->opt_baseline, cs->opt_current, cs->opt.packs_dir, stdout, st);
    if (exit_code == 2)
        fail_with_status(st);
    return exit_code;
}

/* (SPRINT-26) T3 report diff: introduced/resolved/persistent between two
 * reports; exit 1 gates on introduced+resolved (the CI gate), exit 2 is
 * a tool error. --semantic adds advisory kernel scores (never affects
 * the gate). */
static int cli_cmd_diff(const cli_state *cs, oc_status *st) {
    if (!cs->opt_baseline || !cs->opt_current) {
        fprintf(stderr, "omnicheck: diff requires --baseline REPORT.json and "
                        "--current REPORT.json\n");
        return 2;
    }
    int semantic_changes = 0;
    oc_code drc = oc_reportdiff_run(cs->opt_baseline, cs->opt_current, cs->opt_semantic,
                                    &semantic_changes, stdout, st);
    if (drc != OC_OK)
        return fail_with_status(st);
    return semantic_changes ? 1 : 0;
}

/* SPRINT-28: the decision gate (U4). The flat parser already carries
 * every check flag; the gate forces the spine gate on and renders the
 * ledger. Exit 0 iff every check passes; 1 on a gate failure; 2 on a
 * tool error. */
static int cli_cmd_gate(cli_state *cs, oc_status *st) {
    if (cs->n_paths == 0 &&
        !push_path(&cs->paths, &cs->n_paths, &cs->paths_cap, cs->default_path)) {
        fprintf(stderr, MSG_OMNICHECK_OUT_MEMORY_RECORDING_DEFAULT);
        return 2;
    }
    oc_scan_options sopt;
    check_options_to_scan(&cs->opt, &sopt);
    sopt.paths = cs->paths;
    sopt.n_paths = cs->n_paths;
    sopt.spine_file = cs->opt.spine_file;
    sopt.baseline_file = cs->opt_baseline; /* SPRINT-29 D: gate --baseline F */
    oc_gate_outcome gate;
    oc_code grc = oc_gate_run(&sopt, stdout, &gate, st);
    if (grc != OC_OK)
        return fail_with_status(st);
    return gate.pass ? 0 : 1;
}

/* (SPRINT-26) Mutation engine (Sprint 5, WBS 4.5): operator-set mutants
 * run against the suite; exit 1 when survivors exist (gate semantics). */
static int cli_cmd_mutate(cli_state *cs, oc_status *st) {
    if (cs->n_paths == 0 &&
        !push_path(&cs->paths, &cs->n_paths, &cs->paths_cap, cs->default_path)) {
        fprintf(stderr, MSG_OMNICHECK_OUT_MEMORY_RECORDING_DEFAULT);
        return 2;
    }
    oc_mutate_options mopt;
    memset(&mopt, 0, sizeof(mopt));
    mopt.packs_dir = cs->opt.packs_dir;
    mopt.paths = cs->paths;
    mopt.n_paths = cs->n_paths;
    mopt.test_cmd = cs->opt_test_cmd;
    mopt.timeout_s = cs->opt_timeout;
    mopt.cache_path = cs->opt_cache;
    mopt.max_mutants = cs->opt_max_mutants;
    mopt.coverage = cs->cov_files;
    mopt.n_coverage = cs->n_cov;
    oc_mutate_report rep;
    oc_code mrc = oc_mutate_run(&mopt, &rep, stdout, st);
    /* destroy FIRST (safe on error paths too: partially collected
     * mutants own a heap array; LSan caught the leak) */
    oc_mutants_destroy(&rep.mutants);
    if (mrc != OC_OK)
        return fail_with_status(st);
    return rep.survived > 0 ? 1 : 0;
}

/* (SPRINT-26) The check/graph default path push (the guard list is kept
 * verbatim from the original tail -- packs/lsp/mcp/compat/mutate never
 * reach it because they dispatch earlier). Returns 2 on allocation
 * failure (loud, never a silent truncation). */
static int cli_push_default_path(cli_state *cs, const char *cmd) {
    if (cs->n_paths == 0 && strcmp(cmd, "packs") != 0 && strcmp(cmd, "lsp") != 0 &&
        strcmp(cmd, "mcp") != 0 && strcmp(cmd, "compat") != 0 && strcmp(cmd, "mutate") != 0 &&
        strcmp(cmd, "baseline") != 0) {
        /* gate reaches the default path like check (its roots ARE the
         * scan roots) */
        if (!push_path(&cs->paths, &cs->n_paths, &cs->paths_cap, cs->default_path)) {
            fprintf(stderr, MSG_OMNICHECK_OUT_MEMORY_RECORDING_DEFAULT);
            return 2;
        }
    }
    return 0;
}

/* (SPRINT-26) Binds the parsed arrays into the check options and runs
 * the check command. T7: kernel resources without an active triage are
 * inert -- an explicit flag that cannot do its job is a usage error. */
static int cli_cmd_check(cli_state *cs, oc_status *st) {
    if ((cs->n_lex > 0 || (cs->opt_model && cs->opt_model[0])) && !cs->opt.want_triage) {
        fprintf(stderr, "omnicheck: --triage-lexicon/--triage-model require triage "
                        "(--triage or --triage-embedded)\n");
        return 2;
    }
    cs->opt.paths = cs->paths;
    cs->opt.n_paths = cs->n_paths;
    cs->opt.coverage = cs->cov_files;
    cs->opt.n_coverage = cs->n_cov;
    cs->opt.triage_lexicons = cs->lex_files;
    cs->opt.n_triage_lexicons = cs->n_lex;
    cs->opt.triage_model = cs->opt_model;
    cs->opt.baseline_file = cs->opt_baseline; /* SPRINT-29 D */
    return cmd_check(&cs->opt, st);
}

/* SPRINT-29 D: `oc baseline [paths...] [check flags] --out FILE` --
 * write the ratchet artifact (one scan through the shared pipeline,
 * the sorted fingerprint set). Refuses --baseline (setting a baseline
 * from a baseline-filtered scan would lose data) and --out-less runs. */
static int cli_cmd_baseline(cli_state *cs, oc_status *st) {
    if (!cs->opt.out_path) {
        fprintf(stderr, "omnicheck: baseline requires --out FILE\n");
        return 2;
    }
    if (cs->opt_baseline) {
        fprintf(stderr, "omnicheck: baseline set refuses --baseline (a ratchet is "
                        "written from the full scan, never from a filtered one)\n");
        return 2;
    }
    if (cs->n_paths == 0 &&
        !push_path(&cs->paths, &cs->n_paths, &cs->paths_cap, cs->default_path)) {
        fprintf(stderr, MSG_OMNICHECK_OUT_MEMORY_RECORDING_DEFAULT);
        return 2;
    }
    cs->opt.paths = cs->paths;
    cs->opt.n_paths = cs->n_paths;
    cs->opt.coverage = cs->cov_files;
    cs->opt.n_coverage = cs->n_cov;
    cs->opt.triage_lexicons = cs->lex_files;
    cs->opt.n_triage_lexicons = cs->n_lex;
    cs->opt.triage_model = cs->opt_model;
    cs->opt.baseline_file = NULL;
    oc_scan_options sopt;
    check_options_to_scan(&cs->opt, &sopt);
    oc_scan_result res;
    memset(&res, 0, sizeof(res));
    if (oc_scan_run(&sopt, &res, st) != OC_OK) {
        oc_scan_result_destroy(&res);
        return fail_with_status(st);
    }
    oc_code wrc = oc_baseline_write_from_findings(&res.findings, cs->opt.out_path, stdout, st);
    oc_scan_result_destroy(&res);
    if (wrc != OC_OK)
        return fail_with_status(st);
    return 0;
}

/* (SPRINT-26) The flat dispatch chain (exact original order: packs,
 * lsp, mcp, compat, diff, mutate, default-path push, check/graph). */
static int cli_dispatch(const char *cmd, cli_state *cs, oc_status *st) {
    if (strcmp(cmd, "packs") == 0)
        return cmd_packs(cs->opt.packs_dir, st);
    if (strcmp(cmd, "lsp") == 0)
        return cli_cmd_lsp(&cs->opt, st);
    if (strcmp(cmd, "mcp") == 0)
        return cli_cmd_mcp(&cs->opt, st);
    if (strcmp(cmd, "compat") == 0)
        return cli_cmd_compat(cs, st);
    if (strcmp(cmd, "diff") == 0)
        return cli_cmd_diff(cs, st);
    if (strcmp(cmd, "gate") == 0)
        return cli_cmd_gate(cs, st);
    if (strcmp(cmd, "baseline") == 0)
        return cli_cmd_baseline(cs, st);
    if (strcmp(cmd, "mutate") == 0)
        return cli_cmd_mutate(cs, st);
    int push_rc = cli_push_default_path(cs, cmd);
    if (push_rc != 0)
        return push_rc;
    if (strcmp(cmd, "check") == 0)
        return cli_cmd_check(cs, st);
    return cmd_graph(cs->opt.packs_dir, cs->paths, cs->n_paths, cs->cov_files, cs->n_cov, st);
}

/* (SPRINT-26) The top-level command roster (table dispatch). */
static const char *const CLI_COMMANDS[] = {
    "check", "graph",  "packs",    "lsp",     "mcp",     "compat", "diff",     "gate",   "brain",
    "pin",   "replay", "suppress", "roadmap", "explain", "init",   "baseline", "mutate", NULL};

static int cmd_is_known(const char *cmd) {
    for (size_t k = 0; CLI_COMMANDS[k]; k++)
        if (strcmp(cmd, CLI_COMMANDS[k]) == 0)
            return 1;
    return 0;
}

/* (SPRINT-26) Runs one validated command: own-namespace early dispatch,
 * flat flag walk, flat dispatch chain. Frees the grown path array and
 * the config on every exit (the out: discipline, byte-identical). */
static int cli_run(const char *cmd, int argc, char **argv) {
    if (strcmp(cmd, "pin") == 0 || strcmp(cmd, "replay") == 0 || strcmp(cmd, "brain") == 0 ||
        strcmp(cmd, "suppress") == 0 || strcmp(cmd, "roadmap") == 0 ||
        strcmp(cmd, "explain") == 0 || strcmp(cmd, "init") == 0)
        return cli_run_own_namespace(cmd, argc, argv);
    cli_state cs;
    cli_state_init(&cs);
    oc_status st;
    oc_status_clear(&st);
    int exit_code = cli_load_projconf(&cs, cmd, &st);
    if (exit_code == 0)
        exit_code = cli_parse_flags(&cs, argc, argv);
    if (exit_code == 0) {
        /* SPRINT-31 W1: the merged config (file policy + --config flags)
         * fails loud on any key no rule reads -- the SPRINT-29
         * re-verification's reported rough edge. An empty config (the
         * no-flag, no-file run) validates vacuously: byte-identity. */
        char badkey[64];
        if (oc_config_validate(&cs.opt.cfg, badkey, sizeof(badkey)) != 0) {
            fprintf(stderr,
                    "omnicheck: unknown budget key '%s' (the key must name a "
                    "registered rule id and one of its budgets)\n",
                    badkey[0] ? badkey : "(empty)");
            exit_code = 2;
        }
    }
    if (exit_code == 0) {
        cli_finish_projconf(&cs);
        exit_code = cli_dispatch(cmd, &cs, &st);
    }
    free(cs.paths); /* heap array (BUGFIX N-1); NULL when never grown */
    oc_config_destroy(&cs.opt.cfg);
    oc_projconf_destroy(&cs.pc);
    return exit_code;
}

/* The CLI entry: dispatches --help/--version and the subcommand table; returns the process exit
 * code. */
int oc_cli_main(int argc, char **argv) {
    if (argc < 2) {
        print_usage(stderr);
        return 2;
    }

    const char *cmd = argv[1];
    if (strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0) {
        print_usage(stdout);
        return 0;
    }
    if (strcmp(cmd, "--version") == 0) {
        printf("omnicheck %s\n", OC_VERSION_STRING);
        return 0;
    }
    if (!cmd_is_known(cmd)) {
        fprintf(stderr, "omnicheck: unknown command '%s'\n\n", cmd);
        print_usage(stderr);
        return 2;
    }
    return cli_run(cmd, argc, argv);
}

/* The process entry; delegates to oc_cli_main. */
int main(int argc, char **argv) {
    return oc_cli_main(argc, argv);
}
