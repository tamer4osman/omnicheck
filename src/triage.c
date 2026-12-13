#include "oc/triage.h"

#include "oc/json.h"
#include "oc/str.h"
#include "oc/triage_embed.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/*
 * OmniDecide triage: sidecar client + T2 embedded provider (rank-only,
 * fail-open; see triage.h for the protocol and guardrails). Sprint 0
 * ships the full client contract and validates it with
 * tools/mock_omnidecide.py; the production shim links omnidecide-c and
 * speaks the same one-line JSON protocol.
 *
 * T2 (OC_EMBED_OMNIDECIDE): the vendored kernel can be linked INTO lib
 * oc (--triage-embedded). The embedded path consumes the SAME
 * protocol-v0 request the sidecar would receive and produces the SAME
 * one-line response -- byte for byte (C1 contract, asserted by
 * tests/test_triage_embed.c). Both paths share ONE response-application
 * code (triage_consume_response below); only the provider label differs
 * ("embedded:omnidecide-X.Y.Z" vs the sidecar binary path). The sidecar
 * keeps ABSOLUTE precedence: with OC_OMNIDECIDE_BIN set, both --triage
 * and --triage-embedded go through the sidecar seam, so the seam stays
 * fully testable against an embedded build.
 *
 * Timeout discipline (reworked after the real OmniDecide kernel exposed
 * the original design's limits -- the mock always exited instantly, so a
 * one-shot alarm + EINTR-continue never actually bounded a slow provider):
 * ONE total budget (default 3 s, override OC_OMNIDECIDE_TIMEOUT_S, 1..600)
 * covers BOTH the request write and the response read, enforced with
 * poll() deadlines -- no signal can be missed. SIGPIPE is blocked for the
 * interaction (a provider that dies mid-request must yield a writable
 * EPIPE, not kill the scan), and the mask is restored in the child before
 * exec so providers keep their own SIGPIPE semantics. On timeout the
 * provider is killed (SIGKILL) before waitpid, so a silent provider can
 * never hang the scan.
 */

#define OC_TRIAGE_TIMEOUT_SECONDS 3
/* BUGFIX N-4: the response ceiling is now a generous GROWTH cap, not a
 * truncation point. The old fixed 64 KiB stack buffer silently cut
 * larger provider responses mid-JSON, which then failed to parse and
 * fail-opened with ZERO ranked findings -- rank coverage collapsed on
 * exactly the large runs where triage matters (the nodejs/node lib/
 * audit hit this: 1,926 findings, 928 ranked). The client now grows a
 * heap buffer until EOF or deadline; only a provider exceeding the cap
 * fails open, with a named reason. */
#define OC_TRIAGE_MAX_RESPONSE (64u * 1024u * 1024u)
#define OC_TRIAGE_MAX_BUDGET_S 600

static long long triage_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Provider budget in ms: OC_OMNIDECIDE_TIMEOUT_S override, 1..600 s,
 * default OC_TRIAGE_TIMEOUT_SECONDS. Malformed or out-of-range values
 * keep the default (fail-safe). */
static long long triage_budget_ms(void) {
    long long budget = (long long)OC_TRIAGE_TIMEOUT_SECONDS * 1000;
    const char *tb = getenv("OC_OMNIDECIDE_TIMEOUT_S");
    if (tb && tb[0]) {
        char *end = NULL;
        long v = strtol(tb, &end, 10);
        if (end && end != tb && *end == '\0' && v >= 1 && v <= OC_TRIAGE_MAX_BUDGET_S)
            budget = v * 1000;
    }
    return budget;
}

/* Builds {"op":"rank","items":[...]} from the findings vector. */
static int build_request(const oc_finding_vec *v, oc_strbuf *b) {
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_jsonw_obj_begin(&w);
    oc_jsonw_key(&w, "op");
    oc_jsonw_str(&w, "rank");
    oc_jsonw_key(&w, "items");
    oc_jsonw_arr_begin(&w);
    for (size_t i = 0; i < v->n; i++) {
        oc_jsonw_obj_begin(&w);
        oc_jsonw_key(&w, "id");
        oc_jsonw_str(&w, v->items[i].fingerprint);
        oc_jsonw_key(&w, "text");
        oc_jsonw_str(&w, v->items[i].message);
        oc_jsonw_obj_end(&w);
    }
    oc_jsonw_arr_end(&w);
    oc_jsonw_obj_end(&w);
    oc_strbuf_appends(b, w.buf.data ? w.buf.data : "");
    int ok = w.buf.data != NULL;
    oc_jsonw_destroy(&w);
    return ok;
}

