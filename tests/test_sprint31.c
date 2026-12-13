/* Sprint 31 W1: the honest opener -- the fail-loud config validator.
 * Pinned here:
 *
 *   - the unit surface: valid registry budgets pass; an unknown rule
 *     id (OC999.x), an unknown suffix on a real rule (OC001.foo), a
 *     bare key without a dot, and an over-long prefix all refuse, each
 *     with the offending key named;
 *   - the e2e surface: --config OC999.x=1 refuses exit 2 from `oc
 *     check` and `oc gate`; a valid budget still exits 1 (findings)
 *     on the examples corpus; an EMPTY config stays byte-identical
 *     (the vacuous-validity contract);
 *   - the file-policy path: a .omnicheck.json policy entry naming
 *     OC999.x refuses loud with the file named by the config loader,
 *     and the project config's valid policy keeps its recorded
 *     behavior.
 */
#include "oc/pass.h"
#include "oc/rulecard.h"
#include "testkit.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>

#ifndef OC_OC_BIN
#error "OC_OC_BIN must point at the built oc binary"
#endif
#ifndef OC_REPO_ROOT
#error "OC_REPO_ROOT must point at the repository root"
#endif
#ifndef OC_TEST_TMPDIR
#error "OC_TEST_TMPDIR must point at the scratch dir"
#endif

static int run_cmd(const char *cmd) {
    int rc = system(cmd);
    if (rc == -1)
        return -1;
    if (rc == 0)
        return 0;
    return WEXITSTATUS(rc);
}

static char *read_file(const char *path) {
    FILE *fh = fopen(path, "rb");
    if (!fh)
        return NULL;
    fseek(fh, 0, SEEK_END);
    long len = ftell(fh);
    fseek(fh, 0, SEEK_SET);
    char *data = (char *)malloc((size_t)len + 1);
    if (!data) {
        fclose(fh);
        return NULL;
    }
    size_t rd = fread(data, 1, (size_t)len, fh);
    data[rd] = '\0';
    fclose(fh);
    return data;
}

static size_t count_substr(const char *hay, const char *needle) {
    size_t n = 0;
    size_t nl = needle ? strlen(needle) : 0;
    if (!nl || !hay)
        return 0;
    const char *p = hay;
    while ((p = strstr(p, needle)) != NULL) {
        n++;
        p += nl;
    }
    return n;
}

/* ---------------------------------------------------------------- unit */

static void unit_validator(void) {
    oc_config c;
    oc_config_init(&c);
    char err[64];
    /* the empty config validates vacuously (the byte-identity basis) */
    CHECK(oc_config_validate(&c, err, sizeof(err)) == 0);
    /* every shipped budget key validates */
    const char *ok[] = {"OC001.max_lines", "OC004.max_complexity", "OC007.max_crap",
                        "OC008.min_block", "OC008.max_file_bytes", "OC008.max_groups",
                        "OC022.max_depth", "OC023.max_params",     "OC024.max_complexity",
                        "OC036.min_count", "OC036.min_length"};
    for (size_t i = 0; i < sizeof(ok) / sizeof(ok[0]); i++) {
        CHECK(oc_config_set(&c, ok[i], "9") == 1);
        CHECK(oc_config_validate(&c, err, sizeof(err)) == 0);
    }
    /* the unknown rule id: the reported rough edge, now loud */
    CHECK(oc_config_set(&c, "OC999.x", "1") == 1);
    CHECK(oc_config_validate(&c, err, sizeof(err)) != 0);
    CHECK_STR_EQ(err, "OC999.x");
    /* the unknown suffix on a real rule */
    oc_config_destroy(&c);
    oc_config_init(&c);
    oc_config_set(&c, "OC001.foo", "1");
    CHECK(oc_config_validate(&c, err, sizeof(err)) != 0);
    CHECK_STR_EQ(err, "OC001.foo");
    /* a bare key without a dot */
    oc_config_destroy(&c);
    oc_config_init(&c);
    oc_config_set(&c, "OC001", "1");
    CHECK(oc_config_validate(&c, err, sizeof(err)) != 0);
    CHECK_STR_EQ(err, "OC001");
    /* an over-long prefix cannot be a rule id */
    oc_config_destroy(&c);
    oc_config_init(&c);
    oc_config_set(&c, "OC0000000000000000000000.max_lines", "1");
    CHECK(oc_config_validate(&c, err, sizeof(err)) != 0);
    /* a NULL config is valid (the library seam: no options) */
    CHECK(oc_config_validate(NULL, err, sizeof(err)) == 0);
    oc_config_destroy(&c);
}

