/* OC012 unused-dependency (SPRINT-27 W1) -- a manifest declares a
 * dependency and ZERO import records in the analyzed set name its
 * root. Manifest-tier pass: the scan routes each manifest through the
 * pack that owns its ecosystem (npm -> ts-js, crates -> rust,
 * rubygems -> ruby, packagist -> php) and attaches the raw import
 * records; the pass applies the per-ecosystem matching policy of
 * dep_names.h (docs/SPRINT-27.md section 4, the four-pack policy):
 *
 *   npm    -- exact root match: deep imports `'pkg/sub'` root `pkg`,
 *            scoped imports `'@scope/name/...'` root `@scope/name`.
 *   rust   -- exact crate anchor: the use-tree leaf's first `::`
 *            segment (or the whole leaf); `crate`/`self`/`super`
 *            heads are internal and never match; `mod ` records are
 *            declarations, not crate uses.
 *   ruby   -- require root with dash/underscore normalization: a gem
 *            is used when the normalized payload equals the
 *            normalized gem name (RubyGems' `-`->`_` file rule) or
 *            its first path segment does (partial requires of
 *            multi-file gems: `rack` via `require "rack/request"`).
 *   php    -- the vendor-segment bridge: a packagist name is
 *            `vendor/package`; a use record's first `\` segment
 *            compared case-insensitively against the vendor segment.
 *            Two packages of one vendor mark each other used (the
 *            over-use direction: OC012 fires less, never more) --
 *            no namespace-to-package mapping exists without reading
 *            vendor metadata, and none is fabricated.
 *
 * Lock files never contribute declarations and are never checked
 * here (transitive by definition). Without the import channel
 * (library callers that attach no records) the pass produces nothing
 * -- no input, no guess. */
#include "passes.h"

#include <string.h>

#include "dep_names.h"

static int npm_dep_used(const char *name, const oc_import_vec *imports) {
    size_t nlen = strlen(name);
    for (size_t i = 0; i < imports->n; i++) {
        const oc_import_rec *r = &imports->items[i];
        if (r->family != OC_LANG_JS)
            continue;
        if (r->specifier[0] == '.')
            continue; /* relative: never a package import */
        if (strncmp(r->specifier, "node:", 5) == 0)
            continue; /* the explicit builtin form: never a package */
        size_t len = dep_npm_root_len(r->specifier);
        if (len == nlen && strncmp(r->specifier, name, len) == 0)
            return 1;
    }
    return 0;
}

static int rust_dep_used(const char *name, const oc_import_vec *imports) {
    size_t nlen = strlen(name);
    for (size_t i = 0; i < imports->n; i++) {
        const oc_import_rec *r = &imports->items[i];
        if (r->family != OC_LANG_RUST)
            continue;
        if (strncmp(r->specifier, "mod ", 4) == 0)
            continue; /* the mod-tree channel declares, never uses */
        const char *sep = strstr(r->specifier, "::");
        size_t len = sep ? (size_t)(sep - r->specifier) : strlen(r->specifier);
        if (len == nlen && strncmp(r->specifier, name, len) == 0)
            return 1;
    }
    return 0;
}

static int ruby_dep_used(const char *name, const oc_import_vec *imports) {
    char gemn[128];
    dep_ruby_norm(name, gemn, sizeof(gemn));
    for (size_t i = 0; i < imports->n; i++) {
        const oc_import_rec *r = &imports->items[i];
        if (r->family != OC_LANG_RUBY)
            continue;
        if (strncmp(r->specifier, "require ", 8) != 0)
            continue; /* require_relative: internal by definition */
        const char *payload = r->specifier + 8;
        if (payload[0] == '.')
            continue; /* "./x" loads by path, never a gem */
        const char *slash = strchr(payload, '/');
        size_t rl = slash ? (size_t)(slash - payload) : strlen(payload);
        if (rl >= 128)
            continue; /* over the bounded buffer: never guessed */
        char pn[128], head[128];
        dep_ruby_norm(payload, pn, sizeof(pn));
        dep_ruby_norm(payload, head, sizeof(head));
        head[rl] = '\0'; /* the first path segment, normalized */
        if (strcmp(pn, gemn) == 0 || strcmp(head, gemn) == 0)
            return 1;
    }
    return 0;
}