static void fail_open(const char *bin, oc_triage_outcome *out, const char *why) {
    out->ranked = 0;
    snprintf(out->provider, sizeof(out->provider), "%s", bin ? bin : "none");
    snprintf(out->reason, sizeof(out->reason), "%s", why);
}

/* T2: shared response consumer for BOTH provider paths (C1 protocol
 * equality): parse the one-line protocol-v0 response, annotate
 * rank+confidence (rank-only, never drop/reorder/re-severity), count
 * DISTINCT annotated findings honestly and set the outcome. The two
 * reason strings arrive verbatim per path so each keeps its exact
 * historical report bytes (the byte-stability guarantee: only the
 * provider label differs between sidecar and embedded runs). */
static void triage_consume_response(const char *resp, size_t resp_len, const char *provider,
                                    const char *invalid_json_reason, const char *no_ranks_reason,
                                    oc_finding_vec *v, oc_triage_outcome *out) {
    /* Parse with a local throwaway arena. */
    oc_arena tmp;
    oc_arena_init(&tmp);
    oc_arena_set_block_size(&tmp, 8 * 1024);
    oc_status parse_st;
    oc_status_clear(&parse_st);
    oc_json *root = oc_json_parse(&tmp, resp, resp_len, &parse_st);
    if (!root || root->type != OC_JSON_OBJ) {
        oc_arena_destroy(&tmp);
        fail_open(provider, out, invalid_json_reason);
        return;
    }
    const char *model = oc_json_as_str(oc_json_get(root, "model"), "");
    snprintf(out->model, sizeof(out->model), "%s", model);
    const oc_json *ranks = oc_json_get(root, "ranks");
    if (ranks && ranks->type == OC_JSON_ARR) {
        for (size_t i = 0; i < ranks->n_items; i++) {
            const oc_json *r = ranks->items[i];
            const char *id = oc_json_as_str(oc_json_get(r, "id"), NULL);
            if (!id)
                continue;
            double rank = oc_json_as_num(oc_json_get(r, "rank"), -1.0);
            double conf = oc_json_as_num(oc_json_get(r, "confidence"), 0.0);
            for (size_t j = 0; j < v->n; j++) {
                if (strcmp(v->items[j].fingerprint, id) == 0) {
                    /* Rank-only guardrail: annotate, never remove.
                     * Annotate EVERY finding carrying this fingerprint:
                     * fingerprints deliberately exclude line numbers, so
                     * byte-identical siblings (same rule, file, anchor,
                     * snippet) share one identity and must all be
                     * annotated, not just the first match. */
                    v->items[j].triaged = 1;
                    v->items[j].triage_rank = (rank >= 0.0) ? (int)rank : -1;
                    v->items[j].triage_confidence = conf;
                }
            }
        }
    }
    oc_arena_destroy(&tmp);

    /* ranked_count counts DISTINCT findings annotated, never response
     * entries: a provider that repeats an id (or identical siblings that
     * share one fingerprint) must not inflate the honest meta counter. */
    for (size_t j = 0; j < v->n; j++)
        if (v->items[j].triaged)
            out->ranked_count++;

    if (out->ranked_count == 0) {
        fail_open(provider, out, no_ranks_reason);
    } else {
        out->ranked = 1;
        snprintf(out->provider, sizeof(out->provider), "%s", provider);
        snprintf(out->reason, sizeof(out->reason), "ok");
    }
}

#if defined(OC_EMBED_OMNIDECIDE)
/* T2: embedded provider path. One in-process call; the same budget is
 * enforced as an honest post-check (a kernel run that blew its budget
 * fail-opens instead of quietly shipping a late rank). */