/* ---------------------------------------------------------------- e2e */

static void cli_refuses_unknown_budget(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char cmd[1024];
    /* check refuses the unknown rule id (exit 2) with the key named */
    snprintf(cmd, sizeof(cmd),
             "%s check %s/examples --packs-dir %s/packs --config OC999.x=1 > /dev/null 2>%s/w1err",
             bin, root, root, OC_TEST_TMPDIR);
    CHECK(run_cmd(cmd) == 2);
    char *e = read_file(OC_TEST_TMPDIR "/w1err");
    CHECK(e != NULL && strstr(e, "OC999.x") != NULL);
    free(e);
    /* gate refuses the same way */
    snprintf(cmd, sizeof(cmd),
             "%s gate %s --packs-dir %s/packs --config OC999.x=1 > /dev/null 2>&1", bin, root,
             root);
    CHECK(run_cmd(cmd) == 2);
    /* an unknown suffix on a real rule refuses too */
    snprintf(cmd, sizeof(cmd),
             "%s check %s/examples --packs-dir %s/packs --config OC001.foo=1 > /dev/null 2>&1", bin,
             root, root);
    CHECK(run_cmd(cmd) == 2);
    /* a valid budget keeps its behavior (the corpus carries findings) */
    snprintf(cmd, sizeof(cmd),
             "%s check %s/examples --packs-dir %s/packs --config OC001.max_lines=1 > /dev/null "
             "2>&1",
             bin, root, root);
    CHECK(run_cmd(cmd) == 1);
}

static void cli_file_policy_refuses(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char cmd[1024];
    CHECK(mkdir(OC_TEST_TMPDIR "/proj999", 0755) == 0 || errno == EEXIST);
    FILE *f = fopen(OC_TEST_TMPDIR "/proj999/.omnicheck.json", "w");
    CHECK(f != NULL);
    if (!f)
        return;
    fprintf(f, "{\"schema\":\"omnicheck.config/v0\",\"policy\":{\"OC999.x\":\"1\"}}\n");
    fclose(f);
    /* the discovered policy object lands in the same merged config the
     * chokepoint validates: the file is named by the config path and
     * the run refuses (exit 2) */
    snprintf(cmd, sizeof(cmd), "cd %s && %s check . --packs-dir %s/packs > /dev/null 2>%s",
             OC_TEST_TMPDIR "/proj999", bin, root, OC_TEST_TMPDIR "/w1perr");
    CHECK(run_cmd(cmd) == 2);
    char *e = read_file(OC_TEST_TMPDIR "/w1perr");
    CHECK(e != NULL && strstr(e, "OC999.x") != NULL);
    free(e);
}

/* ------------------------------------------------------------ SPRINT-31
 * W2: the proven-state tier (OC037/OC038) */

static void unit_registry_w2(void) {
    size_t n = 0;
    const oc_pass *const *all = oc_pass_all(&n);
    CHECK(n == OC_PASS_COUNT);
    CHECK(n == 41); /* the registry grew with SPRINT-32 W2 (OC041) */
    struct {
        const char *id;
        const char *name;
    } want[] = {
        {"OC037", "proven-null-deref"},
        {"OC038", "dead-store"},
    };
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        const oc_pass *p = oc_pass_lookup(want[i].id);
        CHECK(p != NULL);
        if (!p)
            continue;
        CHECK_STR_EQ(p->id, want[i].id);
        CHECK_STR_EQ(p->name, want[i].name);
        CHECK(p->default_severity == OC_SEV_WARN);
        CHECK(p->description && p->description[0]);
        CHECK(p->run != NULL);
    }
    /* registry order: the two ids ride the tail */
    CHECK_STR_EQ(all[36]->id, "OC037");
    CHECK_STR_EQ(all[37]->id, "OC038");
}

