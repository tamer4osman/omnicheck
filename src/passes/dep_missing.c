/* OC013 missing-dependency (SPRINT-27 W1) -- an import record's root
 * names a package that is neither declared in the ecosystem's
 * manifest, nor on the language's fixed standard-library table, nor
 * relative, nor the project's own name. Manifest-tier pass, the OC012
 * twin (the routing and the four-pack policy are documented there):
 * the same four honest mappings, read in the missing direction.
 *
 * The fixed-table discipline (the OC011 precedent): without a stdlib
 * table every `import os` becomes a false missing-dependency, so the
 * tables below are FIXED NAME LISTS from the languages' documented
 * standard libraries -- never a guess, never a heuristic. A bare name
 * that collides with a stdlib entry is exempt (the documented
 * direction: the exemption may hide an undeclared dependency whose
 * name collides; it never fabricates one).
 *
 * Per-language boundaries:
 *   npm    -- `node:`-prefixed specifiers are builtins by definition;
 *             relative specifiers are internal; the project's own
 *             `name` (package.json) is exempt; the bare core-module
 *             names are the table.
 *   rust   -- `crate`/`self`/`super` heads are internal; `mod `
 *             records are declarations; the table is std/core/alloc/
 *             proc_macro/test.
 *   ruby   -- `require_relative` is internal; `require "./x"` loads
 *             by path; the table is Ruby's documented stdlib require
 *             names (case-exact: `English`); the Gemfile carries no
 *             project name, so a gem bare-requiring its own submodules
 *             is the v1 boundary (the gemspec is not read).
 *   php    -- single-segment use records name global classes (PHP has
 *             no namespaced stdlib; the fixed single-segment rule);
 *             a root matching a PSR-4/PSR-0 prefix from the SAME
 *             composer.json is the project's own namespace (in-repo);
 *             the project `name` and every declared vendor segment
 *             are exempt.
 * Findings dedupe per root and anchor at the lexicographically
 * smallest importing file (import records carry no line numbers; the
 * report never guesses one). */
#include "passes.h"

#include <stdlib.h>
#include <string.h>

#include "dep_names.h"

/* ---------------------------------------------------------------- tables */

static const char *const NPM_BUILTIN_ROOTS[] = {
    "assert",       "async_hooks",
    "buffer",       "child_process",
    "cluster",      "console",
    "constants",    "crypto",
    "dgram",        "diagnostics_channel",
    "dns",          "domain",
    "events",       "fs",
    "http",         "http2",
    "https",        "inspector",
    "module",       "net",
    "os",           "path",
    "perf_hooks",   "process",
    "punycode",     "querystring",
    "readline",     "repl",
    "stream",       "string_decoder",
    "sys",          "test",
    "timers",       "tls",
    "trace_events", "tty",
    "url",          "util",
    "v8",           "vm",
    "wasi",         "worker_threads",
    "zlib",
};

static const char *const RUST_STD_ROOTS[] = {"std", "core", "alloc", "proc_macro", "test"};

/* Ruby's documented stdlib require names, case-exact (subpath names
 * included; a root-level name also covers its subpaths via the
 * first-segment rule below). */
static const char *const RUBY_STDLIB_REQUIRES[] = {
    "abbrev",     "base64",     "benchmark",    "bigdecimal", "bundler",      "cgi",
    "coverage",   "csv",        "date",         "dbm",        "delegate",     "digest",
    "drb",        "English",    "erb",          "etc",        "fiddle",       "forwardable",
    "getoptlong", "io/console", "io/nonblock",  "io/wait",    "ipaddr",       "irb",
    "json",       "logger",     "monitor",      "matrix",     "minitest",     "mutex_m",
    "net/ftp",    "net/http",   "net/imap",     "net/pop",    "net/protocol", "net/smtp",
    "nkf",        "objspace",   "observer",     "open-uri",   "open3",        "openssl",
    "optparse",   "ostruct",    "pathname",     "pp",         "prettyprint",  "prime",
    "pstore",     "psych",      "pty",          "racc",       "rake",         "rbconfig",
    "resolv",     "rexml",      "rdoc",         "ripper",     "rinda",        "rss",
    "rubygems",   "scanf",      "securerandom", "set",        "shellwords",   "singleton",
    "socket",     "stringio",   "strscan",      "syslog",     "tempfile",     "test/unit",
    "thread",     "thwait",     "time",         "timeout",    "tmpdir",       "tsort",
    "un",         "uri",        "weakref",      "webrick",    "win32ole",     "yaml",
    "zlib",
};