static int php_dep_used(const char *name, const oc_import_vec *imports) {
    char vendor[128];
    dep_first_segment(name, "/", vendor, sizeof(vendor));
    if (vendor[0] == '\0')
        return 0;
    for (size_t i = 0; i < imports->n; i++) {
        const oc_import_rec *r = &imports->items[i];
        if (r->family != OC_LANG_PHP)
            continue;
        if (strchr(r->specifier, ' '))
            continue; /* the include channel loads files, not packages */
        const char *root = r->specifier[0] == '\\' ? r->specifier + 1 : r->specifier;
        char useg[128];
        dep_first_segment(root, "\\", useg, sizeof(useg));
        if (useg[0] != '\0' && dep_ci_eq(useg, vendor))
            return 1;
    }
    return 0;
}

static int dep_is_used(const oc_manifest *m, const char *name, const oc_import_vec *imports) {
    switch (m->eco) {
    case OC_ECO_NPM:
        return npm_dep_used(name, imports);
    case OC_ECO_CRATES:
        return rust_dep_used(name, imports);
    case OC_ECO_RUBYGEMS:
        return ruby_dep_used(name, imports);
    case OC_ECO_PACKAGIST:
        return php_dep_used(name, imports);
    default:
        return 1; /* unreachable: dep_names_applicable gated the run */
    }
}

/* One unused row -> one finding (the OC009 anchor discipline: the
 * manifest path, the dependency's recorded line, the name as
 * symbol). */
static oc_code emit_unused_finding(const oc_pass_ctx *ctx, oc_status *st, const oc_manifest *m,
                                   const oc_dep *d) {
    char *msg = oc_arena_sprintf(
        ctx->arena, "Dependency '%s' is declared but no analyzed source names it", d->name);
    if (!msg) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory formatting finding");
        return OC_ERR_ALLOC;
    }
    oc_finding_spec spec;
    memset(&spec, 0, sizeof(spec));
    spec.rule_id = "OC012";
    spec.rule_name = "unused-dependency";
    spec.severity = OC_SEV_WARN;
    spec.file = m->path;
    spec.line = d->line;
    spec.col = 1;
    spec.end_line = d->line;
    spec.symbol = d->name;
    spec.message = msg;
    if (!oc_findings_push(ctx->out, ctx->arena, &spec)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory appending finding");
        return OC_ERR_ALLOC;
    }
    return OC_OK;
}

static oc_code run_dep_unused(const oc_pass_ctx *ctx, oc_status *st) {
    if (!ctx->manifest || !ctx->imports)
        return OC_OK; /* no input, no guess (the OC007 no-coverage tier) */
    const oc_manifest *m = ctx->manifest;
    if (!dep_names_applicable(m))
        return OC_OK;
    for (size_t i = 0; i < m->n_deps; i++) {
        const oc_dep *d = &m->deps[i];
        /* declared-order dedupe: a name listed in dependencies AND
         * devDependencies reports once (the first row anchors). */
        int dup = 0;
        for (size_t j = 0; j < i && !dup; j++)
            dup = strcmp(m->deps[j].name, d->name) == 0;
        if (dup)
            continue;
        if (dep_is_used(m, d->name, ctx->imports))
            continue;
        oc_code rc = emit_unused_finding(ctx, st, m, d);
        if (rc != OC_OK)
            return rc;
    }
    oc_status_clear(st);
    return OC_OK;
}

const oc_pass oc_pass_dep_unused = {
    "OC012",
    "unused-dependency",
    OC_SEV_WARN,
    "a declared dependency's root is named by no analyzed import record "
    "(npm/rust/ruby/php packs; the per-ecosystem matching policy; lock "
    "files never contribute declarations)",
    run_dep_unused,
};