static oc_code triage_run_embedded(oc_finding_vec *v, oc_triage_outcome *out, oc_status *st) {
    char label[64];
    oc_triage_embed_provider_label(label, sizeof(label));
    if (v->n == 0) {
        fail_open(label, out, "no findings to rank");
        oc_status_clear(st);
        return OC_OK;
    }
    oc_strbuf ereq;
    oc_strbuf_init(&ereq);
    if (!build_request(v, &ereq)) {
        oc_strbuf_destroy(&ereq);
        oc_status_set(st, OC_ERR_ALLOC, "out of memory building triage request");
        return OC_ERR_ALLOC;
    }
    long long edeadline = triage_now_ms() + triage_budget_ms();
    char *eresp = NULL;
    size_t eresp_len = 0;
    char ewhy[192];
    ewhy[0] = '\0';
    int eok = oc_triage_embed_respond(ereq.data, ereq.len, &eresp, &eresp_len, ewhy, sizeof(ewhy));
    oc_strbuf_destroy(&ereq);
    if (!eok) {
        /* T7: an explicitly configured resource the kernel refuses is
         * LOUD (named usage error), never a silent fail-open. */
        if (strncmp(ewhy, "kernel rejected ", 16) == 0) {
            oc_status_set(st, OC_ERR_USAGE, "%s", ewhy);
            return OC_ERR_USAGE;
        }
        fail_open(label, out, ewhy[0] ? ewhy : "embedded provider failed (fail-open)");
        oc_status_clear(st);
        return OC_OK;
    }
    if (triage_now_ms() > edeadline) {
        free(eresp);
        fail_open(label, out, "embedded triage exceeded its time budget (fail-open)");
        oc_status_clear(st);
        return OC_OK;
    }
    triage_consume_response(eresp, eresp_len, label,
                            "embedded provider response was not valid JSON",
                            "embedded provider returned no usable ranks", v, out);
    free(eresp);
    oc_status_clear(st);
    return OC_OK;
}
#endif /* OC_EMBED_OMNIDECIDE */

/* Sidecar path: spawn $OC_OMNIDECIDE_BIN, one request line in, one
 * response line out (historical flow; the response consumer is now the
 * shared T2 code so both paths apply responses identically). */

/* (SPRINT-26) the child side of the sidecar spawn: own process group
 * (so a timeout kills the provider's whole tree, not just the shell --
 * same discipline as the mutation engine's runner), restore the signal
 * mask, wire the pipes, exec. Never returns. */
static void triage_child_exec(int in_pipe[2], int out_pipe[2], sigset_t old_mask, const char *bin) {
    setpgid(0, 0);
    sigprocmask(SIG_SETMASK, &old_mask, NULL);
    dup2(in_pipe[0], STDIN_FILENO);
    dup2(out_pipe[1], STDOUT_FILENO);
    close(in_pipe[0]);
    close(in_pipe[1]);
    close(out_pipe[0]);
    close(out_pipe[1]);
    execl(bin, bin, (char *)NULL);
    _exit(127); /* exec failed: parent sees immediate EOF */
}

/* (SPRINT-26) the sidecar spawn: SIGPIPE blocked for the interaction (a
 * provider that dies while we still hold unwritten request bytes must
 * yield EPIPE, never terminate the scan; the child restores the mask
 * before exec and the caller restores it after waitpid), both pipes,
 * fork. The child execs in its own process group so a timeout kills the
 * provider's whole tree. Returns the child pid with the parent-side
 * pipe ends wired, or -1 with *why set to the arm's exact reason (the
 * mask is already restored; the caller fails open). */
static pid_t triage_spawn_provider(const char *bin, sigset_t *old_mask, int in_pipe[2],
                                   int out_pipe[2], const char **why) {
    sigset_t pipe_mask;
    sigemptyset(&pipe_mask);
    sigaddset(&pipe_mask, SIGPIPE);
    sigprocmask(SIG_BLOCK, &pipe_mask, old_mask);

    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0) {
        sigprocmask(SIG_SETMASK, old_mask, NULL);
        *why = "pipe() failed";
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        sigprocmask(SIG_SETMASK, old_mask, NULL);
        close(in_pipe[0]);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        *why = "fork() failed";
        return -1;
    }

    if (pid == 0)
        triage_child_exec(in_pipe, out_pipe, *old_mask, bin);

    setpgid(pid, pid); /* matches the child's own setpgid; benign if raced */
    close(in_pipe[0]);
    close(out_pipe[1]);
    return pid;
}

