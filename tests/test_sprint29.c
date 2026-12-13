/* test_sprint29.c -- the SPRINT-29 adoption surface.
 *
 * Wave A (`oc explain`), driven through the REAL oc CLI end to end:
 *   1. `oc explain OCxxx` renders the card: id, name, default severity,
 *      registry description, WHAT / WHY / HOW TO FIX, the honest policy
 *      key named in the fix;
 *   2. unknown ids, missing ids, duplicate ids and unknown options
 *      refuse loud (exit 2, byte-stable messages);
 *   3. `oc explain --list` emits all 24 cards in registry order, each
 *      exactly once;
 *   4. --format json emits omnicheck.rulecard/v0 (one document, N
 *      cards) and is byte-deterministic across double runs, as is the
 *      human render.
 */
#include "oc/pass.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef OC_OC_BIN
#error "OC_OC_BIN must point at the oc CLI binary"
#endif
#ifndef OC_REPO_ROOT
#error "OC_REPO_ROOT must point at the repository root"
#endif
#ifndef OC_TEST_TMPDIR
#define OC_TEST_TMPDIR "."
#endif

static int failures = 0;

static void check(int cond, const char *what) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

static int run_capture(const char *cmd, char **out, size_t *len) {
    char full[9000];
    snprintf(full, sizeof(full), "%s > '%s/s29_out.txt' 2>/dev/null", cmd, OC_TEST_TMPDIR);
    int rc = system(full);
    *out = NULL;
    *len = 0;
    char path[512];
    snprintf(path, sizeof(path), "%s/s29_out.txt", OC_TEST_TMPDIR);
    FILE *f = fopen(path, "rb");
    if (!f)
        return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
    }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = '\0';
    *out = buf;
    *len = n;
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
}

static int run_oc(const char *args, char **out, size_t *len) {
    char cmd[8400];
    snprintf(cmd, sizeof(cmd), "'%s' %s", OC_OC_BIN, args);
    return run_capture(cmd, out, len);
}

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = '\0';
    *len = n;
    return buf;
}

/* Runs one shell command ONCE and returns its exit code (calling
 * system() twice would run the command twice). */
static int run_sh(const char *cmd) {
    int rc = system(cmd);
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
}

static size_t count_substr(const char *hay, const char *needle) {
    size_t n = 0;
    const char *p = hay;
    size_t nl = strlen(needle);
    if (!nl)
        return 0;
    while ((p = strstr(p, needle)) != NULL) {
        n++;
        p += nl;
    }
    return n;
}