static int str_in_table(const char *s, const char *const *tab, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (strcmp(s, tab[i]) == 0)
            return 1;
    return 0;
}

static int str_in_table_len(const char *s, size_t len, const char *const *tab, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (strlen(tab[i]) == len && strncmp(s, tab[i], len) == 0)
            return 1;
    return 0;
}

/* --------------------------------------------------------- exemptions */

static int npm_declared(const oc_manifest *m, const char *root, size_t len) {
    if (m->project_name && strlen(m->project_name) == len &&
        strncmp(root, m->project_name, len) == 0)
        return 1; /* the project itself (case-preserving: npm names) */
    for (size_t i = 0; i < m->n_deps; i++)
        if (strlen(m->deps[i].name) == len && strncmp(m->deps[i].name, root, len) == 0)
            return 1;
    return 0;
}

static int rust_declared(const oc_manifest *m, const char *root, size_t len) {
    for (size_t i = 0; i < m->n_deps; i++)
        if (strlen(m->deps[i].name) == len && strncmp(m->deps[i].name, root, len) == 0)
            return 1;
    return 0;
}

static int ruby_declared(const oc_manifest *m, const char *payload) {
    char pn[128];
    dep_ruby_norm(payload, pn, sizeof(pn));
    for (size_t i = 0; i < m->n_deps; i++) {
        char gn[128];
        dep_ruby_norm(m->deps[i].name, gn, sizeof(gn));
        if (strcmp(pn, gn) == 0)
            return 1;
        char head[128];
        dep_first_segment(payload, "/", head, sizeof(head));
        char hn[128];
        dep_ruby_norm(head, hn, sizeof(hn));
        if (hn[0] != '\0' && strcmp(hn, gn) == 0)
            return 1;
    }
    return 0;
}

/* The php root is internal when it names the project, the project's
 * own PSR-4/PSR-0 namespace families, or a declared vendor. */
static int php_internal_root(const oc_manifest *m, const char *root) {
    if (m->project_name) {
        char pn[128];
        dep_first_segment(m->project_name, "/\\", pn, sizeof(pn));
        if (pn[0] && dep_ci_eq(root, pn))
            return 1;
    }
    for (size_t i = 0; i < m->n_autoload_roots; i++) {
        char ph[128];
        dep_first_segment(m->autoload_roots[i], "\\_", ph, sizeof(ph));
        if (ph[0] && dep_ci_eq(root, ph))
            return 1;
    }
    for (size_t i = 0; i < m->n_deps; i++) {
        char vendor[128];
        dep_first_segment(m->deps[i].name, "/", vendor, sizeof(vendor));
        if (vendor[0] && dep_ci_eq(root, vendor))
            return 1;
    }
    return 0;
}

/* ------------------------------------------- per-ecosystem extraction */

/* Each extractor answers one record: 1 = a candidate root to report
 * (`rbuf` carries the root, NUL-terminated -- the raw specifiers are
 * length-bounded slices of the record, not strings), 0 = exempt or
 * not of this ecosystem. */
static int npm_missing_root(const oc_manifest *m, const oc_import_rec *r, char *rbuf, size_t cap,
                            const char **root, size_t *len) {
    if (r->family != OC_LANG_JS)
        return 0;
    if (r->specifier[0] == '.' || strncmp(r->specifier, "node:", 5) == 0)
        return 0; /* relative / the explicit builtin form */
    size_t rl = dep_npm_root_len(r->specifier);
    if (rl >= cap)
        return 0; /* over the bounded buffer: never guessed */
    memcpy(rbuf, r->specifier, rl);
    rbuf[rl] = '\0';
    if (npm_declared(m, rbuf, rl))
        return 0;
    if (str_in_table_len(rbuf, rl, NPM_BUILTIN_ROOTS,
                         sizeof(NPM_BUILTIN_ROOTS) / sizeof(NPM_BUILTIN_ROOTS[0])))
        return 0;
    *root = rbuf;
    *len = rl;
    return 1;
}

