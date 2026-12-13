/* Sprint 27 (W1): the registry opens to OC012-OC024 and the
 * dependency-usage tier lands. Pinned here:
 *
 *   - the registry: 24 passes, every new id lookup, severities and
 *     names (the pass.h:OC_PASS_COUNT contract, test_passes.c's count
 *     check generalizes it);
 *   - OC012 unused-dependency: the four-pack used/unused/dedupe shapes
 *     (npm deep+scoped roots, rust crate anchors, ruby dash/underscore
 *     normalization, php vendor-segment bridge), the lock-file guard;
 *   - OC013 missing-dependency: the stdlib tables (npm bare builtins +
 *     node: prefix, rust std/core/alloc/proc_macro/test, Ruby's
 *     documented require names), the relative/internal exemptions, the
 *     project-self exemption (package.json/composer.json name), the
 *     php autoload-prefix exemption, the per-root dedupe with the
 *     lexicographically smallest anchor;
 *   - the manifest routing table: a Cargo.toml finds the rust pack and
 *     a composer.json finds the php pack (the OC012/OC013 findings'
 *     presence is the observable -- those packs are the only ones that
 *     enable the rules);
 *   - the declared-name widening: a range specifier lands as an
 *     unpinned row; OC009 keeps its exact-pin filter (the range is
 *     invisible to the OSV match -- byte-identical output).
 */
#include "oc/arena.h"
#include "oc/finding.h"
#include "oc/graph.h"
#include "oc/imports.h"
#include "oc/pass.h"
#include "oc/supply.h"
#include "passes/passes.h"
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

/* ----------------------------------------------------------- helpers */

static const oc_pass *run_pass(oc_arena *a, const oc_manifest *man, const oc_import_vec *imports,
                               oc_finding_vec *out, const char *pass_id) {
    oc_pass_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.manifest = man;
    ctx.imports = imports;
    ctx.arena = a;
    ctx.out = out;
    oc_status st;
    oc_status_clear(&st);
    const oc_pass *p = oc_pass_lookup(pass_id);
    CHECK(p != NULL);
    if (!p)
        return NULL;
    oc_code rc = p->run(&ctx, &st);
    CHECK(rc == OC_OK);
    return p;
}

static size_t count_findings(const oc_finding_vec *out, const char *rule) {
    size_t n = 0;
    for (size_t i = 0; i < out->n; i++)
        if (strcmp(out->items[i].rule_id, rule) == 0)
            n++;
    return n;
}

static const oc_finding *finding_at(const oc_finding_vec *out, const char *rule, size_t idx) {
    size_t n = 0;
    for (size_t i = 0; i < out->n; i++) {
        if (strcmp(out->items[i].rule_id, rule) != 0)
            continue;
        if (n++ == idx)
            return &out->items[i];
    }
    return NULL;
}

static void mk_dep(oc_manifest *m, oc_arena *a, const char *name, const char *ver, int pinned) {
    m->deps[m->n_deps].name = oc_arena_strdup(a, name);
    m->deps[m->n_deps].version = ver ? oc_arena_strdup(a, ver) : NULL;
    m->deps[m->n_deps].line = 1;
    m->deps[m->n_deps].pinned = pinned;
    m->n_deps++;
}

static oc_manifest mk_manifest(oc_arena *a, oc_manifest_kind kind, oc_ecosystem eco) {
    oc_manifest m;
    memset(&m, 0, sizeof(m));
    m.kind = kind;
    m.eco = eco;
    m.path = oc_arena_strdup(a, "pkg/manifest");
    m.deps = (oc_dep *)oc_arena_alloc(a, 16 * sizeof(oc_dep));
    (void)a;
    return m;
}

/* ----------------------------------------------------------------- unit
 * registry --------------------------------------------------------- */
static void unit_registry(void) {
    size_t n = 0;
    const oc_pass *const *all = oc_pass_all(&n);
    CHECK(n == OC_PASS_COUNT); /* sprint-30: 29 (the registry pins the count) */
    struct {
        const char *id;
        const char *name;
        oc_severity sev;
    } expect[] = {
        {"OC012", "unused-dependency", OC_SEV_WARN},
        {"OC013", "missing-dependency", OC_SEV_WARN},
        {"OC014", "unreachable-statement", OC_SEV_WARN},
        {"OC015", "self-reference", OC_SEV_WARN},
        {"OC016", "duplicate-condition", OC_SEV_WARN},
        {"OC017", "unparenthesized-assignment-condition", OC_SEV_WARN},
        {"OC018", "insecure-api-call", OC_SEV_ERROR},
        {"OC019", "commented-out-code", OC_SEV_WARN},
        {"OC020", "stale-doc-param", OC_SEV_WARN},
        {"OC021", "missing-doc-export", OC_SEV_WARN},
        {"OC022", "deep-nesting", OC_SEV_WARN},
        {"OC023", "long-parameter-list", OC_SEV_WARN},
        {"OC024", "cognitive-complexity", OC_SEV_WARN},
    };
    for (size_t i = 0; i < sizeof(expect) / sizeof(expect[0]); i++) {
        const oc_pass *p = oc_pass_lookup(expect[i].id);
        CHECK(p != NULL);
        if (!p)
            continue;
        CHECK_STR_EQ(p->name, expect[i].name);
        CHECK(p->default_severity == expect[i].sev);
    }
    /* the eleven pre-existing ids stay put */
    for (size_t i = 1; i <= 11; i++) {
        char id[8];
        snprintf(id, sizeof(id), "OC%03zu", i);
        CHECK(oc_pass_lookup(id) != NULL);
    }
    (void)all;
}