/* (SPRINT-26) the deadline-bounded request write: POLLOUT poll, EINTR
 * retries, one write per turn. Returns 1 fully written, 0 write
 * failed, -1 the deadline passed. */
static int triage_write_request(int fd, const char *data, size_t len, long long deadline) {
    size_t wrote = 0;
    while (wrote < len) {
        long long remaining = deadline - triage_now_ms();
        if (remaining <= 0)
            return -1;
        struct pollfd p = {.fd = fd, .events = POLLOUT, .revents = 0};
        int pr = poll(&p, 1, (int)remaining);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            return 0;
        }
        if (pr == 0)
            return -1;
        ssize_t r = write(fd, data + wrote, len - wrote);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return 0;
        }
        if (r == 0)
            return 0;
        wrote += (size_t)r;
    }
    return 1;
}

/* (SPRINT-26) one growth step of the response buffer: doubles the cap
 * up to the hard ceiling (BUGFIX N-4). Returns 1 grown, 0 on a cap trip
 * or realloc failure (both overflow, per the original read loop). */
static int triage_resp_grow(char **resp, size_t *cap) {
    if (*cap >= OC_TRIAGE_MAX_RESPONSE)
        return 0;
    size_t ncap = *cap * 2;
    if (ncap > OC_TRIAGE_MAX_RESPONSE)
        ncap = OC_TRIAGE_MAX_RESPONSE;
    char *nb = (char *)realloc(*resp, ncap);
    if (!nb)
        return 0;
    *resp = nb;
    *cap = ncap;
    return 1;
}

/* (SPRINT-26) the response read phase: dynamically grown heap buffer,
 * deadline-bounded poll with EINTR retries. A poll/read error ends the
 * read like EOF (whatever arrived is parsed, exactly as before);
 * timeout and cap trips set their flags instead. */
static void triage_read_response(int fd, long long deadline, char **resp, size_t *cap, size_t *len,
                                 int *timed_out, int *overflow) {
    for (;;) {
        if (*len + 1 >= *cap && !triage_resp_grow(resp, cap)) {
            *overflow = 1;
            return;
        }
        long long remaining = deadline - triage_now_ms();
        if (remaining <= 0) {
            *timed_out = 1;
            return;
        }
        struct pollfd p = {.fd = fd, .events = POLLIN, .revents = 0};
        int pr = poll(&p, 1, (int)remaining);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            return;
        }
        if (pr == 0) {
            *timed_out = 1;
            return;
        }
        ssize_t r = read(fd, *resp + *len, *cap - 1 - *len);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return;
        }
        if (r == 0)
            return;
        *len += (size_t)r;
    }
}

/* (SPRINT-26) one sidecar failure arm: drop the response buffer, fail
 * open with the arm's named reason and clear the status. */
static oc_code triage_sidecar_fail(const char *bin, char *resp, oc_triage_outcome *out,
                                   oc_status *st, const char *why) {
    free(resp);
    fail_open(bin, out, why);
    oc_status_clear(st);
    return OC_OK;
}

/* (SPRINT-26) the sidecar reap-and-verdict tail: a timed-out or
 * unwritable provider may still be alive, possibly with grandchildren
 * holding the pipe ends, so the whole process group is SIGKILLed before
 * waitpid (which can then never block and no orphan survives; harmless
 * if it already exited). The mask is restored, then the named failure
 * arms run, else the shared response consumer. Frees resp on every
 * path; the request buffer stays caller-owned. */
/* (SPRINT-27 W6) one sidecar run's observed state, one struct instead
 * of the eleven threaded parameters (the OC023 self-scan finding): the
 * provider binary and child, the response buffer and its failure
 * flags, the restored signal mask, and the findings the ranking
 * annotates. */
