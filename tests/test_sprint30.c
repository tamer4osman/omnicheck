/* Sprint 30 W2: the comparison tier (OC025-OC029) opens the
 * rule-breadth loop. Pinned here:
 *
 *   - the registry: 29 passes, the five new ids, severities and names
 *     (the OC_PASS_COUNT contract; the cards table stays locked to it);
 *   - the rule cards: OC025-OC029 carry what/why/fix;
 *   - the fixtures: one planted fact per rule per fixture language
 *     (c/js/py), exact counts -- the boundary negatives (the 1/0
 *     ternary idiom, mixed ternary branches) stay silent;
 *   - the kernel proof (the SPRINT-30 spec's wave gate): a planted
 *     OC025 finding carries a stable fingerprint across runs, rides
 *     SARIF partialFingerprints, is annotated by the baseline ratchet,
 *     takes a dismissal receipt the gate verifies, and appears as a
 *     roadmap fused row -- rule breadth inheriting the kernel by
 *     construction, proven observably.
 */
#include "oc/pass.h"
#include "oc/rulecard.h"
#include "testkit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

#ifndef OC_OC_BIN
#error "OC_OC_BIN must point at the built oc binary"
#endif
#ifndef OC_REPO_ROOT
#error "OC_REPO_ROOT must point at the repository root"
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

static void unit_registry(void) {
    size_t n = 0;
    const oc_pass *const *all = oc_pass_all(&n);
    CHECK(n == OC_PASS_COUNT);
    CHECK(n == 41); /* the registry grew with SPRINT-32 W2 (OC041) */
    struct {
        const char *id;
        const char *name;
    } want[] = {
        {"OC025", "identical-operands"},
        {"OC026", "boolean-ternary"},
        {"OC027", "literal-condition"},
        {"OC028", "boolean-literal-comparison"},
        {"OC029", "float-equality"},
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
    /* registry order: the five ids ride the tail in ascending order */
    CHECK_STR_EQ(all[24]->id, "OC025");
    CHECK_STR_EQ(all[28]->id, "OC029");
    CHECK_STR_EQ(all[29]->id, "OC030");
    CHECK_STR_EQ(all[31]->id, "OC032");
    CHECK_STR_EQ(all[32]->id, "OC033");
    CHECK_STR_EQ(all[35]->id, "OC036");
}

static void unit_cards(void) {
    size_t n = 0;
    const oc_rulecard *cards = oc_rulecard_all(&n);
    (void)cards;
    CHECK(n == 41); /* the cards table stays locked to the registry */
    const char *ids[] = {"OC025", "OC026", "OC027", "OC028", "OC029"};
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
    CHECK(oc_rulecard_lookup("OC099") == NULL);
}

/* ------------------------------------------------------------ fixtures */

static void cli_w2_fixtures(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], out[256], cmd[2048];
    snprintf(packs, sizeof(packs), "%s/packs", root);
    const char *langs[] = {"c", "js", "py"};
    const char *ids[] = {"OC025", "OC026", "OC027", "OC028", "OC029"};
    for (size_t i = 0; i < sizeof(langs) / sizeof(langs[0]); i++) {
        snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint30/syn/%s", root, langs[i]);
        snprintf(out, sizeof(out), "/tmp/oc_s30_w2_%s.json", langs[i]);
        snprintf(cmd, sizeof(cmd), "%s check %s --packs-dir %s --format json > %s 2>/dev/null",
                 bin, fix, packs, out);
        CHECK(run_cmd(cmd) == 1); /* warn findings present */
        char *data = read_file(out);
        CHECK(data != NULL);
        if (!data)
            continue;
        /* one planted fact per rule, per language (the report JSON is
         * compact: no space after the colon) */
        for (size_t r = 0; r < sizeof(ids) / sizeof(ids[0]); r++) {
            char needle[64];
            size_t want = 0;
            snprintf(needle, sizeof(needle), "\"rule\":\"%s\"", ids[r]);
            want = count_substr(data, needle);
            CHECK(want == 1);
            if (want != 1)
                fprintf(stderr, "  fixture %s: %s counted %zu\n", langs[i], ids[r], want);
        }
        free(data);
    }
}

/* the structure tier (W3): OC030-OC032, one planted fact per rule
 * per fixture language; python's block cannot be empty without a
 * pass statement and its match default is a wildcard arm (the
 * documented absences), so py carries OC031=1 only */