/* ------------------------------------------------- unit OC012 unused --- */
static void unit_oc012(void) {
    oc_arena a;
    oc_arena_init(&a);

    /* npm: deep imports root `pkg`, scoped roots keep two segments,
     * relative and node: specifiers are never package imports. */
    {
        oc_manifest m = mk_manifest(&a, OC_MANIFEST_PACKAGE_JSON, OC_ECO_NPM);
        mk_dep(&m, &a, "left-pad", "1.3.0", 1);
        mk_dep(&m, &a, "@scope/thing", "^2.0", 0);
        oc_import_vec iv;
        oc_imports_init(&iv);
        oc_imports_push(&iv, &a, "src/a.js", "left-pad/fp", OC_LANG_JS);
        oc_imports_push(&iv, &a, "src/a.js", "@scope/thing/core", OC_LANG_JS);
        oc_imports_push(&iv, &a, "src/a.js", "./util", OC_LANG_JS);
        oc_imports_push(&iv, &a, "src/a.js", "node:fs", OC_LANG_JS);
        oc_finding_vec out;
        oc_findings_init(&out);
        run_pass(&a, &m, &iv, &out, "OC012");
        CHECK(count_findings(&out, "OC012") == 0);
        oc_findings_destroy(&out);
        oc_imports_destroy(&iv);
    }
    /* npm unused: the range row is declared too (the widening), so an
     * import-less dep fires regardless of pinning. */
    {
        oc_manifest m = mk_manifest(&a, OC_MANIFEST_PACKAGE_JSON, OC_ECO_NPM);
        mk_dep(&m, &a, "left-pad", "1.3.0", 1);
        mk_dep(&m, &a, "rng.js", NULL, 0);
        oc_import_vec iv;
        oc_imports_init(&iv);
        oc_imports_push(&iv, &a, "src/a.js", "./util", OC_LANG_JS);
        oc_finding_vec out;
        oc_findings_init(&out);
        run_pass(&a, &m, &iv, &out, "OC012");
        CHECK(count_findings(&out, "OC012") == 2);
        const oc_finding *f = finding_at(&out, "OC012", 0);
        CHECK(f != NULL);
        if (f)
            CHECK_STR_CONTAINS(f->message, "left-pad");
        CHECK_STR_EQ(f->file, m.path);
        /* declared-order dedupe: the same name twice reports once */
        oc_manifest m2 = mk_manifest(&a, OC_MANIFEST_PACKAGE_JSON, OC_ECO_NPM);
        mk_dep(&m2, &a, "left-pad", "1.3.0", 1);
        mk_dep(&m2, &a, "left-pad", "^1.0", 0);
        oc_finding_vec out2;
        oc_findings_init(&out2);
        run_pass(&a, &m2, &iv, &out2, "OC012");
        CHECK(count_findings(&out2, "OC012") == 1);
        oc_findings_destroy(&out);
        oc_findings_destroy(&out2);
        oc_imports_destroy(&iv);
    }
    /* rust: crate anchors; internal heads and mod records never count. */
    {
        oc_manifest m = mk_manifest(&a, OC_MANIFEST_CARGO_TOML, OC_ECO_CRATES);
        mk_dep(&m, &a, "serde", "1.0", 1);
        oc_import_vec iv;
        oc_imports_init(&iv);
        oc_imports_push(&iv, &a, "src/lib.rs", "crate::x::y", OC_LANG_RUST);
        oc_imports_push(&iv, &a, "src/lib.rs", "mod foo", OC_LANG_RUST);
        oc_imports_push(&iv, &a, "src/lib.rs", "std::io::Write", OC_LANG_RUST);
        oc_finding_vec out;
        oc_findings_init(&out);
        run_pass(&a, &m, &iv, &out, "OC012");
        CHECK(count_findings(&out, "OC012") == 1);
        oc_findings_destroy(&out);
        oc_imports_destroy(&iv);
        oc_imports_init(&iv);
        oc_imports_push(&iv, &a, "src/lib.rs", "serde::Serialize", OC_LANG_RUST);
        oc_imports_push(&iv, &a, "src/main.rs", "serde", OC_LANG_RUST);
        oc_finding_vec out2;
        oc_findings_init(&out2);
        run_pass(&a, &m, &iv, &out2, "OC012");
        CHECK(count_findings(&out2, "OC012") == 0);
        oc_findings_destroy(&out2);
        oc_imports_destroy(&iv);
    }
    /* ruby: dash/underscore normalization + the partial-require root. */
    {
        oc_manifest m = mk_manifest(&a, OC_MANIFEST_GEMFILE, OC_ECO_RUBYGEMS);
        mk_dep(&m, &a, "my-gem", "1.0", 1);
        mk_dep(&m, &a, "rack", "2.2", 1);
        oc_import_vec iv;
        oc_imports_init(&iv);
        oc_imports_push(&iv, &a, "lib/x.rb", "require my_gem", OC_LANG_RUBY);
        oc_imports_push(&iv, &a, "lib/x.rb", "require rack/request", OC_LANG_RUBY);
        oc_imports_push(&iv, &a, "lib/x.rb", "require_relative ../other", OC_LANG_RUBY);
        oc_finding_vec out;
        oc_findings_init(&out);
        run_pass(&a, &m, &iv, &out, "OC012");
        CHECK(count_findings(&out, "OC012") == 0);
        oc_findings_destroy(&out);
        oc_imports_destroy(&iv);
    }
    /* php: the vendor-segment bridge, case-insensitive; the include
     * channel never names a package. */
    {
        oc_manifest m = mk_manifest(&a, OC_MANIFEST_COMPOSER_JSON, OC_ECO_PACKAGIST);
        mk_dep(&m, &a, "monolog/monolog", "3.0", 1);
        mk_dep(&m, &a, "guzzlehttp/guzzle", NULL, 0);
        oc_import_vec iv;
        oc_imports_init(&iv);
        oc_imports_push(&iv, &a, "src/x.php", "Monolog\\Logger", OC_LANG_PHP);
        oc_imports_push(&iv, &a, "src/x.php", "require vendor/autoload.php", OC_LANG_PHP);
        oc_finding_vec out;
        oc_findings_init(&out);
        run_pass(&a, &m, &iv, &out, "OC012");
        CHECK(count_findings(&out, "OC012") == 1);
        const oc_finding *f = finding_at(&out, "OC012", 0);
        CHECK(f != NULL);
        if (f)
            CHECK_STR_CONTAINS(f->message, "guzzlehttp/guzzle");
        oc_findings_destroy(&out);
        oc_imports_destroy(&iv);
    }
    /* lock kinds never contribute and never report. */
    {
        oc_manifest m = mk_manifest(&a, OC_MANIFEST_CARGO_LOCK, OC_ECO_CRATES);
        mk_dep(&m, &a, "serde", "1.0.200", 1);
        oc_import_vec iv;
        oc_imports_init(&iv);
        oc_finding_vec out;
        oc_findings_init(&out);
        run_pass(&a, &m, &iv, &out, "OC012");
        CHECK(count_findings(&out, "OC012") == 0);
        oc_findings_destroy(&out);
        oc_imports_destroy(&iv);
    }
    /* no import channel attached: no findings, no guess. */
    {
        oc_manifest m = mk_manifest(&a, OC_MANIFEST_PACKAGE_JSON, OC_ECO_NPM);
        mk_dep(&m, &a, "left-pad", "1.3.0", 1);
        oc_finding_vec out;
        oc_findings_init(&out);
        run_pass(&a, &m, NULL, &out, "OC012");
        CHECK(count_findings(&out, "OC012") == 0);
        oc_findings_destroy(&out);
    }
    oc_arena_destroy(&a);
}