typedef struct sidecar_run {
    const char *bin;
    pid_t pid;
    char *resp;
    size_t resp_len;
    int timed_out, write_failed, resp_overflow;
    sigset_t *old_mask;
    oc_finding_vec *v;
    oc_triage_outcome *out;
    oc_status *st;
} sidecar_run;

static oc_code triage_sidecar_verdict(sidecar_run *r) {
    int status = 0;
    if (r->timed_out || r->write_failed)
        kill(-r->pid, SIGKILL);
    waitpid(r->pid, &status, 0);
    sigprocmask(SIG_SETMASK, r->old_mask, NULL);

    /* Guardrail: any provider failure leaves findings unranked, run passes. */
    int exec_failed = (WIFEXITED(status) && WEXITSTATUS(status) == 127);
    if (r->timed_out)
        return triage_sidecar_fail(r->bin, r->resp, r->out, r->st,
                                   "triage timed out; provider killed (fail-open)");
    if (r->resp_overflow)
        return triage_sidecar_fail(r->bin, r->resp, r->out, r->st,
                                   "triage response exceeded the 64 MiB cap (fail-open)");
    if (r->write_failed || exec_failed)
        return triage_sidecar_fail(r->bin, r->resp, r->out, r->st,
                                   exec_failed ? "sidecar binary failed to start"
                                               : "failed to send request");

    r->resp[r->resp_len] = '\0';
    triage_consume_response(r->resp, r->resp_len, r->bin, "sidecar response was not valid JSON",
                            "sidecar returned no usable ranks", r->v, r->out);
    free(r->resp);
    oc_status_clear(r->st);
    return OC_OK;
}

/* (SPRINT-26) the sidecar session: spawn, deadline-bounded request
 * write, deadline-bounded response read into a grown heap buffer, then
 * the reap-and-verdict tail. The request buffer stays caller-owned
 * (it is dead once the pipes are down but is not freed here). */
static oc_code triage_sidecar_session(const char *bin, oc_strbuf *req, oc_finding_vec *v,
                                      oc_triage_outcome *out, oc_status *st) {
    long long budget_ms = triage_budget_ms();
    long long deadline = triage_now_ms() + budget_ms;
    sigset_t old_mask;
    int in_pipe[2], out_pipe[2];
    const char *why = NULL;
    pid_t pid = triage_spawn_provider(bin, &old_mask, in_pipe, out_pipe, &why);
    if (pid < 0) {
        fail_open(bin, out, why);
        oc_status_clear(st);
        return OC_OK;
    }

    int write_failed = 0;
    int timed_out = 0;
    int wr = triage_write_request(in_pipe[1], req->data, req->len, deadline);
    if (wr == 0)
        write_failed = 1;
    if (wr < 0)
        timed_out = 1;
    close(in_pipe[1]);

    /* BUGFIX N-4: dynamically grown response buffer (see the cap comment
     * above). Growth is deadline-bounded by the read loop; the hard cap
     * only trips for a runaway provider, which fails open with a named
     * reason instead of silently truncating. */
    size_t resp_cap = 64 * 1024;
    size_t resp_len = 0;
    int resp_overflow = 0;
    char *resp = (char *)malloc(resp_cap);
    if (!resp) {
        int status = 0;
        close(out_pipe[0]);
        kill(-pid, SIGKILL);
        waitpid(pid, &status, 0);
        sigprocmask(SIG_SETMASK, &old_mask, NULL);
        fail_open(bin, out, "out of memory reading triage response (fail-open)");
        oc_status_clear(st);
        return OC_OK;
    }
    triage_read_response(out_pipe[0], deadline, &resp, &resp_cap, &resp_len, &timed_out,
                         &resp_overflow);
    close(out_pipe[0]);

    sidecar_run r = {bin,           pid,       resp, resp_len, timed_out, write_failed,
                     resp_overflow, &old_mask, v,    out,      st};
    return triage_sidecar_verdict(&r);
}