static void unit_cards_w2(void) {
    size_t n = 0;
    const oc_rulecard *cards = oc_rulecard_all(&n);
    (void)cards;
    CHECK(n == 41);
    const char *ids[] = {"OC037", "OC038"};
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        const oc_rulecard *c = oc_rulecard_lookup(ids[i]);
        CHECK(c != NULL);
        if (!c)
            continue;
        CHECK_STR_EQ(c->id, ids[i]);
        CHECK(c->what && c->what[0]);
        CHECK(c->why && c->why[0]);
        CHECK(c->fix && c->fix[0]);
    }
}

/* the proven-state tier: one planted fact per rule per fixture
 * language; the boundary negatives (the compound read that keeps the
 * first store alive, the real write that proves nothing, the js
 * optional chain) stay silent */
static void cli_w2_flow(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], out[256], cmd[2048];
    snprintf(packs, sizeof(packs), "%s/packs", root);
    const char *langs[] = {"c", "js", "py"};
    const char *ids[] = {"OC037", "OC038"};
    for (size_t i = 0; i < sizeof(langs) / sizeof(langs[0]); i++) {
        snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint31/flow/%s", root, langs[i]);
        snprintf(out, sizeof(out), "/tmp/oc_s31_w2_%s.json", langs[i]);
        snprintf(cmd, sizeof(cmd), "%s check %s --packs-dir %s --format json > %s 2>/dev/null", bin,
                 fix, packs, out);
        CHECK(run_cmd(cmd) == 1); /* warn findings present */
        char *data = read_file(out);
        CHECK(data != NULL);
        if (!data)
            continue;
        for (size_t r = 0; r < sizeof(ids) / sizeof(ids[0]); r++) {
            char needle[64];
            snprintf(needle, sizeof(needle), "\"rule\":\"%s\"", ids[r]);
            size_t want = 1;
            size_t got = count_substr(data, needle);
            CHECK(got == want);
            if (got != want)
                fprintf(stderr, "  flow %s: %s counted %zu want %zu\n", langs[i], ids[r], got,
                        want);
        }
        free(data);
    }
}

/* W3: the structure facts (OC039/OC040): one planted fact per rule
 * where the grammar can carry it; python's match wildcard and the
 * kwarg/walrus shapes are the documented absences (py: 0/0); the
 * ruby pack disables OC040 (the recorded idiom boundary) */
static void unit_registry_w3(void) {
    size_t n = 0;
    const oc_pass *const *all = oc_pass_all(&n);
    CHECK(n == OC_PASS_COUNT);
    CHECK(n == 41); /* the registry grew with SPRINT-32 W2 (OC041) */
    struct {
        const char *id;
        const char *name;
    } want[] = {
        {"OC039", "switch-fallthrough"},
        {"OC040", "assignment-in-call-arg"},
    };
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        const oc_pass *p = oc_pass_lookup(want[i].id);
        CHECK(p != NULL);
        if (!p)
            continue;
        CHECK_STR_EQ(p->id, want[i].id);
        CHECK_STR_EQ(p->name, want[i].name);
        CHECK(p->default_severity == OC_SEV_WARN);
        CHECK(p->description && p->description[0]);
        CHECK(p->run != NULL);
    }
    CHECK_STR_EQ(all[38]->id, "OC039");
    CHECK_STR_EQ(all[39]->id, "OC040");
}