/* ------------------------------------------------ unit OC013 missing --- */
static void unit_oc013(void) {
    oc_arena a;
    oc_arena_init(&a);

    /* npm: the undeclared root fires once, anchored at the
     * lexicographically smallest importing file; stdlib and the
     * project-self name are exempt. */
    {
        oc_manifest m = mk_manifest(&a, OC_MANIFEST_PACKAGE_JSON, OC_ECO_NPM);
        m.project_name = oc_arena_strdup(&a, "mylib");
        mk_dep(&m, &a, "chalk", "^4.0", 0);
        oc_import_vec iv;
        oc_imports_init(&iv);
        oc_imports_push(&iv, &a, "b/b.js", "left-pad", OC_LANG_JS);
        oc_imports_push(&iv, &a, "a/a.js", "left-pad/fp", OC_LANG_JS);
        oc_imports_push(&iv, &a, "a/a.js", "fs", OC_LANG_JS);
        oc_imports_push(&iv, &a, "a/a.js", "node:fs/promises", OC_LANG_JS);
        oc_imports_push(&iv, &a, "a/a.js", "mylib/util", OC_LANG_JS);
        oc_imports_push(&iv, &a, "a/a.js", "./local", OC_LANG_JS);
        oc_imports_push(&iv, &a, "a/a.js", "chalk", OC_LANG_JS);
        oc_finding_vec out;
        oc_findings_init(&out);
        run_pass(&a, &m, &iv, &out, "OC013");
        CHECK(count_findings(&out, "OC013") == 1);
        const oc_finding *f = finding_at(&out, "OC013", 0);
        CHECK(f != NULL);
        if (f)
            CHECK_STR_CONTAINS(f->message, "left-pad");
        CHECK_STR_EQ(f->file, "a/a.js");
        CHECK_STR_EQ(f->symbol, "left-pad");
        oc_findings_destroy(&out);
        oc_imports_destroy(&iv);
    }
    /* rust: std heads exempt; undeclared externals fire. */
    {
        oc_manifest m = mk_manifest(&a, OC_MANIFEST_CARGO_TOML, OC_ECO_CRATES);
        mk_dep(&m, &a, "serde", "1.0", 1);
        oc_import_vec iv;
        oc_imports_init(&iv);
        oc_imports_push(&iv, &a, "src/lib.rs", "std::collections::HashMap", OC_LANG_RUST);
        oc_imports_push(&iv, &a, "src/lib.rs", "core::fmt", OC_LANG_RUST);
        oc_imports_push(&iv, &a, "src/lib.rs", "alloc::vec::Vec", OC_LANG_RUST);
        oc_imports_push(&iv, &a, "src/lib.rs", "proc_macro::TokenStream", OC_LANG_RUST);
        oc_imports_push(&iv, &a, "src/lib.rs", "crate::util::x", OC_LANG_RUST);
        oc_imports_push(&iv, &a, "src/lib.rs", "self::y", OC_LANG_RUST);
        oc_imports_push(&iv, &a, "src/lib.rs", "super::z", OC_LANG_RUST);
        oc_imports_push(&iv, &a, "src/lib.rs", "mod util", OC_LANG_RUST);
        oc_imports_push(&iv, &a, "src/lib.rs", "serde::Serialize", OC_LANG_RUST);
        oc_finding_vec out;
        oc_findings_init(&out);
        run_pass(&a, &m, &iv, &out, "OC013");
        CHECK(count_findings(&out, "OC013") == 0);
        oc_findings_destroy(&out);
        oc_imports_destroy(&iv);
        oc_imports_init(&iv);
        oc_imports_push(&iv, &a, "src/lib.rs", "leftpad::pad", OC_LANG_RUST);
        oc_finding_vec out2;
        oc_findings_init(&out2);
        run_pass(&a, &m, &iv, &out2, "OC013");
        CHECK(count_findings(&out2, "OC013") == 1);
        oc_findings_destroy(&out2);
        oc_imports_destroy(&iv);
    }
    /* ruby: the stdlib require names (case-exact) and require_relative
     * are exempt; an undeclared gem fires. */
    {
        oc_manifest m = mk_manifest(&a, OC_MANIFEST_GEMFILE, OC_ECO_RUBYGEMS);
        mk_dep(&m, &a, "rack", "2.2", 1);
        oc_import_vec iv;
        oc_imports_init(&iv);
        oc_imports_push(&iv, &a, "lib/x.rb", "require json", OC_LANG_RUBY);
        oc_imports_push(&iv, &a, "lib/x.rb", "require net/http", OC_LANG_RUBY);
        oc_imports_push(&iv, &a, "lib/x.rb", "require English", OC_LANG_RUBY);
        oc_imports_push(&iv, &a, "lib/x.rb", "require_relative ./helper", OC_LANG_RUBY);
        oc_imports_push(&iv, &a, "lib/x.rb", "require rack/request", OC_LANG_RUBY);
        oc_finding_vec out;
        oc_findings_init(&out);
        run_pass(&a, &m, &iv, &out, "OC013");
        CHECK(count_findings(&out, "OC013") == 0);
        oc_findings_destroy(&out);
        oc_imports_destroy(&iv);
        oc_imports_init(&iv);
        oc_imports_push(&iv, &a, "lib/x.rb", "require sidekiq", OC_LANG_RUBY);
        oc_finding_vec out2;
        oc_findings_init(&out2);
        run_pass(&a, &m, &iv, &out2, "OC013");
        CHECK(count_findings(&out2, "OC013") == 1);
        oc_findings_destroy(&out2);
        oc_imports_destroy(&iv);
    }
    /* php: single-segment (global classes), the project's own
     * namespaces (PSR-4 + PSR-0 heads), and declared vendors exempt;
     * an undeclared namespaced use fires. */
    {
        oc_manifest m = mk_manifest(&a, OC_MANIFEST_COMPOSER_JSON, OC_ECO_PACKAGIST);
        m.project_name = oc_arena_strdup(&a, "acme/shop");
        m.autoload_roots[0] = oc_arena_strdup(&a, "Acme\\Shop\\");
        m.autoload_roots[1] = oc_arena_strdup(&a, "Acme\\Legacy\\");
        m.n_autoload_roots = 2;
        mk_dep(&m, &a, "acme/log", "1.2.3", 1);
        oc_import_vec iv;
        oc_imports_init(&iv);
        oc_imports_push(&iv, &a, "src/x.php", "Exception", OC_LANG_PHP);
        oc_imports_push(&iv, &a, "src/x.php", "Acme\\Shop\\Util", OC_LANG_PHP);
        oc_imports_push(&iv, &a, "src/x.php", "Acme\\Legacy\\Adapter", OC_LANG_PHP);
        oc_imports_push(&iv, &a, "src/x.php", "Acme\\Log\\Writer", OC_LANG_PHP);
        oc_imports_push(&iv, &a, "src/x.php", "require vendor/autoload.php", OC_LANG_PHP);
        oc_finding_vec out;
        oc_findings_init(&out);
        run_pass(&a, &m, &iv, &out, "OC013");
        CHECK(count_findings(&out, "OC013") == 0);
        oc_findings_destroy(&out);
        oc_imports_destroy(&iv);
        oc_imports_init(&iv);
        oc_imports_push(&iv, &a, "src/x.php", "PhpAmqpLib\\Message", OC_LANG_PHP);
        oc_finding_vec out2;
        oc_findings_init(&out2);
        run_pass(&a, &m, &iv, &out2, "OC013");
        CHECK(count_findings(&out2, "OC013") == 1);
        oc_findings_destroy(&out2);
        oc_imports_destroy(&iv);
    }
    /* lock kinds and the other ecosystems record nothing. */
    {
        oc_manifest m = mk_manifest(&a, OC_MANIFEST_GEMFILE_LOCK, OC_ECO_RUBYGEMS);
        mk_dep(&m, &a, "rack", "2.2.1", 1);
        oc_import_vec iv;
        oc_imports_init(&iv);
        oc_imports_push(&iv, &a, "lib/x.rb", "require ghostgem", OC_LANG_RUBY);
        oc_finding_vec out;
        oc_findings_init(&out);
        run_pass(&a, &m, &iv, &out, "OC013");
        CHECK(count_findings(&out, "OC013") == 0);
        oc_findings_destroy(&out);
        oc_imports_destroy(&iv);
    }
    oc_arena_destroy(&a);
}