static oc_code triage_run_sidecar(oc_finding_vec *v, oc_triage_outcome *out, oc_status *st,
                                  const char *bin) {
    if (v->n == 0) {
        fail_open(bin, out, "no findings to rank");
        oc_status_clear(st);
        return OC_OK;
    }

    oc_strbuf req;
    oc_strbuf_init(&req);
    if (!build_request(v, &req)) {
        oc_strbuf_destroy(&req);
        oc_status_set(st, OC_ERR_ALLOC, "out of memory building triage request");
        return OC_ERR_ALLOC;
    }

    /* The session covers the whole provider interaction and leaves the
     * request buffer alive on every path; it is destroyed once here. */
    oc_code rc = triage_sidecar_session(bin, &req, v, out, st);
    oc_strbuf_destroy(&req);
    return rc;
}

/* Ranks the findings with the default (auto) triage mode. */
oc_code oc_triage_rank_findings(oc_finding_vec *v, oc_triage_outcome *out, oc_status *st) {
    return oc_triage_rank_findings_mode(v, out, st, OC_TRIAGE_MODE_AUTO);
}

/* Ranks the findings through the configured provider (the explicit sidecar wins, the embedded
 * kernel otherwise); the outcome records provider and ranked flag. */
oc_code oc_triage_rank_findings_mode(oc_finding_vec *v, oc_triage_outcome *out, oc_status *st,
                                     oc_triage_mode mode) {
    memset(out, 0, sizeof(*out));
    out->provider[0] = '\0';
    out->ranked = 0;

    const char *bin = getenv("OC_OMNIDECIDE_BIN");
    if (bin && bin[0]) {
        /* Absolute sidecar precedence (both --triage and --triage-embedded):
         * an explicitly configured sidecar always wins, so the seam stays
         * testable against an embedded build. EXCEPT: T7 kernel resources
         * have no sidecar channel -- an explicit request is refused loud
         * rather than silently ignored. */
        if (oc_triage_embed_files_requested()) {
            oc_status_set(st, OC_ERR_USAGE,
                          "--triage-lexicon/--triage-model require the embedded "
                          "kernel; the sidecar protocol-v0 has no resource "
                          "channel (unset OC_OMNIDECIDE_BIN or drop the "
                          "resource flags)");
            return OC_ERR_USAGE;
        }
        return triage_run_sidecar(v, out, st, bin);
    }
    if (mode == OC_TRIAGE_MODE_EMBEDDED) {
#if defined(OC_EMBED_OMNIDECIDE)
        /* Explicit request: a contradictory runtime opt-out is refused
         * loud (the caller asked for the embedded kernel by name). */
        const char *em = getenv("OC_OMNIDECIDE_EMBED");
        if (em && (strcmp(em, "off") == 0 || strcmp(em, "0") == 0)) {
            oc_status_set(st, OC_ERR_USAGE,
                          "--triage-embedded requested but OC_OMNIDECIDE_EMBED=%s "
                          "disables the embedded kernel (fail loud)",
                          em);
            return OC_ERR_USAGE;
        }
        return triage_run_embedded(v, out, st);
#else
        oc_status_set(st, OC_ERR_USAGE,
                      "--triage-embedded requires a build with "
                      "-DOC_EMBED_OMNIDECIDE=ON; this build has no embedded kernel");
        return OC_ERR_USAGE;
#endif
    }
    fail_open("none", out, "OC_OMNIDECIDE_BIN not set; triage disabled (fail-open)");
    oc_status_clear(st);
    return OC_OK;
}

/* (SPRINT-26) one explain-attach guard arm: record the arm's exact
 * historical reason in the outcome and fail open (explain is
 * annotation-only and never fails a scan). */
static oc_code triage_explain_skip(oc_triage_outcome *out, oc_status *st, const char *why) {
    snprintf(out->explain_reason, sizeof(out->explain_reason), "%s", why);
    oc_status_clear(st);
    return OC_OK;
}

/* (SPRINT-26) the explain channel attach: parse the one-line response
 * with a throwaway arena, then annotate EVERY finding carrying a
 * responded id (same sibling discipline as the rank consumer).
 * Returns 1 ok, 0 when the response was not a JSON object. The response
 * buffer is not read after the parse and stays caller-owned. */