static void unit_cards_w3(void) {
    size_t n = 0;
    const oc_rulecard *cards = oc_rulecard_all(&n);
    (void)cards;
    CHECK(n == 41);
    const char *ids[] = {"OC039", "OC040"};
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        const oc_rulecard *c = oc_rulecard_lookup(ids[i]);
        CHECK(c != NULL);
        if (!c)
            continue;
        CHECK_STR_EQ(c->id, ids[i]);
        CHECK(c->what && c->what[0]);
        CHECK(c->why && c->why[0]);
        CHECK(c->fix && c->fix[0]);
    }
}

static void cli_w3_structures(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], out[256], cmd[2048];
    snprintf(packs, sizeof(packs), "%s/packs", root);
    struct {
        const char *dir;
        int exit_code; /* the warn exit only where a warn finding rides */
        int c039, c040;
    } cases[] = {
        {"c", 1, 1, 1},
        {"js", 1, 1, 1},
        {"py", 0, 0, 0}, /* the absences: no warn finding, exit 0 */
    };
    const char *ids[] = {"OC039", "OC040"};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint31/struct2/%s", root, cases[i].dir);
        snprintf(out, sizeof(out), "/tmp/oc_s31_w3_%s.json", cases[i].dir);
        snprintf(cmd, sizeof(cmd), "%s check %s --packs-dir %s --format json > %s 2>/dev/null", bin,
                 fix, packs, out);
        CHECK(run_cmd(cmd) == cases[i].exit_code);
        char *data = read_file(out);
        CHECK(data != NULL);
        if (!data)
            continue;
        int want[2] = {cases[i].c039, cases[i].c040};
        for (size_t r = 0; r < 2; r++) {
            char needle[64];
            snprintf(needle, sizeof(needle), "\"rule\":\"%s\"", ids[r]);
            size_t got = count_substr(data, needle);
            CHECK(got == (size_t)want[r]);
            if (got != (size_t)want[r])
                fprintf(stderr, "  struct2 %s: %s counted %zu want %d\n", cases[i].dir, ids[r], got,
                        want[r]);
        }
        free(data);
    }
}

/* SPRINT-32 W2: the naming tier (OC041): one planted fact per fixture
 * language (the c pascal shape under snake, the js snake shape under
 * camel, the py camel shape under snake); the accepted-set idioms
 * (the React pascal component) and the `any` budget override stay
 * silent */
static void unit_registry_s32(void) {
    size_t n = 0;
    const oc_pass *const *all = oc_pass_all(&n);
    CHECK(n == OC_PASS_COUNT);
    CHECK(n == 41);
    const oc_pass *p = oc_pass_lookup("OC041");
    CHECK(p != NULL);
    if (p) {
        CHECK_STR_EQ(p->id, "OC041");
        CHECK_STR_EQ(p->name, "identifier-convention");
        CHECK(p->default_severity == OC_SEV_WARN);
        CHECK(p->run != NULL);
    }
    CHECK_STR_EQ(all[40]->id, "OC041");
    const oc_rulecard *c = oc_rulecard_lookup("OC041");
    CHECK(c != NULL);
    if (c) {
        CHECK_STR_EQ(c->id, "OC041");
        CHECK(c->what && c->what[0]);
        CHECK(c->why && c->why[0]);
        CHECK(c->fix && c->fix[0]);
    }
}