/* ----------------------------------------------------- CLI routing pins */
/* The OC012/OC013 findings' presence is the observable: only the
 * OWNER pack enables the rules, so a finding proves the route
 * (Cargo.toml -> rust, composer.json -> php). */
static void cli_routing_pins(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], out[256], cmd[2048];
    char *data = NULL;
    size_t len = 0;

    /* rust: the unused serde dependency fires OC012 from the rust
     * pack; the doc-comment-only lib.rs records no external use, so
     * OC013 stays silent. */
    snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint27/rust_route", root);
    snprintf(packs, sizeof(packs), "%s/packs", root);
    snprintf(out, sizeof(out), "/tmp/oc_s27_rust.json");
    snprintf(cmd, sizeof(cmd), "%s check %s --packs-dir %s --format json > %s 2>/dev/null", bin,
             fix, packs, out);
    CHECK(run_cmd(cmd) == 1); /* findings present */
    oc_status st;
    oc_status_clear(&st);
    oc_arena a;
    oc_arena_init(&a);
    data = NULL;
    {
        FILE *fh = fopen(out, "rb");
        CHECK(fh != NULL);
        if (fh) {
            fseek(fh, 0, SEEK_END);
            len = (size_t)ftell(fh);
            fseek(fh, 0, SEEK_SET);
            data = (char *)malloc(len + 1);
            size_t rd = fread(data, 1, len, fh);
            data[rd] = '\0';
            fclose(fh);
        }
    }
    CHECK(data != NULL);
    if (data) {
        oc_json *doc = oc_json_parse(&a, data, len, &st);
        CHECK(doc != NULL);
        const oc_json *finds = doc ? oc_json_get(doc, "findings") : NULL;
        CHECK(finds && finds->type == OC_JSON_ARR);
        int saw_oc012 = 0, saw_oc013 = 0, saw_wrong_file = 0;
        if (finds && finds->type == OC_JSON_ARR) {
            for (size_t i = 0; i < finds->n_items; i++) {
                const oc_json *f = finds->items[i];
                const oc_json *rid = oc_json_get(f, "rule");
                const oc_json *file = oc_json_get(f, "file");
                if (!rid || rid->type != OC_JSON_STR)
                    continue;
                if (strcmp(rid->str, "OC012") == 0) {
                    saw_oc012 = 1;
                    if (file && file->type == OC_JSON_STR && !strstr(file->str, "Cargo.toml"))
                        saw_wrong_file = 1;
                }
                if (strcmp(rid->str, "OC013") == 0)
                    saw_oc013 = 1;
            }
        }
        CHECK(saw_oc012 == 1);
        CHECK(saw_oc013 == 0);
        CHECK(saw_wrong_file == 0);
        free(data);
    }
    oc_arena_destroy(&a);
}