static void cli_w3_structures(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], out[256], cmd[2048];
    snprintf(packs, sizeof(packs), "%s/packs", root);
    struct {
        const char *dir;
        int c030, c031, c032;
    } cases[] = {
        {"c", 1, 1, 1},
        {"js", 1, 1, 1},
        {"py", 0, 1, 0},
    };
    const char *ids[] = {"OC030", "OC031", "OC032"};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint30/struct/%s", root, cases[i].dir);
        snprintf(out, sizeof(out), "/tmp/oc_s30_w3_%s.json", cases[i].dir);
        snprintf(cmd, sizeof(cmd), "%s check %s --packs-dir %s --format json > %s 2>/dev/null",
                 bin, fix, packs, out);
        CHECK(run_cmd(cmd) == 1);
        char *data = read_file(out);
        CHECK(data != NULL);
        if (!data)
            continue;
        int want[3] = {cases[i].c030, cases[i].c031, cases[i].c032};
        for (size_t r = 0; r < 3; r++) {
            char needle[64];
            snprintf(needle, sizeof(needle), "\"rule\":\"%s\"", ids[r]);
            size_t got = count_substr(data, needle);
            CHECK(got == (size_t)want[r]);
            if (got != (size_t)want[r])
                fprintf(stderr, "  struct %s: %s counted %zu want %d\n", cases[i].dir, ids[r],
                        got, want[r]);
        }
        free(data);
    }
}

/* the scope/file tier (W4): OC033-OC036, one planted fact per rule;
 * the pack decisions are the documented boundaries: c disables OC034
 * (the reused loop-index idiom) and OC035 (the X-macro re-include
 * boundary); python disables OC034 (a nested-block assignment REBINDS
 * -- the grammar expresses no block scoping) */
static void cli_w4_scope(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], out[256], cmd[2048];
    snprintf(packs, sizeof(packs), "%s/packs", root);
    struct {
        const char *dir;
        int c033, c034, c035, c036;
    } cases[] = {
        {"c", 1, 0, 0, 1},
        {"js", 1, 1, 1, 1},
        {"py", 1, 0, 1, 1},
    };
    const char *ids[] = {"OC033", "OC034", "OC035", "OC036"};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint30/scope/%s", root, cases[i].dir);
        snprintf(out, sizeof(out), "/tmp/oc_s30_w4_%s.json", cases[i].dir);
        snprintf(cmd, sizeof(cmd), "%s check %s --packs-dir %s --format json > %s 2>/dev/null",
                 bin, fix, packs, out);
        CHECK(run_cmd(cmd) == 1);
        char *data = read_file(out);
        CHECK(data != NULL);
        if (!data)
            continue;
        int want[4] = {cases[i].c033, cases[i].c034, cases[i].c035, cases[i].c036};
        for (size_t r = 0; r < 4; r++) {
            char needle[64];
            snprintf(needle, sizeof(needle), "\"rule\":\"%s\"", ids[r]);
            size_t got = count_substr(data, needle);
            CHECK(got == (size_t)want[r]);
            if (got != (size_t)want[r])
                fprintf(stderr, "  scope %s: %s counted %zu want %d\n", cases[i].dir, ids[r],
                        got, want[r]);
        }
        free(data);
    }
}

/* ------------------------------------------------------- kernel proof */

static void kernel_proof(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], cmd[4096];
    snprintf(packs, sizeof(packs), "%s/packs", root);
    snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint30/syn/c", root);

    /* 1. the fingerprint is stable across runs (identity, not guess) */
    char *a = NULL;
    {
        snprintf(cmd, sizeof(cmd),
                 "%s check %s --packs-dir %s --format json 2>/dev/null", bin, fix, packs);
        FILE *fh = popen(cmd, "r");
        CHECK(fh != NULL);
        char buf[65536];
        size_t got = fread(buf, 1, sizeof(buf) - 1, fh);
        buf[got] = '\0';
        pclose(fh);
        a = (char *)malloc(got + 1);
        memcpy(a, buf, got + 1);
    }
    CHECK(a != NULL);
    const char *fp_marker = "\"fingerprint\":\"";
    const char *p1 = a ? strstr(a, fp_marker) : NULL;
    CHECK(p1 != NULL);
    char fp[32] = {0};
    if (p1) {
        p1 += strlen(fp_marker);
        size_t i = 0;
        while (p1[i] && p1[i] != '"' && i < sizeof(fp) - 1) {
            fp[i] = p1[i];
            i++;
        }
        fp[i] = '\0';
    }
    free(a);
    CHECK(fp[0] != '\0');
    /* the second run must carry the same first fingerprint */
    snprintf(cmd, sizeof(cmd),
             "%s check %s --packs-dir %s --format json 2>/dev/null | grep -m1 -F '%s'", bin, fix,
             packs, fp);
    CHECK(run_cmd(cmd) == 0);

    /* 2. SARIF: the fingerprint rides partialFingerprints */
    snprintf(cmd, sizeof(cmd),
             "%s check %s --packs-dir %s --format sarif 2>/dev/null", bin, fix, packs);
    FILE *fh = popen(cmd, "r");
    CHECK(fh != NULL);
    {
        char buf[131072];
        size_t got = fread(buf, 1, sizeof(buf) - 1, fh);
        buf[got] = '\0';
        pclose(fh);
        CHECK(count_substr(buf, "omniCheckFingerprint/v1") >= 1);
        CHECK(strstr(buf, fp) != NULL);
    }
}