static int rust_missing_root(const oc_manifest *m, const oc_import_rec *r, char *rbuf, size_t cap,
                             const char **root, size_t *len) {
    if (r->family != OC_LANG_RUST)
        return 0;
    if (strncmp(r->specifier, "mod ", 4) == 0)
        return 0; /* the mod-tree channel declares, never uses */
    const char *sep = strstr(r->specifier, "::");
    size_t rl = sep ? (size_t)(sep - r->specifier) : strlen(r->specifier);
    if (rl >= cap)
        return 0; /* over the bounded buffer: never guessed */
    memcpy(rbuf, r->specifier, rl);
    rbuf[rl] = '\0';
    if ((rl == 5 && strcmp(rbuf, "crate") == 0) || (rl == 4 && strcmp(rbuf, "self") == 0) ||
        (rl == 5 && strcmp(rbuf, "super") == 0))
        return 0; /* internal heads */
    if (str_in_table_len(rbuf, rl, RUST_STD_ROOTS,
                         sizeof(RUST_STD_ROOTS) / sizeof(RUST_STD_ROOTS[0])))
        return 0;
    if (rust_declared(m, rbuf, rl))
        return 0;
    *root = rbuf;
    *len = rl;
    return 1;
}

static int ruby_missing_root(const oc_manifest *m, const oc_import_rec *r, const char **root,
                             size_t *len) {
    if (r->family != OC_LANG_RUBY)
        return 0;
    if (strncmp(r->specifier, "require ", 8) != 0)
        return 0; /* require_relative: internal by definition */
    const char *payload = r->specifier + 8;
    if (payload[0] == '.')
        return 0; /* "./x" loads by path */
    if (str_in_table(payload, RUBY_STDLIB_REQUIRES,
                     sizeof(RUBY_STDLIB_REQUIRES) / sizeof(RUBY_STDLIB_REQUIRES[0])))
        return 0;
    if (ruby_declared(m, payload))
        return 0;
    *root = payload;
    *len = strlen(payload);
    return 1;
}

static int php_missing_root(const oc_manifest *m, const oc_import_rec *r, char *rbuf, size_t cap,
                            const char **root, size_t *len) {
    if (r->family != OC_LANG_PHP)
        return 0;
    if (strchr(r->specifier, ' '))
        return 0; /* the include channel loads files, not packages */
    const char *bare = r->specifier[0] == '\\' ? r->specifier + 1 : r->specifier;
    const char *bs = strchr(bare, '\\');
    if (!bs)
        return 0; /* single segment: the global-namespace boundary */
    size_t seglen = (size_t)(bs - bare);
    if (seglen >= cap)
        return 0; /* over the bounded buffer: never guessed */
    memcpy(rbuf, bare, seglen);
    rbuf[seglen] = '\0';
    if (php_internal_root(m, rbuf))
        return 0;
    *root = rbuf;
    *len = seglen;
    return 1;
}

/* ------------------------------------------------------- collection */

typedef struct missing_root {
    const char *root;   /* as written (the reported name; arena-owned) */
    const char *anchor; /* lexicographically smallest importing file */
} missing_root;

typedef struct missing_vec {
    missing_root *items;
    size_t n, cap;
} missing_vec;

static int missing_push(missing_vec *v, oc_arena *a, const char *root, const char *anchor) {
    for (size_t i = 0; i < v->n; i++) {
        if (strcmp(v->items[i].root, root) == 0) {
            if (strcmp(anchor, v->items[i].anchor) < 0)
                v->items[i].anchor = anchor;
            return 1;
        }
    }
    if (v->n == v->cap) {
        size_t ncap = v->cap ? v->cap * 2 : 8;
        missing_root *grown = realloc(v->items, ncap * sizeof(*grown));
        if (!grown)
            return 0;
        v->items = grown;
        v->cap = ncap;
    }
    /* the caller's buffer is per-record scratch: the root must be
     * owned for the emission phase (the scan arena outlives the pass) */
    char *owned = oc_arena_strdup(a, root);
    if (!owned)
        return 0;
    v->items[v->n].root = owned;
    v->items[v->n].anchor = anchor;
    v->n++;
    return 1;
}