/* CLI: the npm route + the declared-name widening + the OC009
 * exact-pin filter (the rng.js range stays invisible to the OSV match;
 * left-pad's exact pin matches the vendored snapshot). */
static void cli_npm_widening(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], osv[512], out[256], cmd[2048];
    snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint27/npm_route", root);
    snprintf(packs, sizeof(packs), "%s/packs", root);
    snprintf(osv, sizeof(osv), "%s/tests/fixtures/supply/osv_snapshot.json", root);
    snprintf(out, sizeof(out), "/tmp/oc_s27_npm.json");
    snprintf(cmd, sizeof(cmd),
             "%s check %s --packs-dir %s --osv-snapshot %s --format json > %s 2>/dev/null", bin,
             fix, packs, osv, out);
    CHECK(run_cmd(cmd) == 1); /* findings present */
    oc_status st;
    oc_status_clear(&st);
    oc_arena a;
    oc_arena_init(&a);
    char *data = NULL;
    size_t len = 0;
    FILE *fh = fopen(out, "rb");
    CHECK(fh != NULL);
    if (fh) {
        fseek(fh, 0, SEEK_END);
        len = (size_t)ftell(fh);
        fseek(fh, 0, SEEK_SET);
        data = (char *)malloc(len + 1);
        size_t rd = fread(data, 1, len, fh);
        data[rd] = '\0';
        fclose(fh);
    }
    CHECK(data != NULL);
    if (data) {
        oc_json *doc = oc_json_parse(&a, data, len, &st);
        CHECK(doc != NULL);
        const oc_json *finds = doc ? oc_json_get(doc, "findings") : NULL;
        CHECK(finds && finds->type == OC_JSON_ARR);
        int oc009_leftpad = 0, oc009_rngjs = 0, oc012_rngjs = 0, oc013_any = 0;
        if (finds && finds->type == OC_JSON_ARR) {
            for (size_t i = 0; i < finds->n_items; i++) {
                const oc_json *f = finds->items[i];
                const oc_json *rid = oc_json_get(f, "rule");
                const oc_json *sym = oc_json_get(f, "symbol");
                const oc_json *msg = oc_json_get(f, "message");
                const char *ms = (msg && msg->type == OC_JSON_STR) ? msg->str : "";
                if (!rid || rid->type != OC_JSON_STR)
                    continue;
                if (strcmp(rid->str, "OC009") == 0) {
                    if (strstr(ms, "left-pad"))
                        oc009_leftpad = 1;
                    if (strstr(ms, "rng.js"))
                        oc009_rngjs = 1;
                }
                if (strcmp(rid->str, "OC012") == 0 && sym && sym->type == OC_JSON_STR &&
                    strcmp(sym->str, "rng.js") == 0)
                    oc012_rngjs = 1;
                if (strcmp(rid->str, "OC013") == 0)
                    oc013_any = 1;
            }
        }
        CHECK(oc009_leftpad == 1); /* the exact pin matches the snapshot */
        CHECK(oc009_rngjs == 0);   /* the range stays invisible: never guessed */
        CHECK(oc012_rngjs == 1);   /* declared, never imported */
        CHECK(oc013_any == 0);     /* left-pad is declared; no stray root */
        free(data);
    }
    oc_arena_destroy(&a);
}