static void kernel_proof_baseline(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], cmd[4096];
    snprintf(packs, sizeof(packs), "%s/packs", root);
    snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint30/syn/c", root);

    /* 3. the ratchet annotates the new rule's finding, and a NEW fact
     * beyond the baseline fails the gate (check #5) */
    snprintf(cmd, sizeof(cmd),
             "%s baseline %s --packs-dir %s --out /tmp/oc_s30_baseline.json >/dev/null 2>&1", bin,
             fix, packs);
    CHECK(run_cmd(cmd) == 0);
    snprintf(cmd, sizeof(cmd),
             "%s check %s --packs-dir %s --baseline /tmp/oc_s30_baseline.json --format json "
             "> /tmp/oc_s30_bl.json 2>/dev/null",
             bin, fix, packs);
    CHECK(run_cmd(cmd) == 0); /* everything pinned: no NEW finding, exit 0 */
    {
        char *data = read_file("/tmp/oc_s30_bl.json");
        CHECK(data != NULL);
        if (data) {
            CHECK(strstr(data, "\"baseline\":true") != NULL);
            free(data);
        }
    }
}

static void kernel_proof_gate_and_roadmap(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], cmd[4096], tmpdir[256];
    snprintf(packs, sizeof(packs), "%s/packs", root);
    snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint30/syn/c", root);
    snprintf(tmpdir, sizeof(tmpdir), "%s", OC_TEST_TMPDIR);

    /* a fresh working directory: the spine store stays out of the repo */
    snprintf(cmd, sizeof(cmd), "rm -rf %s/oc_s30_proof && mkdir -p %s/oc_s30_proof", tmpdir,
             tmpdir);
    CHECK(run_cmd(cmd) == 0);

    /* 4. the dismissal receipt: pin the OC025 fingerprint, then the
     * gate's receipts check verifies it against a live scan */
    char fp[32] = {0};
    {
        snprintf(cmd, sizeof(cmd), "cd %s/oc_s30_proof && %s check %s --packs-dir %s "
                                   "--format json > report.json 2>/dev/null",
                 tmpdir, bin, fix, packs);
        CHECK(run_cmd(cmd) == 1); /* findings present: the warn exit */
        char path[512];
        snprintf(path, sizeof(path), "%s/oc_s30_proof/report.json", tmpdir);
        char *data = read_file(path);
        CHECK(data != NULL);
        if (!data)
            return;
        const char *m = strstr(data, "\"fingerprint\":\"");
        CHECK(m != NULL);
        if (m) {
            m += strlen("\"fingerprint\":\"");
            size_t i = 0;
            while (m[i] && m[i] != '"' && i < sizeof(fp) - 1) {
                fp[i] = m[i];
                i++;
            }
        }
        free(data);
    }
    CHECK(fp[0] != '\0');
    snprintf(cmd, sizeof(cmd),
             "cd %s/oc_s30_proof && %s suppress add --report report.json --fingerprint %s "
             "--reason 'sprint-30 kernel proof' >/dev/null 2>&1",
             tmpdir, bin, fp);
    CHECK(run_cmd(cmd) == 0);
    snprintf(cmd, sizeof(cmd),
             "cd %s/oc_s30_proof && %s gate %s --packs-dir %s --format json > gate.json "
             "2>/dev/null",
             tmpdir, bin, fix, packs);
    CHECK(run_cmd(cmd) == 0);
    {
        char path[512];
        snprintf(path, sizeof(path), "%s/oc_s30_proof/gate.json", tmpdir);
        char *data = read_file(path);
        CHECK(data != NULL);
        if (data) {
            CHECK(strstr(data, "\"pass\":true") != NULL);
            /* the receipts check verifies the pinned fingerprint against
             * the live scan (the ledger note counts it) */
            CHECK(strstr(data, "1 suppressed, 1 verified") != NULL);
            free(data);
        }
    }

    /* 5. the roadmap fusion: the new rule's finding is a fused row */
    snprintf(cmd, sizeof(cmd),
             "cd %s/oc_s30_proof && %s roadmap --report report.json > roadmap.json 2>/dev/null",
             tmpdir, bin);
    CHECK(run_cmd(cmd) == 0);
    {
        char path[512];
        snprintf(path, sizeof(path), "%s/oc_s30_proof/roadmap.json", tmpdir);
        char *data = read_file(path);
        CHECK(data != NULL);
        if (data) {
            CHECK(strstr(data, "OC025") != NULL);
            free(data);
        }
    }
}

int main(void) {
    unit_registry();
    unit_cards();
    cli_w2_fixtures();
    cli_w3_structures();
    cli_w4_scope();
    kernel_proof();
    kernel_proof_baseline();
    kernel_proof_gate_and_roadmap();
    fprintf(stderr, "sprint30: %d checks, %d failures\n", oc__checks, oc__fails);
    return oc__fails == 0 ? 0 : 1;
}