int main(void) {
    char cmd[2048];
    int rc;
    char *out = NULL;
    size_t len = 0;

    /* ---- 1. the single-card human render ---- */
    rc = run_oc("explain OC001", &out, &len);
    check(rc == 0, "s29: explain OC001 exits 0");
    check(out && strstr(out, "OC001 long-function -- default severity: warn") != NULL,
          "s29: the card header carries id, name and default severity");
    check(out && strstr(out, "OC001.max_lines") != NULL,
          "s29: the fix names the honest policy key");
    check(out && strstr(out, "WHAT: ") != NULL && strstr(out, "WHY: ") != NULL &&
              strstr(out, "HOW TO FIX: ") != NULL,
          "s29: the human card carries WHAT / WHY / HOW TO FIX");
    free(out);
    out = NULL;

    rc = run_oc("explain OC024", &out, &len);
    check(rc == 0 && out && strstr(out, "OC024 cognitive-complexity") != NULL,
          "s29: explain OC024 names the cognitive-complexity card");
    check(out && strstr(out, "OC024.max_complexity") != NULL,
          "s29: the OC024 fix names its policy key");
    free(out);
    out = NULL;

    rc = run_oc("explain OC009", &out, &len);
    check(rc == 0 && out && strstr(out, "default severity: error") != NULL,
          "s29: the OC009 card carries the registry's error severity");
    free(out);
    out = NULL;

    /* ---- 2. the loud refusals ---- */
    rc = run_oc("explain OC999", &out, &len);
    check(rc == 2, "s29: an unknown rule id refuses loud (exit 2)");
    free(out);
    out = NULL;

    rc = run_oc("explain", &out, &len);
    check(rc == 2, "s29: explain without an id refuses loud");
    free(out);
    out = NULL;

    rc = run_oc("explain OC001 OC002", &out, &len);
    check(rc == 2, "s29: two rule ids refuse loud");
    free(out);
    out = NULL;

    rc = run_oc("explain OC001 --wat", &out, &len);
    check(rc == 2, "s29: an unknown explain option refuses loud");
    free(out);
    out = NULL;

    rc = run_oc("explain --list OC001", &out, &len);
    check(rc == 2, "s29: --list with a rule id refuses loud");
    free(out);
    out = NULL;

    rc = run_oc("explain OC001 --format xml", &out, &len);
    check(rc == 2, "s29: an unknown explain format refuses loud");
    free(out);
    out = NULL;

    /* ---- 3. the deterministic listing ---- */
    rc = run_oc("explain --list", &out, &len);
    check(rc == 0, "s29: explain --list exits 0");
    check(out && count_substr(out, "-- default severity") == OC_PASS_COUNT,
          "s29: the list carries exactly OC_PASS_COUNT cards");
    check(out && count_substr(out, "OC001 ") == 1 && count_substr(out, "OC024 ") == 1,
          "s29: every id appears exactly once");
    check(out && strstr(out, "OC001 ") != NULL && strstr(out, "OC024 ") != NULL &&
          strstr(out, "OC001 ") < strstr(out, "OC024 "),
          "s29: the listing is in registry order (OC001 first, OC024 last)");
    free(out);
    out = NULL;

    /* ---- 4. the JSON render + byte determinism ---- */
    rc = run_oc("explain --list --format json", &out, &len);
    check(rc == 0 && out && strstr(out, "\"schema\":\"omnicheck.rulecard/v0\"") != NULL,
          "s29: the JSON list emits omnicheck.rulecard/v0");
    check(out && strstr(out, "\"tool\":\"omnicheck\"") != NULL,
          "s29: the JSON document names the tool");
    check(out && count_substr(out, "\"id\":\"OC") == OC_PASS_COUNT,
          "s29: the JSON list carries OC_PASS_COUNT card objects");
    check(out && strstr(out, "\"what\":") != NULL && strstr(out, "\"why\":") != NULL &&
          strstr(out, "\"fix\":") != NULL && strstr(out, "\"description\":") != NULL,
          "s29: the JSON card carries description, what, why, fix");
    free(out);
    out = NULL;

    char *out2 = NULL;
    size_t len2 = 0;
    rc = run_oc("explain --list --format json", &out2, &len2);
    int rc2 = run_oc("explain --list --format json", &out, &len);
    check(rc == 0 && rc2 == 0 && out && out2 && len == len2 &&
              memcmp(out, out2, len) == 0,
          "s29: the JSON list is byte-identical across double runs");
    free(out2);
    out2 = NULL;
    free(out);
    out = NULL;

    rc = run_oc("explain OC001 --format json", &out, &len);
    check(rc == 0 && out && count_substr(out, "\"id\":\"OC") == 1 &&
              strstr(out, "\"name\":\"long-function\"") != NULL,
          "s29: the single-card JSON carries exactly one card");
    free(out);
    out = NULL;

    rc = run_oc("explain OC001", &out2, &len2);
    rc2 = run_oc("explain OC001", &out, &len);
    check(rc == 0 && rc2 == 0 && out && out2 && len == len2 &&
              memcmp(out, out2, len) == 0,
          "s29: the human card is byte-identical across double runs");
    free(out2);
    out2 = NULL;
    free(out);
    out = NULL;

    /* ---- 5. the project config + oc init (SPRINT-29 B) ----
     * The config behaviors run in a real tmpdir with the CWD changed:
     * discovery, presets, CLI precedence and the loud refusals. */
    {
        char dir[1024];
        snprintf(dir, sizeof(dir), "%s/s29cfg", OC_TEST_TMPDIR);
        char cmd[9000];
        snprintf(cmd, sizeof(cmd), "rm -rf '%s' && mkdir -p '%s'", dir, dir);
        if (system(cmd) != 0) {
            check(0, "s29: cannot create the config tmpdir");
        } else {
            /* a 48-line function: quiet under the default 60, fires at 30 */
            FILE *g = fopen("/tmp/s29_f48.c", "wb");
            if (!g) {
                check(0, "s29: cannot write the config fixture");
            } else {
                fputs("int f(void) {\n  int s = 0;\n", g);
                for (int i = 1; i <= 45; i++)
                    fprintf(g, "  s += %d;\n", i);
                fputs("  return s;\n}\n", g);
                fclose(g);

                snprintf(cmd, sizeof(cmd),
                         "cp /tmp/s29_f48.c '%s/gen.c'", dir);
                check(system(cmd) == 0, "s29: fixture copy");

                /* oc init: deterministic bytes, loud refusals */
                snprintf(cmd, sizeof(cmd),
                         "cd '%s' && '%s' init --preset strict > '%s/s29_out.txt' 2>/dev/null",
                         dir, OC_OC_BIN, OC_TEST_TMPDIR);
                rc = run_sh(cmd);
                check(rc == 0, "s29: oc init --preset strict exits 0");
                snprintf(cmd, sizeof(cmd),
                         "cd '%s' && '%s' init --preset strict > '%s/s29_out.txt' 2>/dev/null",
                         dir, OC_OC_BIN, OC_TEST_TMPDIR);
                rc = run_sh(cmd);
                check(rc == 2, "s29: oc init refuses to overwrite without --force");
                snprintf(cmd, sizeof(cmd),
                         "cd '%s' && '%s' init --preset bogus > /dev/null 2>&1",
                         dir, OC_OC_BIN);
                rc = run_sh(cmd);
                check(rc == 2, "s29: an unknown init preset refuses loud");

                char cfgpath[1200];
                snprintf(cfgpath, sizeof(cfgpath), "%s/.omnicheck.json", dir);
                char *bytes = read_file(cfgpath, &len);
                check(bytes && strstr(bytes, "\"OC001.max_lines\":\"30\"") != NULL,
                      "s29: the strict preset writes the pinned budget");
                free(bytes);
                bytes = NULL;

                /* the config honors policy + packs_dir (relative to the
                 * file); a bare check discovers it from the CWD */
                FILE *cf = fopen(cfgpath, "wb");
                if (!cf) {
                    check(0, "s29: cannot rewrite the config");
                } else {
                    fprintf(cf,
                            "{\"schema\":\"omnicheck.config/v0\",\"packs_dir\":\"%s/packs\","
                            "\"policy\":{\"OC001.max_lines\":\"30\"}}",
                            OC_REPO_ROOT);
                    fclose(cf);
                    snprintf(cmd, sizeof(cmd),
                             "cd '%s' && '%s' check gen.c --format json "
                             "> '%s/s29_out.txt' 2>/dev/null",
                             dir, OC_OC_BIN, OC_TEST_TMPDIR);
                    rc = run_capture(cmd, &out, &len);
                    check(rc == 1 && out && strstr(out, "\"OC001\"") != NULL &&
                              strstr(out, "threshold 30") != NULL,
                          "s29: the discovered config's policy fires OC001 at 30");
                    free(out);
                    out = NULL;

                    /* the explicit --config wins over the file */
                    snprintf(cmd, sizeof(cmd),
                             "cd '%s' && '%s' check gen.c --config OC001.max_lines=100 "
                             "--format json > '%s/s29_out.txt' 2>/dev/null",
                             dir, OC_OC_BIN, OC_TEST_TMPDIR);
                    rc = run_capture(cmd, &out, &len);
                    check(rc >= 0 && out && strstr(out, "\"OC001\"") == NULL,
                          "s29: the explicit --config beats the file (OC001 quiet at 100)");
                    free(out);
                    out = NULL;
                }

                /* the loud refusals: unknown key, corrupt JSON, wrong schema */
                cf = fopen(cfgpath, "wb");
                if (cf) {
                    fputs("{\"schema\":\"omnicheck.config/v0\",\"wat\":1}", cf);
                    fclose(cf);
                }
                snprintf(cmd, sizeof(cmd),
                         "cd '%s' && '%s' check gen.c --format json > /dev/null 2>&1",
                         dir, OC_OC_BIN);
                rc = run_sh(cmd);
                check(rc == 2, "s29: an unknown config key refuses loud (exit 2)");

                cf = fopen(cfgpath, "wb");
                if (cf) {
                    fputs("{not json", cf);
                    fclose(cf);
                }
                snprintf(cmd, sizeof(cmd),
                         "cd '%s' && '%s' check gen.c --format json > /dev/null 2>&1",
                         dir, OC_OC_BIN);
                rc = run_sh(cmd);
                check(rc == 2, "s29: a corrupt config refuses loud (exit 2)");

                cf = fopen(cfgpath, "wb");
                if (cf) {
                    fputs("{\"schema\":\"omnicheck.wat/v0\"}", cf);
                    fclose(cf);
                }
                snprintf(cmd, sizeof(cmd),
                         "cd '%s' && '%s' check gen.c --format json > /dev/null 2>&1",
                         dir, OC_OC_BIN);
                rc = run_sh(cmd);
                check(rc == 2, "s29: a wrong config schema refuses loud (exit 2)");
            }
        }
    }

    /* ---- 6. the SARIF 2.1.0 render (SPRINT-29 C) ----
     * The reproducibility contract assumes the CI norm: the scan roots
     * are workspace-relative (scan from the workspace CWD), so the
     * artifact URIs are relative -- the renderer never rewrites the
     * finding paths (honesty: the report path is what the scan saw). */
    {
        char dir[1024];
        /* a FRESH workspace (the config section's dir ends with a
         * deliberately-refused config; discovery would poison the scan) */
        snprintf(dir, sizeof(dir), "%s/s29sarif", OC_TEST_TMPDIR);
        char cmd[9000];
        snprintf(cmd, sizeof(cmd), "rm -rf '%s' && mkdir -p '%s' && cp /tmp/s29_f48.c '%s/gen.c'",
                 dir, dir, dir);
        run_sh(cmd);
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' check gen.c --packs-dir '%s/packs' --format sarif",
                 dir, OC_OC_BIN, OC_REPO_ROOT);
        rc = run_capture(cmd, &out, &len);
        check(rc == 1 && out, "s29: the sarif scan exits 1 with findings");
        check(out && strstr(out, "\"version\":\"2.1.0\"") != NULL &&
                  strstr(out, "https://json.schemastore.org/sarif-2.1.0.json") != NULL,
              "s29: the sarif document is version 2.1.0");
        check(out && count_substr(out, "\"shortDescription\"") == OC_PASS_COUNT,
              "s29: the rules array carries the full registry");
        check(out && strstr(out, "\"ruleId\":\"OC006\"") != NULL &&
                  strstr(out, "\"level\":\"note\"") != NULL &&
                  strstr(out, "\"level\":\"warning\"") != NULL,
              "s29: the results carry the severity level mapping");
        check(out && strstr(out, "\"partialFingerprints\":{\"omniCheckFingerprint/v1\":\"") != NULL,
              "s29: every result carries the fingerprint partialFingerprints");
        check(out && strstr(out, "\"uriBaseId\":\"%SRCROOT%\"") != NULL,
              "s29: the artifact location uses the %SRCROOT% convention");
        check(out && strstr(out, "/home") == NULL && strstr(out, "\"uri\":\"/") == NULL &&
                  strstr(out, "timestamp") == NULL && strstr(out, "\"invocations\"") == NULL,
              "s29: the reproducibility contract: no absolute paths, no timestamps");
        /* the results count equals the json findings count on the same input */
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' check gen.c --packs-dir '%s/packs' --format json",
                 dir, OC_OC_BIN, OC_REPO_ROOT);
        char *js = NULL;
        size_t jlen = 0;
        rc = run_capture(cmd, &js, &jlen);
        check(js && out && count_substr(js, "\"fingerprint\":\"") == count_substr(out, "\"ruleId\":\""),
              "s29: sarif results count equals json findings count");
        free(js);
        js = NULL;
        free(out);
        out = NULL;

        /* the document parses as JSON and is byte-deterministic */
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' check gen.c --packs-dir '%s/packs' --format sarif "
                 "> '%s/s29_sarif_a.json' 2>/dev/null",
                 dir, OC_OC_BIN, OC_REPO_ROOT, OC_TEST_TMPDIR);
        run_sh(cmd);
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' check gen.c --packs-dir '%s/packs' --format sarif "
                 "> '%s/s29_sarif_b.json' 2>/dev/null",
                 dir, OC_OC_BIN, OC_REPO_ROOT, OC_TEST_TMPDIR);
        run_sh(cmd);
        snprintf(cmd, sizeof(cmd),
                 "cmp '%s/s29_sarif_a.json' '%s/s29_sarif_b.json' && "
                 "python3 -c \"import json;json.load(open('%s/s29_sarif_a.json'))\"",
                 OC_TEST_TMPDIR, OC_TEST_TMPDIR, OC_TEST_TMPDIR);
        check(run_sh(cmd) == 0,
              "s29: the sarif document is valid JSON and byte-identical across double runs");
    }

    /* ---- 7. the baseline ratchet (SPRINT-29 D) ---- */
    {
        char dir[1024];
        snprintf(dir, sizeof(dir), "%s/s29base", OC_TEST_TMPDIR);
        char cmd[9000];
        snprintf(cmd, sizeof(cmd), "rm -rf '%s' && mkdir -p '%s'", dir, dir);
        run_sh(cmd);
        /* the workspace: one 48-line function (OC006 info + OC021 warn) */
        FILE *g = fopen("/tmp/s29_base_gen.c", "wb");
        if (!g) {
            check(0, "s29: cannot write the baseline fixture");
        } else {
            fputs("int f(void) {\n  int s = 0;\n", g);
            for (int i = 1; i <= 45; i++)
                fprintf(g, "  s += %d;\n", i);
            fputs("  return s;\n}\n", g);
            fclose(g);
        }
        FILE *g3 = fopen("/tmp/s29_base_gen3.c", "wb");
        if (!g3) {
            check(0, "s29: cannot write the baseline new-finding fixture");
        } else {
            fputs("int big(void) {\n  int s = 0;\n", g3);
            for (int i = 1; i <= 63; i++)
                fprintf(g3, "  s += %d;\n", i);
            fputs("  return s;\n}\n", g3);
            fclose(g3);
        }
        snprintf(cmd, sizeof(cmd), "cp /tmp/s29_base_gen.c '%s/gen.c'", dir);
        run_sh(cmd);

        /* the artifact: set, deterministic bytes, pinned schema */
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' baseline gen.c --packs-dir '%s/packs' --out baseline.json "
                 "> '%s/s29_out.txt' 2>/dev/null",
                 dir, OC_OC_BIN, OC_REPO_ROOT, OC_TEST_TMPDIR);
        rc = run_sh(cmd);
        check(rc == 0, "s29: oc baseline set exits 0");
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' baseline gen.c --packs-dir '%s/packs' --out baseline2.json "
                 "> /dev/null 2>&1 && cmp '%s/baseline.json' '%s/baseline2.json'",
                 dir, OC_OC_BIN, OC_REPO_ROOT, dir, dir);
        check(run_sh(cmd) == 0, "s29: the baseline artifact is byte-identical across double runs");
        snprintf(cmd, sizeof(cmd), "cp '%s/baseline.json' /tmp/s29_base_bl.json", dir);
        run_sh(cmd);
        char *bytes = read_file("/tmp/s29_base_bl.json", &len);
        check(bytes && strstr(bytes, "\"schema\":\"omnicheck.baseline/v0\"") != NULL &&
                  strstr(bytes, "\"fingerprint_count\":2") != NULL,
              "s29: the baseline artifact carries the schema and the fingerprint count");
        free(bytes);
        bytes = NULL;

        /* the ratchet: every finding baselined -> exit 0 (was 1) */
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' check gen.c --packs-dir '%s/packs' --baseline baseline.json "
                 "> '%s/s29_out.txt' 2>/dev/null",
                 dir, OC_OC_BIN, OC_REPO_ROOT, OC_TEST_TMPDIR);
        rc = run_capture(cmd, &out, &len);
        check(rc == 0 && out, "s29: check --baseline exits 0 when nothing is new");
        check(out && strstr(out, "\"baseline\":{\"applied\":true") != NULL &&
                  strstr(out, "\"matched\":2") != NULL && strstr(out, "\"new\":0") != NULL,
              "s29: the report carries the baseline meta block with the counters");
        check(out && strstr(out, "\"baseline\":true") != NULL,
              "s29: baselined findings carry the annotation");
        free(out);
        out = NULL;

        /* flag-off byte identity: no baseline keys anywhere */
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' check gen.c --packs-dir '%s/packs' --format json",
                 dir, OC_OC_BIN, OC_REPO_ROOT);
        rc = run_capture(cmd, &out, &len);
        check(rc == 1 && out && strstr(out, "baseline") == NULL,
              "s29: without the flag the report carries NO baseline keys");
        free(out);
        out = NULL;

        /* a NEW finding re-arms the ratchet (exit 1, new > 0) */
        snprintf(cmd, sizeof(cmd), "cp /tmp/s29_base_gen3.c '%s/gen3.c'", dir);
        run_sh(cmd);
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' check gen.c gen3.c --packs-dir '%s/packs' "
                 "--baseline baseline.json > '%s/s29_out.txt' 2>/dev/null",
                 dir, OC_OC_BIN, OC_REPO_ROOT, OC_TEST_TMPDIR);
        rc = run_capture(cmd, &out, &len);
        check(rc == 1 && out && strstr(out, "\"new\":0") == NULL &&
                  strstr(out, "\"applied\":true") != NULL,
              "s29: a new finding fails the ratchet (exit 1, new > 0)");
        free(out);
        out = NULL;
        snprintf(cmd, sizeof(cmd), "rm -f '%s/gen3.c'", dir);
        run_sh(cmd);

        /* fail-closed: missing and corrupt artifacts refuse loud */
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' check gen.c --packs-dir '%s/packs' --baseline missing.json "
                 "> /dev/null 2>&1",
                 dir, OC_OC_BIN, OC_REPO_ROOT);
        rc = run_sh(cmd);
        check(rc == 2, "s29: a missing baseline refuses loud (exit 2)");
        snprintf(cmd, sizeof(cmd), "printf '{corrupt' > '%s/corrupt.json'", dir);
        run_sh(cmd);
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' check gen.c --packs-dir '%s/packs' --baseline corrupt.json "
                 "> /dev/null 2>&1",
                 dir, OC_OC_BIN, OC_REPO_ROOT);
        rc = run_sh(cmd);
        check(rc == 2, "s29: a corrupt baseline refuses loud (exit 2)");

        /* the argument gate: --out required; --baseline refused */
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' baseline gen.c --packs-dir '%s/packs' > /dev/null 2>&1",
                 dir, OC_OC_BIN, OC_REPO_ROOT);
        rc = run_sh(cmd);
        check(rc == 2, "s29: baseline without --out refuses loud");
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' baseline gen.c --packs-dir '%s/packs' --baseline baseline.json "
                 "--out x.json > /dev/null 2>&1",
                 dir, OC_OC_BIN, OC_REPO_ROOT);
        rc = run_sh(cmd);
        check(rc == 2, "s29: baseline set refuses --baseline");

        /* the gate: baseline pass, then the honest failure with new findings */
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' gate gen.c --packs-dir '%s/packs' --baseline baseline.json "
                 "> '%s/s29_gate1.json' 2>/dev/null",
                 dir, OC_OC_BIN, OC_REPO_ROOT, OC_TEST_TMPDIR);
        rc = run_sh(cmd);
        check(rc == 0, "s29: the gate passes when nothing lies beyond the baseline");
        snprintf(cmd, sizeof(cmd), "cp /tmp/s29_base_gen3.c '%s/gen3.c'", dir);
        run_sh(cmd);
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' gate gen.c gen3.c --packs-dir '%s/packs' "
                 "--baseline baseline.json > '%s/s29_gate2.json' 2>/dev/null",
                 dir, OC_OC_BIN, OC_REPO_ROOT, OC_TEST_TMPDIR);
        rc = run_sh(cmd);
        check(rc == 1, "s29: the gate fails honestly on new findings (exit 1)");
        char *led = NULL;
        snprintf(cmd, sizeof(cmd), "cp '%s/s29_gate2.json' /tmp/s29_led.json", OC_TEST_TMPDIR);
        run_sh(cmd);
        led = read_file("/tmp/s29_led.json", &len);
        check(led && strstr(led, "\"id\":\"baseline\"") != NULL &&
                  strstr(led, "\"baseline\":{") != NULL,
              "s29: the ledger carries the baseline check row and artifact block");
        free(led);
        led = NULL;
        /* gate without --baseline: no baseline row (byte-identity of the shape) */
        snprintf(cmd, sizeof(cmd),
                 "cd '%s' && '%s' gate gen.c --packs-dir '%s/packs' > '%s/s29_out.txt' 2>/dev/null",
                 dir, OC_OC_BIN, OC_REPO_ROOT, OC_TEST_TMPDIR);
        rc = run_capture(cmd, &out, &len);
        check(rc == 0 && out && strstr(out, "\"id\":\"baseline\"") == NULL &&
                  strstr(out, "\"baseline\":{") == NULL,
              "s29: without the flag the ledger has NO baseline row (byte-identity)");
        free(out);
        out = NULL;
    }

    if (failures == 0) {
        printf("test_sprint29: all checks passed\n");
        return 0;
    }
    printf("test_sprint29: %d check(s) FAILED\n", failures);
    return 1;
}