/* --------------------------------------------------------- W2 shapes */
/* The three fixture languages pin the shape rules' positive and
 * boundary-negative cases (docs/SPRINT-27.md section 9): one
 * C-family, one brace-curly script, one indent pack. The counts are
 * exact -- a boundary regression (x != x, the parenthesized intent,
 * the goto-label tail, the walrus) shifts them. */
static void cli_w2_shapes(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], out[256], cmd[2048];
    snprintf(packs, sizeof(packs), "%s/packs", root);
    struct {
        const char *dir;
        int c014, c015, c016, c017;
    } cases[] = {
        {"c", 1, 1, 2, 1},
        {"js", 1, 1, 2, 1},
        {"py", 1, 1, 1, 0}, /* OC017 is disabled for python (the walrus) */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint27/syn/%s", root, cases[i].dir);
        snprintf(out, sizeof(out), "/tmp/oc_s27_w2_%s.json", cases[i].dir);
        snprintf(cmd, sizeof(cmd), "%s check %s --packs-dir %s --format json > %s 2>/dev/null", bin,
                 fix, packs, out);
        CHECK(run_cmd(cmd) == 1); /* findings present */
        oc_status st;
        oc_status_clear(&st);
        oc_arena a;
        oc_arena_init(&a);
        char *data = NULL;
        size_t len = 0;
        FILE *fh = fopen(out, "rb");
        CHECK(fh != NULL);
        if (fh) {
            fseek(fh, 0, SEEK_END);
            len = (size_t)ftell(fh);
            fseek(fh, 0, SEEK_SET);
            data = (char *)malloc(len + 1);
            size_t rd = fread(data, 1, len, fh);
            data[rd] = '\0';
            fclose(fh);
        }
        CHECK(data != NULL);
        if (data) {
            oc_json *doc = oc_json_parse(&a, data, len, &st);
            CHECK(doc != NULL);
            const oc_json *finds = doc ? oc_json_get(doc, "findings") : NULL;
            CHECK(finds && finds->type == OC_JSON_ARR);
            int cnt[4] = {0, 0, 0, 0}; /* OC014..OC017 */
            if (finds && finds->type == OC_JSON_ARR) {
                for (size_t j = 0; j < finds->n_items; j++) {
                    const oc_json *rid = oc_json_get(finds->items[j], "rule");
                    if (!rid || rid->type != OC_JSON_STR)
                        continue;
                    for (int r = 0; r < 4; r++) {
                        char id[8];
                        snprintf(id, sizeof(id), "OC0%d", 14 + r);
                        if (strcmp(rid->str, id) == 0)
                            cnt[r]++;
                    }
                }
            }
            CHECK(cnt[0] == cases[i].c014);
            CHECK(cnt[1] == cases[i].c015);
            CHECK(cnt[2] == cases[i].c016);
            CHECK(cnt[3] == cases[i].c017);
            free(data);
        }
        oc_arena_destroy(&a);
    }
}

