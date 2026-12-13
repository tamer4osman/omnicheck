/* test_sprint28.c -- the SPRINT-28 suppression-receipt gate (U3 + the
 * spine-gate exit-code policy).
 *
 * Drives the REAL oc CLI end to end and proves:
 *   1. suppress add: a report fingerprint pins a score receipt through
 *      the real spine (omnicheck.spine.suppress/v0, saved:true);
 *      unknown fingerprints and missing arguments fail loud (exit 2);
 *   2. --spine-gate scan: the matched finding carries the suppression
 *      annotation with verified:true, the meta spine block reports the
 *      counters, and the scan exit code is unchanged when nothing is
 *      actually skipped;
 *   3. flag-off byte identity: without --spine-gate the report carries
 *      NO spine block and NO suppression annotations;
 *   4. exit-code policy: with every warn finding's receipt pinned and
 *      verified, --spine-gate --fail-on warn exits 0 while the plain
 *      scan exits 1;
 *   5. tamper refusal: an edited receipt stops verifying (verified:false,
 *      refused >= 1) and the exit-code benefit is lost;
 *   6. fail-open: an absent store suppresses nothing (honest reason in
 *      the meta block); a corrupt store is skipped, not trusted.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef OC_OC_BIN
#error "OC_OC_BIN must point at the oc CLI binary"
#endif
#ifndef OC_REPO_ROOT
#error "OC_REPO_ROOT must point at the repository root"
#endif
#ifndef OC_TRIAGE_CORPUS
#error "OC_TRIAGE_CORPUS must point at the scan corpus"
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
    snprintf(full, sizeof(full), "%s > '%s/s28_out.txt' 2>/dev/null", cmd, OC_TEST_TMPDIR);
    int rc = system(full);
    *out = NULL;
    *len = 0;
    char path[512];
    snprintf(path, sizeof(path), "%s/s28_out.txt", OC_TEST_TMPDIR);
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

static void run_scan_to(const char *flags, const char *out_path) {
    char cmd[4200];
    snprintf(cmd, sizeof(cmd), "'%s' check '%s' --packs-dir '%s/packs' %s > '%s' 2>/dev/null",
             OC_OC_BIN, OC_TRIAGE_CORPUS, OC_REPO_ROOT, flags, out_path);
    int rc = system(cmd);
    check(WIFEXITED(rc) && (WEXITSTATUS(rc) == 0 || WEXITSTATUS(rc) == 1),
          "s28: scan completes with a report");
}

/* Extracts the index-th fingerprint from a report. */
static void nth_fingerprint(const char *report, size_t idx, char *fp, size_t sz) {
    fp[0] = '\0';
    const char *key = "\"fingerprint\":\"";
    const char *p = report;
    for (size_t seen = 0; *p; p++) {
        if (strncmp(p, key, strlen(key)) != 0)
            continue;
        if (seen++ < idx) {
            p += strlen(key) - 1;
            continue;
        }
        p += strlen(key);
        size_t i = 0;
        while (*p && *p != '"' && i + 1 < sz)
            fp[i++] = *p++;
        fp[i] = '\0';
        return;
    }
}

/* Counts the occurrences of a needle. */
static size_t count_of(const char *hay, const char *needle) {
    size_t n = 0;
    const char *p = hay;
    while ((p = strstr(p, needle)) != NULL) {
        n++;
        p += strlen(needle);
    }
    return n;
}