/* Deterministic emission order: insertion sort by root, ties by
 * anchor (the pair is unique, so ties cannot occur -- sorted anyway). */
static void missing_sort(missing_vec *v) {
    for (size_t i = 1; i < v->n; i++) {
        missing_root tmp = v->items[i];
        size_t j = i;
        while (j > 0 && (strcmp(v->items[j - 1].root, tmp.root) > 0 ||
                         (strcmp(v->items[j - 1].root, tmp.root) == 0 &&
                          strcmp(v->items[j - 1].anchor, tmp.anchor) > 0))) {
            v->items[j] = v->items[j - 1];
            j--;
        }
        v->items[j] = tmp;
    }
}

static oc_code collect_missing_roots(const oc_manifest *m, oc_arena *a, const oc_import_vec *iv,
                                     missing_vec *mv, oc_status *st) {
    for (size_t i = 0; i < iv->n; i++) {
        const oc_import_rec *r = &iv->items[i];
        const char *root = NULL;
        size_t len = 0;
        char rbuf[128];
        int hit;
        switch (m->eco) {
        case OC_ECO_NPM:
            hit = npm_missing_root(m, r, rbuf, sizeof(rbuf), &root, &len);
            break;
        case OC_ECO_CRATES:
            hit = rust_missing_root(m, r, rbuf, sizeof(rbuf), &root, &len);
            break;
        case OC_ECO_RUBYGEMS:
            hit = ruby_missing_root(m, r, &root, &len);
            break;
        case OC_ECO_PACKAGIST:
            hit = php_missing_root(m, r, rbuf, sizeof(rbuf), &root, &len);
            break;
        default:
            hit = 0;
            break;
        }
        (void)len;
        if (hit && !missing_push(mv, a, root, r->from_path)) {
            oc_status_set(st, OC_ERR_ALLOC, "out of memory recording missing dependency");
            return OC_ERR_ALLOC;
        }
    }
    return OC_OK;
}

static oc_code emit_missing_findings(const oc_pass_ctx *ctx, oc_status *st, const missing_vec *mv) {
    for (size_t i = 0; i < mv->n; i++) {
        char *msg = oc_arena_sprintf(
            ctx->arena, "Import '%s' is not declared and matches no known standard-library name",
            mv->items[i].root);
        if (!msg) {
            oc_status_set(st, OC_ERR_ALLOC, "out of memory formatting finding");
            return OC_ERR_ALLOC;
        }
        oc_finding_spec spec;
        memset(&spec, 0, sizeof(spec));
        spec.rule_id = "OC013";
        spec.rule_name = "missing-dependency";
        spec.severity = OC_SEV_WARN;
        spec.file = mv->items[i].anchor;
        spec.line = 1;
        spec.col = 1;
        spec.end_line = 1;
        spec.symbol = mv->items[i].root;
        spec.message = msg;
        if (!oc_findings_push(ctx->out, ctx->arena, &spec)) {
            oc_status_set(st, OC_ERR_ALLOC, "out of memory appending finding");
            return OC_ERR_ALLOC;
        }
    }
    return OC_OK;
}

static oc_code run_dep_missing(const oc_pass_ctx *ctx, oc_status *st) {
    if (!ctx->manifest || !ctx->imports)
        return OC_OK; /* no input, no guess */
    const oc_manifest *m = ctx->manifest;
    if (!dep_names_applicable(m))
        return OC_OK;
    missing_vec mv;
    memset(&mv, 0, sizeof(mv));
    oc_code rc = collect_missing_roots(m, ctx->arena, ctx->imports, &mv, st);
    if (rc == OC_OK) {
        missing_sort(&mv);
        rc = emit_missing_findings(ctx, st, &mv);
    }
    free(mv.items);
    if (rc == OC_OK)
        oc_status_clear(st);
    return rc;
}

const oc_pass oc_pass_dep_missing = {
    "OC013",
    "missing-dependency",
    OC_SEV_WARN,
    "an import record's root names no declared dependency and no known "
    "standard-library or project-internal name (npm/rust/ruby/php packs; "
    "fixed stdlib tables, the OC011 discipline)",
    run_dep_missing,
};