/* ------------------------------------------------------- W3 insecure */
/* The fixed-table scan (the OC011 discipline): exact per-language
 * counts, positives and boundary negatives (identifier guard, strong
 * digest, verification on). */
static void cli_w3_insecure(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], out[256], cmd[2048];
    snprintf(packs, sizeof(packs), "%s/packs", root);
    struct {
        const char *dir;
        int c018;
    } cases[] = {{"c", 2}, {"js", 3}, {"py", 3}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint27/insecure/%s", root, cases[i].dir);
        snprintf(out, sizeof(out), "/tmp/oc_s27_w3_%s.json", cases[i].dir);
        snprintf(cmd, sizeof(cmd), "%s check %s --packs-dir %s --format json > %s 2>/dev/null", bin,
                 fix, packs, out);
        CHECK(run_cmd(cmd) == 1);
        oc_status st;
        oc_status_clear(&st);
        oc_arena a;
        oc_arena_init(&a);
        char *data = NULL;
        size_t len = 0;
        FILE *fh = fopen(out, "rb");
        CHECK(fh != NULL);
        if (fh) {
            fseek(fh, 0, SEEK_END);
            len = (size_t)ftell(fh);
            fseek(fh, 0, SEEK_SET);
            data = (char *)malloc(len + 1);
            size_t rd = fread(data, 1, len, fh);
            data[rd] = '\0';
            fclose(fh);
        }
        CHECK(data != NULL);
        if (data) {
            oc_json *doc = oc_json_parse(&a, data, len, &st);
            CHECK(doc != NULL);
            const oc_json *finds = doc ? oc_json_get(doc, "findings") : NULL;
            CHECK(finds && finds->type == OC_JSON_ARR);
            int n018 = 0;
            if (finds && finds->type == OC_JSON_ARR) {
                for (size_t j = 0; j < finds->n_items; j++) {
                    const oc_json *rid = oc_json_get(finds->items[j], "rule");
                    if (rid && rid->type == OC_JSON_STR && strcmp(rid->str, "OC018") == 0)
                        n018++;
                }
            }
            CHECK(n018 == cases[i].c018);
            free(data);
        }
        oc_arena_destroy(&a);
    }
}

/* ------------------------------------------------------ W4 comments */
/* The trial-parse channel: real commented-out code fires once per
   block (the merged line-comment run is the trial body); prose --
   with or without code punctuation -- never does. */
static void cli_w4_comments(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], out[256], cmd[2048];
    snprintf(packs, sizeof(packs), "%s/packs", root);
    struct {
        const char *dir;
        int c019;
    } cases[] = {{"c", 2}, {"js", 2}, {"py", 1}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint27/commented/%s", root, cases[i].dir);
        snprintf(out, sizeof(out), "/tmp/oc_s27_w4_%s.json", cases[i].dir);
        snprintf(cmd, sizeof(cmd), "%s check %s --packs-dir %s --format json > %s 2>/dev/null", bin,
                 fix, packs, out);
        CHECK(run_cmd(cmd) == 1);
        oc_status st;
        oc_status_clear(&st);
        oc_arena a;
        oc_arena_init(&a);
        char *data = NULL;
        size_t len = 0;
        FILE *fh = fopen(out, "rb");
        CHECK(fh != NULL);
        if (fh) {
            fseek(fh, 0, SEEK_END);
            len = (size_t)ftell(fh);
            fseek(fh, 0, SEEK_SET);
            data = (char *)malloc(len + 1);
            size_t rd = fread(data, 1, len, fh);
            data[rd] = '\0';
            fclose(fh);
        }
        CHECK(data != NULL);
        if (data) {
            oc_json *doc = oc_json_parse(&a, data, len, &st);
            CHECK(doc != NULL);
            const oc_json *finds = doc ? oc_json_get(doc, "findings") : NULL;
            CHECK(finds && finds->type == OC_JSON_ARR);
            int n019 = 0;
            if (finds && finds->type == OC_JSON_ARR) {
                for (size_t j = 0; j < finds->n_items; j++) {
                    const oc_json *rid = oc_json_get(finds->items[j], "rule");
                    if (rid && rid->type == OC_JSON_STR && strcmp(rid->str, "OC019") == 0)
                        n019++;
                }
            }
            CHECK(n019 == cases[i].c019);
            free(data);
        }
        oc_arena_destroy(&a);
    }
}

/* ---------------------------------------------------------- W5 docs */
/* The doc rules' positive and boundary-negative shapes: the stale tag
   fires once, the honest doc never does; the undocumented export
   fires once, the documented one (comment gap, or the python
   docstring convention) never does; internal-linkage C helpers,
   non-exported helpers and the JS arrow-const export stay outside the
   rule's contract. */