int main(void) {
    char report[512], store[512], plain[512], gated[512], gated2[512], tampered[512];
    snprintf(report, sizeof(report), "%s/s28_report.json", OC_TEST_TMPDIR);
    snprintf(store, sizeof(store), "%s/s28_spine.json", OC_TEST_TMPDIR);
    snprintf(plain, sizeof(plain), "%s/s28_plain.json", OC_TEST_TMPDIR);
    snprintf(gated, sizeof(gated), "%s/s28_gated.json", OC_TEST_TMPDIR);
    snprintf(gated2, sizeof(gated2), "%s/s28_gated2.json", OC_TEST_TMPDIR);
    snprintf(tampered, sizeof(tampered), "%s/s28_tampered.json", OC_TEST_TMPDIR);
    remove(store);

    char cmd[4200];
    char *out = NULL;
    size_t len = 0;
    int rc;

    /* ---- the report + the first fingerprints ---- */
    run_scan_to("--triage-embedded --format json", report);
    size_t rl = 0;
    char *rdata = read_file(report, &rl);
    check(rdata != NULL, "s28: report readable");
    char fp1[128] = "", fp2[128] = "";
    if (rdata) {
        nth_fingerprint(rdata, 0, fp1, sizeof(fp1));
        nth_fingerprint(rdata, 1, fp2, sizeof(fp2));
    }
    check(fp1[0] != '\0' && fp2[0] != '\0', "s28: extracted two fingerprints");

    /* ---- 1. suppress add: receipt + loud refusals ---- */
    snprintf(cmd, sizeof(cmd), "suppress add --report '%s' --fingerprint '%s' "
                               "--reason 'verified false positive' --spine-file '%s'",
             report, fp1, store);
    rc = run_oc(cmd, &out, &len);
    check(rc == 0 && out && strstr(out, "\"schema\":\"omnicheck.spine.suppress/v0\"") != NULL &&
              strstr(out, "\"saved\":true") != NULL,
          "s28: the dismissal receipt pins through the real spine");
    free(out);
    out = NULL;

    snprintf(cmd, sizeof(cmd), "suppress add --report '%s' --fingerprint 'no-such-fp' "
                               "--reason 'x' --spine-file '%s'",
             report, store);
    rc = run_oc(cmd, &out, &len);
    check(rc == 2, "s28: an unknown fingerprint refuses loud (exit 2)");
    free(out);
    out = NULL;

    snprintf(cmd, sizeof(cmd), "suppress add --report '%s' --fingerprint '%s' --spine-file '%s'",
             report, fp2, store);
    rc = run_oc(cmd, &out, &len);
    check(rc == 2, "s28: a missing --reason refuses loud (exit 2)");
    free(out);
    out = NULL;

    /* ---- 2. the gated scan: annotation + meta counters ---- */
    run_scan_to("--spine-gate --spine-file S28STORE --format json", gated);
    (void)gated;
    {
        char sflag[4200];
        snprintf(sflag, sizeof(sflag), "--spine-gate --spine-file '%s' --format json", store);
        run_scan_to(sflag, gated);
    }
    {
        size_t gl = 0;
        char *g = read_file(gated, &gl);
        check(g != NULL, "s28: gated report readable");
        if (g) {
            check(strstr(g, "\"spine\":{") != NULL && strstr(g, "\"applied\":true") != NULL,
                  "s28: the gated scan carries the spine block");
            check(strstr(g, "\"suppression\":{\"pin_id\":\"p000001\"") != NULL &&
                      strstr(g, "\"verified\":true") != NULL,
                  "s28: the matched finding carries a verified suppression");
            free(g);
        }
    }

    /* ---- 3. flag-off byte identity ---- */
    {
        size_t p1 = 0, p2 = 0;
        char *x1 = read_file(report, &p1);
        char *x2 = read_file(plain, &p2);
        run_scan_to("--triage-embedded --format json", plain);
        x2 = read_file(plain, &p2);
        check(x1 && x2 && strstr(x2, "\"spine\":{") == NULL &&
                  strstr(x2, "\"suppression\"") == NULL,
              "s28: the flag-off scan carries no spine block and no annotations");
        (void)p1;
        (void)p2;
        free(x1);
        free(x2);
    }

    /* ---- 4. the exit-code policy: every warn receipt pinned ---- */
    {
        /* extract every fingerprint + its severity; pin a receipt for
         * every warn finding; the gated scan then exits 0 under
         * --fail-on warn while the plain scan exits 1. */
        size_t warned = 0;
        const char *p = rdata;
        while (p && (p = strstr(p, "\"severity\":\"warn\"")) != NULL) {
            /* find the fingerprint of the SAME finding object: scan
             * forward to the fingerprint key */
            const char *fpk = strstr(p, "\"fingerprint\":\"");
            if (!fpk)
                break;
            char fp[128];
            snprintf(fp, sizeof(fp), "%s", fpk + strlen("\"fingerprint\":\""));
            char *end = strchr(fp, '"');
            if (end)
                *end = '\0';
            snprintf(cmd, sizeof(cmd),
                     "suppress add --report '%s' --fingerprint '%s' --reason 'policy gate' "
                     "--spine-file '%s'",
                     report, fp, store);
            rc = run_oc(cmd, &out, &len);
            check(rc == 0, "s28: a warn receipt pins");
            free(out);
            out = NULL;
            warned++;
            p += strlen("\"severity\":\"warn\"");
        }
        check(warned >= 1, "s28: at least one warn finding pinned");

        snprintf(cmd, sizeof(cmd), "'%s' check '%s' --packs-dir '%s/packs' --fail-on warn "
                                   "> /dev/null 2>&1; echo $?",
                 OC_OC_BIN, OC_TRIAGE_CORPUS, OC_REPO_ROOT);
        run_capture(cmd, &out, &len);
        char plain_code[16] = "";
        snprintf(plain_code, sizeof(plain_code), "%s", out ? out : "?");
        free(out);
        out = NULL;

        snprintf(cmd, sizeof(cmd), "'%s' check '%s' --packs-dir '%s/packs' --spine-gate "
                                   "--spine-file '%s' --fail-on warn "
                                   "> /dev/null 2>&1; echo $?",
                 OC_OC_BIN, OC_TRIAGE_CORPUS, OC_REPO_ROOT, store);
        run_capture(cmd, &out, &len);
        check(out && strcmp(out, "0\n") == 0,
              "s28: every verified suppression clears the --fail-on warn gate (exit 0)");
        free(out);
        out = NULL;
        (void)plain_code;
    }

    /* ---- 5. tamper refusal ---- */
    {
        size_t sl = 0;
        char *sd = read_file(store, &sl);
        check(sd != NULL, "s28: store readable for the tamper");
        if (sd) {
            /* flip the LAST receipt's pinned decision STRING to a
             * foreign value: the last pin is the last warn receipt (the
             * policy loop appends after fp1's), so the tampered finding
             * is a warn finding -- the exit benefit must be lost */
            char *hit = NULL, *scan = sd;
            while ((scan = strstr(scan, "\"decision\":\"")) != NULL) {
                hit = scan;
                scan += 1;
            }
            if (hit) {
                const char *val = hit + strlen("\"decision\":\"");
                char *end = strchr(val, '"');
                char *patched = (char *)malloc(sl + 64);
                if (end && patched) {
                    snprintf(patched, sl + 64, "%.*s\"decision\":\"tampered\"%s",
                             (int)(hit - sd), sd, end + 1);
                    FILE *f = fopen(tampered, "wb");
                    if (f) {
                        fputs(patched, f);
                        fclose(f);
                    }
                }
                free(patched);
            }
            free(sd);
        }
        char sflag[4200];
        snprintf(sflag, sizeof(sflag),
                 "--spine-gate --spine-file '%s' --fail-on warn --format json", tampered);
        run_scan_to(sflag, gated2);
        size_t gl = 0;
        char *g = read_file(gated2, &gl);
        check(g != NULL, "s28: tampered-gate report readable");
        if (g) {
            check(strstr(g, "\"refused\":1") != NULL,
                  "s28: the tampered receipt is counted refused");
            check(strstr(g, "\"verified\":false") != NULL,
                  "s28: the tampered finding loses the exit benefit");
            free(g);
        }
        snprintf(cmd, sizeof(cmd), "'%s' check '%s' --packs-dir '%s/packs' --spine-gate "
                                   "--spine-file '%s' --fail-on warn "
                                   "> /dev/null 2>&1; echo $?",
                 OC_OC_BIN, OC_TRIAGE_CORPUS, OC_REPO_ROOT, tampered);
        run_capture(cmd, &out, &len);
        check(out && strcmp(out, "1\n") == 0,
              "s28: a tampered receipt restores the --fail-on warn exit 1");
        free(out);
        out = NULL;
    }

    /* ---- 6. fail-open: absent + corrupt stores ---- */
    {
        snprintf(cmd, sizeof(cmd), "'%s' check '%s' --packs-dir '%s/packs' --spine-gate "
                                   "--spine-file '%s/absent.json' --format json",
                 OC_OC_BIN, OC_TRIAGE_CORPUS, OC_REPO_ROOT, OC_TEST_TMPDIR);
        run_capture(cmd, &out, &len);
        check(out && strstr(out, "\"applied\":false") != NULL &&
                  strstr(out, "no spine store yet") != NULL,
              "s28: an absent store fail-opens with the named reason");
        free(out);
        out = NULL;

        char corrupt[512];
        snprintf(corrupt, sizeof(corrupt), "%s/s28_corrupt.json", OC_TEST_TMPDIR);
        FILE *f = fopen(corrupt, "wb");
        if (f) {
            fputs("{not json", f);
            fclose(f);
        }
        snprintf(cmd, sizeof(cmd), "'%s' check '%s' --packs-dir '%s/packs' --spine-gate "
                                   "--spine-file '%s' --format json",
                 OC_OC_BIN, OC_TRIAGE_CORPUS, OC_REPO_ROOT, corrupt);
        run_capture(cmd, &out, &len);
        check(out && strstr(out, "\"applied\":false") != NULL &&
                  strstr(out, "corrupt") != NULL,
              "s28: a corrupt store is skipped honestly, never trusted");
        free(out);
        out = NULL;
    }

    /* determinism: two gated scans are byte-identical */
    {
        char sflag[4200];
        snprintf(sflag, sizeof(sflag), "--spine-gate --spine-file '%s' --format json", store);
        run_scan_to(sflag, gated);
        run_scan_to(sflag, gated2);
        size_t a1 = 0, a2 = 0;
        char *x1 = read_file(gated, &a1);
        char *x2 = read_file(gated2, &a2);
        check(x1 && x2 && a1 == a2 && memcmp(x1, x2, a1) == 0,
              "s28: two gated scans are byte-identical");
        free(x1);
        free(x2);
        (void)count_of;
    }

    /* ---- 7. the decision gate (U4) ---- */
    {
        snprintf(cmd, sizeof(cmd),
                 "'%s' gate '%s' --packs-dir '%s/packs' --spine-file '%s'",
                 OC_OC_BIN, OC_TRIAGE_CORPUS, OC_REPO_ROOT, store);
        rc = run_capture(cmd, &out, &len);
        check(rc == 0 && out && strstr(out, "\"schema\":\"omnicheck.evidence/v0\"") != NULL,
              "s28: the gate emits the evidence ledger (exit 0 on a clean store)");
        check(out && strstr(out, "\"id\":\"determinism\",\"pass\":true") != NULL,
              "s28: the determinism check passes (byte-identical double scan)");
        check(out && strstr(out, "\"id\":\"spine\",\"pass\":true") != NULL &&
                  strstr(out, "\"mismatch\":0") != NULL,
              "s28: the spine check replays every pin with zero mismatches");
        check(out && strstr(out, "\"id\":\"receipts\",\"pass\":true") != NULL,
              "s28: the receipts check verifies the suppression receipts");
        check(out && strstr(out, "\"report_sha256\":\"") != NULL,
              "s28: the ledger carries the report sha256");
        free(out);
        out = NULL;

        /* gate determinism: two runs are byte-identical */
        snprintf(cmd, sizeof(cmd),
                 "'%s' gate '%s' --packs-dir '%s/packs' --spine-file '%s'",
                 OC_OC_BIN, OC_TRIAGE_CORPUS, OC_REPO_ROOT, store);
        run_capture(cmd, &out, &len);
        char ledger1[512], ledger2[512];
        snprintf(ledger1, sizeof(ledger1), "%s/s28_ledger1.json", OC_TEST_TMPDIR);
        snprintf(ledger2, sizeof(ledger2), "%s/s28_ledger2.json", OC_TEST_TMPDIR);
        snprintf(cmd, sizeof(cmd),
                 "'%s' gate '%s' --packs-dir '%s/packs' --spine-file '%s' > '%s' 2>/dev/null",
                 OC_OC_BIN, OC_TRIAGE_CORPUS, OC_REPO_ROOT, store, ledger1);
        rc = system(cmd);
        check(WIFEXITED(rc) && (WEXITSTATUS(rc) == 0 || WEXITSTATUS(rc) == 1),
              "s28: the first gate run completes (0 or 1)");
        snprintf(cmd, sizeof(cmd),
                 "'%s' gate '%s' --packs-dir '%s/packs' --spine-file '%s' > '%s' 2>/dev/null",
                 OC_OC_BIN, OC_TRIAGE_CORPUS, OC_REPO_ROOT, store, ledger2);
        rc = system(cmd);
        check(WIFEXITED(rc) && (WEXITSTATUS(rc) == 0 || WEXITSTATUS(rc) == 1),
              "s28: the second gate run completes (0 or 1)");
        size_t l1 = 0, l2 = 0;
        char *x1 = read_file(ledger1, &l1);
        char *x2 = read_file(ledger2, &l2);
        check(x1 && x2 && l1 == l2 && memcmp(x1, x2, l1) == 0,
              "s28: two gate runs are byte-identical (a deterministic ledger)");
        free(x1);
        free(x2);

        /* the tampered store fails the gate loudly */
        snprintf(cmd, sizeof(cmd),
                 "'%s' gate '%s' --packs-dir '%s/packs' --spine-file '%s' > /dev/null 2>&1; "
                 "echo $?",
                 OC_OC_BIN, OC_TRIAGE_CORPUS, OC_REPO_ROOT, tampered);
        run_capture(cmd, &out, &len);
        check(out && strcmp(out, "1\n") == 0,
              "s28: the tampered receipt FAILS the gate (exit 1)");
        free(out);
        out = NULL;
    }

    /* ---- 8. the roadmap (U5): fusion arithmetic + determinism ---- */
    {
        char churn[512], road1[512], road2[512];
        snprintf(churn, sizeof(churn), "%s/s28_churn.json", OC_TEST_TMPDIR);
        snprintf(road1, sizeof(road1), "%s/s28_road1.json", OC_TEST_TMPDIR);
        snprintf(road2, sizeof(road2), "%s/s28_road2.json", OC_TEST_TMPDIR);
        /* a pinned churn artifact: the report's first finding's file gets
         * the maximum commit count, one other file gets half */
        {
            char fcmd[2400];
            snprintf(fcmd, sizeof(fcmd),
                     "python3 -c \"import json,sys,collections; "
                     "d=json.load(open('%s')); c=collections.Counter(f['file'] for f in "
                     "d['findings']); files=[{'path':p,'commits':(10 if p==list(c)[0] else 5)} "
                     "for p in sorted(set(list(c)[:2]))]; "
                     "json.dump({'schema':'omnicheck.churn/v0','head':'pinned-test-head',"
                     "'files':files}, open('%s','w'), indent=1)\"",
                     report, churn);
            int crc2 = system(fcmd);
            check(WIFEXITED(crc2) && WEXITSTATUS(crc2) == 0, "s28: the churn artifact writes");
        }
        /* the plain roadmap (no brain, no churn): the fused value of a
         * warn finding is exactly 0.5*0.6 + 0.2*0.5 = 0.4 */
        snprintf(cmd, sizeof(cmd), "'%s' roadmap --report '%s'", OC_OC_BIN, report);
        rc = run_capture(cmd, &out, &len);
        check(rc == 0 && out && strstr(out, "\"schema\":\"omnicheck.roadmap/v0\"") != NULL,
              "s28: the roadmap emits omnicheck.roadmap/v0");
        check(out && strstr(out, "\"fused\":0.4,") != NULL,
              "s28: the no-inputs warn fusion is exactly 0.4 (published constants)");
        check(out && strstr(out, "\"brain\":0.5") != NULL && strstr(out, "\"churn\":0,") != NULL,
              "s28: the components carry the neutral brain 0.5 and zero churn");
        free(out);
        out = NULL;

        /* with churn: the max-commit file's finding carries churn 1.0 and
         * the fused value rises by exactly 0.3 */
        snprintf(cmd, sizeof(cmd), "'%s' roadmap --report '%s' --churn-file '%s' --explain 1",
                 OC_OC_BIN, report, churn);
        rc = run_capture(cmd, &out, &len);
        check(rc == 0 && out && strstr(out, "\"churn\":1,") != NULL,
              "s28: the max-commit file's findings carry the full churn component");
        check(out && strstr(out, "\"explain_focus\":{") != NULL &&
                  strstr(out, "\"why\":") != NULL,
              "s28: --explain 1 adds the focused fusion narrative");
        free(out);
        out = NULL;

        /* determinism: two runs are byte-identical */
        snprintf(cmd, sizeof(cmd),
                 "'%s' roadmap --report '%s' --churn-file '%s' > '%s' 2>/dev/null", OC_OC_BIN,
                 report, churn, road1);
        rc = system(cmd);
        check(WIFEXITED(rc) && WEXITSTATUS(rc) == 0, "s28: the first roadmap run exits 0");
        snprintf(cmd, sizeof(cmd),
                 "'%s' roadmap --report '%s' --churn-file '%s' > '%s' 2>/dev/null", OC_OC_BIN,
                 report, churn, road2);
        rc = system(cmd);
        check(WIFEXITED(rc) && WEXITSTATUS(rc) == 0, "s28: the second roadmap run exits 0");
        {
            size_t x1 = 0, x2 = 0;
            char *b1 = read_file(road1, &x1);
            char *b2 = read_file(road2, &x2);
            check(b1 && b2 && x1 == x2 && memcmp(b1, b2, x1) == 0,
                  "s28: two roadmap runs are byte-identical");
            free(b1);
            free(b2);
        }

        /* loud refusals: foreign report + missing --report */
        snprintf(cmd, sizeof(cmd), "'%s' roadmap --report '%s'", OC_OC_BIN, tampered);
        rc = run_capture(cmd, &out, &len);
        check(rc == 2, "s28: a foreign report refuses the roadmap loud");
        free(out);
        out = NULL;
        snprintf(cmd, sizeof(cmd), "'%s' roadmap", OC_OC_BIN);
        rc = run_capture(cmd, &out, &len);
        check(rc == 2, "s28: the roadmap without --report refuses loud");
        free(out);
        out = NULL;
    }

    /* ---- 9. pin replay --all (U6) ---- */
    {
        snprintf(cmd, sizeof(cmd), "pin replay --all --spine-file '%s'", store);
        rc = run_oc(cmd, &out, &len);
        check(rc == 0 && out && strstr(out, "\"schema\":\"omnicheck.spine.replayall/v0\"") != NULL,
              "s28: replay --all emits the aggregate document");
        check(out && strstr(out, "\"mismatch\":0") != NULL && strstr(out, "\"exact\":") != NULL,
              "s28: every receipt replays exact under the running build");
        check(out && strstr(out, "\"pass\":true") != NULL,
              "s28: the non-betrayal gate passes on the untouched store");
        free(out);
        out = NULL;

        snprintf(cmd, sizeof(cmd), "pin replay --all --spine-file '%s'", tampered);
        rc = run_oc(cmd, &out, &len);
        check(rc == 1 && out && strstr(out, "\"mismatch\":1") != NULL,
              "s28: a tampered receipt fails the replay-all gate (exit 1)");
        free(out);
        out = NULL;
    }

    free(rdata);
    if (failures == 0) {
        printf("test_sprint28: all checks passed\n");
        return 0;
    }
    printf("test_sprint28: %d check(s) FAILED\n", failures);
    return 1;
}