static int triage_explain_channels(oc_finding_vec *v, const char *eresp, size_t eresp_len) {
    oc_arena tmp;
    oc_arena_init(&tmp);
    oc_arena_set_block_size(&tmp, 8 * 1024);
    oc_status parse_st;
    oc_status_clear(&parse_st);
    oc_json *root = oc_json_parse(&tmp, eresp, eresp_len, &parse_st);
    if (!root || root->type != OC_JSON_OBJ) {
        oc_arena_destroy(&tmp);
        return 0;
    }
    const oc_json *items = oc_json_get(root, "explain");
    if (items && items->type == OC_JSON_ARR) {
        for (size_t i = 0; i < items->n_items; i++) {
            const oc_json *e = items->items[i];
            const char *id = oc_json_as_str(oc_json_get(e, "id"), NULL);
            if (!id)
                continue;
            for (size_t j = 0; j < v->n; j++) {
                if (strcmp(v->items[j].fingerprint, id) != 0)
                    continue;
                v->items[j].explained = 1;
                v->items[j].explain.probability =
                    oc_json_as_num(oc_json_get(e, "probability"), 0.0);
                v->items[j].explain.fused = oc_json_as_num(oc_json_get(e, "fused"), 0.0);
                v->items[j].explain.tf_cosine = oc_json_as_num(oc_json_get(e, "tf_cosine"), 0.0);
                v->items[j].explain.jaccard = oc_json_as_num(oc_json_get(e, "jaccard"), 0.0);
                v->items[j].explain.trigram = oc_json_as_num(oc_json_get(e, "trigram"), 0.0);
                v->items[j].explain.whole = oc_json_as_num(oc_json_get(e, "whole"), 0.0);
                v->items[j].explain.best_chunk = oc_json_as_num(oc_json_get(e, "best_chunk"), 0.0);
                v->items[j].explain.contextual = oc_json_as_num(oc_json_get(e, "contextual"), 0.0);
                v->items[j].explain.directional =
                    oc_json_as_num(oc_json_get(e, "directional"), 0.0);
            }
        }
    }
    oc_arena_destroy(&tmp);
    return 1;
}

/* Attaches per-finding rationales from the embedded kernel (the rank primitive needs at least 2
 * findings); skips loud with the reason when unavailable. */
oc_code oc_triage_explain_attach(oc_finding_vec *v, oc_triage_outcome *out, oc_status *st) {
    out->explain_requested = 1;
    out->explained_count = 0;
    snprintf(out->explain_reason, sizeof(out->explain_reason), "ok");

    if (!out->ranked)
        return triage_explain_skip(out, st, "triage did not rank; nothing to explain (fail-open)");
    if (strncmp(out->provider, "embedded:", 9) != 0)
        return triage_explain_skip(out, st,
                                   "rationale channels require the embedded kernel "
                                   "(--triage-embedded); the sidecar protocol-v0 carries no "
                                   "rationale");
    if (v->n < 2) {
        char why[80];
        snprintf(why, sizeof(why), "rank primitive needs at least 2 options; %zu finding(s)", v->n);
        return triage_explain_skip(out, st, why);
    }

    /* The SAME request bytes the rank call consumed (build_request is
     * deterministic over the findings vector), so the explain pass sees
     * exactly the options the ranking saw. */
    oc_strbuf req;
    oc_strbuf_init(&req);
    if (!build_request(v, &req)) {
        oc_strbuf_destroy(&req);
        return triage_explain_skip(out, st,
                                   "out of memory building the explain request (fail-open)");
    }
    char *eresp = NULL;
    size_t eresp_len = 0;
    char ewhy[192];
    ewhy[0] = '\0';
    int eok = oc_triage_embed_explain(req.data, req.len, &eresp, &eresp_len, ewhy, sizeof(ewhy));
    oc_strbuf_destroy(&req);
    if (!eok)
        return triage_explain_skip(out, st, ewhy[0] ? ewhy : "embedded explain failed (fail-open)");

    int parsed = triage_explain_channels(v, eresp, eresp_len);
    free(eresp);
    if (!parsed)
        return triage_explain_skip(out, st,
                                   "embedded explain response was not valid JSON (fail-open)");

    for (size_t j = 0; j < v->n; j++)
        if (v->items[j].explained)
            out->explained_count++;
    oc_status_clear(st);
    return OC_OK;
}