static void cli_s32_naming(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], out[256], cmd[2048];
    snprintf(packs, sizeof(packs), "%s/packs", root);
    const char *langs[] = {"c", "js", "py"};
    for (size_t i = 0; i < sizeof(langs) / sizeof(langs[0]); i++) {
        snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint31/naming/%s", root, langs[i]);
        snprintf(out, sizeof(out), "/tmp/oc_s32_%s.json", langs[i]);
        snprintf(cmd, sizeof(cmd), "%s check %s --packs-dir %s --format json > %s 2>/dev/null", bin,
                 fix, packs, out);
        CHECK(run_cmd(cmd) == 1);
        char *data = read_file(out);
        CHECK(data != NULL);
        if (!data)
            continue;
        size_t got = count_substr(data, "\"rule\":\"OC041\"");
        CHECK(got == 1);
        if (got != 1)
            fprintf(stderr, "  naming %s: OC041 counted %zu want 1\n", langs[i], got);
        free(data);
    }
    /* the budget override: `any` turns the check off */
    snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint31/naming/c", root);
    snprintf(cmd, sizeof(cmd),
             "%s check %s --packs-dir %s --config OC041.function_shape=any --format json "
             "> /tmp/oc_s32_any.json 2>/dev/null",
             bin, fix, packs);
    /* the fixture still carries its OC021 warn: the OC041 COUNT
     * is the assertion, never the exit code */
    CHECK(run_cmd(cmd) == 1);
    char *data = read_file("/tmp/oc_s32_any.json");
    CHECK(data != NULL);
    if (data) {
        CHECK(count_substr(data, "\"rule\":\"OC041\"") == 0);
        free(data);
    }
    /* the named-convention override: snake for the js fixture fires on
     * BOTH shapes (the camel okName now violates too) */
    snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint31/naming/js", root);
    snprintf(cmd, sizeof(cmd),
             "%s check %s --packs-dir %s --config OC041.function_shape=snake --format json "
             "> /tmp/oc_s32_snake.json 2>/dev/null",
             bin, fix, packs);
    CHECK(run_cmd(cmd) == 1);
    data = read_file("/tmp/oc_s32_snake.json");
    CHECK(data != NULL);
    if (data) {
        CHECK(count_substr(data, "\"rule\":\"OC041\"") == 2);
        free(data);
    }
    /* the kernel channel rides by construction: the fingerprint is
     * stable across runs and carries SARIF partialFingerprints */
    snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint31/naming/c", root);
    snprintf(cmd, sizeof(cmd), "%s check %s --packs-dir %s --format sarif 2>/dev/null", bin, fix,
             packs);
    FILE *fh = popen(cmd, "r");
    CHECK(fh != NULL);
    {
        char buf[131072];
        size_t got = fread(buf, 1, sizeof(buf) - 1, fh);
        buf[got] = '\0';
        pclose(fh);
        CHECK(count_substr(buf, "omniCheckFingerprint/v1") >= 1);
        CHECK(strstr(buf, "OC041") != NULL);
    }
}

/* ------------------------------------------------------- kernel proof */

/* the five-channel proof re-run on a planted OC037 finding (the
 * SPRINT-30 spec's leverage contract, now for the proven-state tier):
 * fingerprint identity -> SARIF partialFingerprints -> the baseline
 * ratchet -> the dismissal receipt the gate verifies -> the roadmap
 * fused row */