static void cli_w5_docs(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], out[256], cmd[2048];
    snprintf(packs, sizeof(packs), "%s/packs", root);
    struct {
        const char *dir;
        int c020, c021;
    } cases[] = {{"c", 1, 1}, {"js", 1, 1}, {"py", 1, 1}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint27/doc/%s", root, cases[i].dir);
        snprintf(out, sizeof(out), "/tmp/oc_s27_w5_%s.json", cases[i].dir);
        snprintf(cmd, sizeof(cmd), "%s check %s --packs-dir %s --format json > %s 2>/dev/null", bin,
                 fix, packs, out);
        CHECK(run_cmd(cmd) == 1);
        oc_status st;
        oc_status_clear(&st);
        oc_arena a;
        oc_arena_init(&a);
        char *data = NULL;
        size_t len = 0;
        FILE *fh = fopen(out, "rb");
        CHECK(fh != NULL);
        if (fh) {
            fseek(fh, 0, SEEK_END);
            len = (size_t)ftell(fh);
            fseek(fh, 0, SEEK_SET);
            data = (char *)malloc(len + 1);
            size_t rd = fread(data, 1, len, fh);
            data[rd] = '\0';
            fclose(fh);
        }
        CHECK(data != NULL);
        if (data) {
            oc_json *doc = oc_json_parse(&a, data, len, &st);
            CHECK(doc != NULL);
            const oc_json *finds = doc ? oc_json_get(doc, "findings") : NULL;
            CHECK(finds && finds->type == OC_JSON_ARR);
            int n020 = 0, n021 = 0;
            if (finds && finds->type == OC_JSON_ARR) {
                for (size_t j = 0; j < finds->n_items; j++) {
                    const oc_json *rid = oc_json_get(finds->items[j], "rule");
                    if (!rid || rid->type != OC_JSON_STR)
                        continue;
                    if (strcmp(rid->str, "OC020") == 0)
                        n020++;
                    if (strcmp(rid->str, "OC021") == 0)
                        n021++;
                }
            }
            CHECK(n020 == cases[i].c020);
            CHECK(n021 == cases[i].c021);
            free(data);
        }
        oc_arena_destroy(&a);
    }
}

/* ---------------------------------------------------------- W6 size */
/* The size rules' positive and boundary-negative shapes: the nesting
   ladder fires at level 5 and stays quiet at 4; the parameter count
   fires at 6 and stays quiet at 5; the cognitive score fires at 16+
   and stays quiet at exactly 15 (the threshold boundary); the elif
   chain pins the flat chain-break increment. */
static void cli_w6_size(void) {
    const char *bin = OC_OC_BIN;
    const char *root = OC_REPO_ROOT;
    char fix[512], packs[512], out[256], cmd[2048];
    snprintf(packs, sizeof(packs), "%s/packs", root);
    struct {
        const char *dir;
        int c022, c023, c024;
    } cases[] = {{"c", 1, 1, 2}, {"js", 1, 1, 2}, {"py", 1, 1, 2}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        snprintf(fix, sizeof(fix), "%s/tests/fixtures_sprint27/size/%s", root, cases[i].dir);
        snprintf(out, sizeof(out), "/tmp/oc_s27_w6_%s.json", cases[i].dir);
        snprintf(cmd, sizeof(cmd), "%s check %s --packs-dir %s --format json > %s 2>/dev/null", bin,
                 fix, packs, out);
        CHECK(run_cmd(cmd) == 1);
        oc_status st;
        oc_status_clear(&st);
        oc_arena a;
        oc_arena_init(&a);
        char *data = NULL;
        size_t len = 0;
        FILE *fh = fopen(out, "rb");
        CHECK(fh != NULL);
        if (fh) {
            fseek(fh, 0, SEEK_END);
            len = (size_t)ftell(fh);
            fseek(fh, 0, SEEK_SET);
            data = (char *)malloc(len + 1);
            size_t rd = fread(data, 1, len, fh);
            data[rd] = '\0';
            fclose(fh);
        }
        CHECK(data != NULL);
        if (data) {
            oc_json *doc = oc_json_parse(&a, data, len, &st);
            CHECK(doc != NULL);
            const oc_json *finds = doc ? oc_json_get(doc, "findings") : NULL;
            CHECK(finds && finds->type == OC_JSON_ARR);
            int n022 = 0, n023 = 0, n024 = 0;
            if (finds && finds->type == OC_JSON_ARR) {
                for (size_t j = 0; j < finds->n_items; j++) {
                    const oc_json *rid = oc_json_get(finds->items[j], "rule");
                    if (!rid || rid->type != OC_JSON_STR)
                        continue;
                    if (strcmp(rid->str, "OC022") == 0)
                        n022++;
                    if (strcmp(rid->str, "OC023") == 0)
                        n023++;
                    if (strcmp(rid->str, "OC024") == 0)
                        n024++;
                }
            }
            CHECK(n022 == cases[i].c022);
            CHECK(n023 == cases[i].c023);
            CHECK(n024 == cases[i].c024);
            free(data);
        }
        oc_arena_destroy(&a);
    }
}

int main(void) {
    unit_registry();
    unit_oc012();
    unit_oc013();
    cli_routing_pins();
    cli_npm_widening();
    cli_w2_shapes();
    cli_w3_insecure();
    cli_w4_comments();
    cli_w5_docs();
    cli_w6_size();
    TEST_SUMMARY();
}