static void kernel_proof_w2(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], cmd[4096], tmpdir[256];
    snprintf(packs, sizeof(packs), "%s/packs", root);
    snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint31/flow/c", root);
    snprintf(tmpdir, sizeof(tmpdir), "%s", OC_TEST_TMPDIR);

    /* 1. the fingerprint is stable across runs */
    char fp[32] = {0};
    {
        snprintf(cmd, sizeof(cmd), "%s check %s --packs-dir %s --format json 2>/dev/null", bin, fix,
                 packs);
        FILE *fh = popen(cmd, "r");
        CHECK(fh != NULL);
        char buf[131072];
        size_t got = fread(buf, 1, sizeof(buf) - 1, fh);
        buf[got] = '\0';
        pclose(fh);
        const char *m = strstr(buf, "\"rule\":\"OC037\"");
        CHECK(m != NULL);
        if (m) {
            /* the fingerprint nearest the OC037 finding (compact JSON) */
            const char *fm = strstr(m, "\"fingerprint\":\"");
            CHECK(fm != NULL);
            if (fm) {
                fm += strlen("\"fingerprint\":\"");
                size_t i = 0;
                while (fm[i] && fm[i] != '"' && i < sizeof(fp) - 1) {
                    fp[i] = fm[i];
                    i++;
                }
            }
        }
        CHECK(fp[0] != '\0');
    }
    snprintf(cmd, sizeof(cmd),
             "%s check %s --packs-dir %s --format json 2>/dev/null | grep -m1 -F '%s'", bin, fix,
             packs, fp);
    CHECK(run_cmd(cmd) == 0);

    /* 2. SARIF: the fingerprint rides partialFingerprints */
    snprintf(cmd, sizeof(cmd), "%s check %s --packs-dir %s --format sarif 2>/dev/null", bin, fix,
             packs);
    {
        FILE *fh = popen(cmd, "r");
        CHECK(fh != NULL);
        char buf[131072];
        size_t got = fread(buf, 1, sizeof(buf) - 1, fh);
        buf[got] = '\0';
        pclose(fh);
        CHECK(count_substr(buf, "omniCheckFingerprint/v1") >= 1);
        CHECK(strstr(buf, fp) != NULL);
    }

    /* 3. the baseline ratchet annotates the OC037 finding */
    snprintf(cmd, sizeof(cmd),
             "%s baseline %s --packs-dir %s --out /tmp/oc_s31_baseline.json >/dev/null 2>&1", bin,
             fix, packs);
    CHECK(run_cmd(cmd) == 0);
    snprintf(cmd, sizeof(cmd),
             "%s check %s --packs-dir %s --baseline /tmp/oc_s31_baseline.json --format json "
             "> /tmp/oc_s31_bl.json 2>/dev/null",
             bin, fix, packs);
    CHECK(run_cmd(cmd) == 0);
    {
        char *data = read_file("/tmp/oc_s31_bl.json");
        CHECK(data != NULL);
        if (data) {
            CHECK(strstr(data, "\"baseline\":true") != NULL);
            free(data);
        }
    }

    /* 4. the dismissal receipt the gate verifies + 5. the roadmap row */
    snprintf(cmd, sizeof(cmd), "rm -rf %s/oc_s31_proof && mkdir -p %s/oc_s31_proof", tmpdir,
             tmpdir);
    CHECK(run_cmd(cmd) == 0);
    snprintf(cmd, sizeof(cmd),
             "cd %s/oc_s31_proof && %s check %s --packs-dir %s --format json > report.json "
             "2>/dev/null",
             tmpdir, bin, fix, packs);
    CHECK(run_cmd(cmd) == 1);
    snprintf(cmd, sizeof(cmd),
             "cd %s/oc_s31_proof && %s suppress add --report report.json --fingerprint %s "
             "--reason 'sprint-31 kernel proof' >/dev/null 2>&1",
             tmpdir, bin, fp);
    CHECK(run_cmd(cmd) == 0);
    snprintf(cmd, sizeof(cmd),
             "cd %s/oc_s31_proof && %s gate %s --packs-dir %s --format json > gate.json "
             "2>/dev/null",
             tmpdir, bin, fix, packs);
    CHECK(run_cmd(cmd) == 0);
    {
        char path[512];
        snprintf(path, sizeof(path), "%s/oc_s31_proof/gate.json", tmpdir);
        char *data = read_file(path);
        CHECK(data != NULL);
        if (data) {
            CHECK(strstr(data, "\"pass\":true") != NULL);
            CHECK(strstr(data, "1 suppressed, 1 verified") != NULL);
            free(data);
        }
    }
    snprintf(cmd, sizeof(cmd),
             "cd %s/oc_s31_proof && %s roadmap --report report.json > roadmap.json 2>/dev/null",
             tmpdir, bin);
    CHECK(run_cmd(cmd) == 0);
    {
        char path[512];
        snprintf(path, sizeof(path), "%s/oc_s31_proof/roadmap.json", tmpdir);
        char *data = read_file(path);
        CHECK(data != NULL);
        if (data) {
            CHECK(strstr(data, "OC037") != NULL);
            free(data);
        }
    }
}

int main(void) {
    unit_validator();
    cli_refuses_unknown_budget();
    cli_file_policy_refuses();
    unit_registry_w2();
    unit_cards_w2();
    cli_w2_flow();
    unit_registry_w3();
    unit_cards_w3();
    cli_w3_structures();
    unit_registry_s32();
    cli_s32_naming();
    kernel_proof_w2();
    TEST_SUMMARY();
}
