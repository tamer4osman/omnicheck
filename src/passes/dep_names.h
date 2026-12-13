/* SPRINT-27 (W1): the shared name-matching helpers of the
 * dependency-usage tier (OC012/OC013). Header-only statics: each pass
 * translation unit compiles its own copy, no link-surface change, and
 * the per-ecosystem matching policy lives in ONE place -- the OC008
 * duplication gate caught the first draft duplicating these between
 * the two pass files (the dogfooding gate at work).
 *
 * The matching policies are the fixed-table discipline (the OC011
 * precedent): exact segment rules and ASCII case folding, no regex,
 * no locale-dependent tolower -- every comparison is reproducible
 * byte-for-byte. docs/SPRINT-27.md section 4 is the contract. */
#ifndef OC_PASSES_DEP_NAMES_H
#define OC_PASSES_DEP_NAMES_H

#include <string.h>

#include "oc/imports.h"
#include "oc/supply.h"

/* The four honest mappings; every other ecosystem and every lock kind
 * records nothing (docs/SPRINT-27.md section 4: PyPI's distribution
 * name has no deterministic import mapping, pom.xml's reversed-domain
 * space has no honest bridge, go.mod is never read). */
static int dep_names_applicable(const oc_manifest *m) {
    return (m->kind == OC_MANIFEST_PACKAGE_JSON && m->eco == OC_ECO_NPM) ||
           (m->kind == OC_MANIFEST_CARGO_TOML && m->eco == OC_ECO_CRATES) ||
           (m->kind == OC_MANIFEST_GEMFILE && m->eco == OC_ECO_RUBYGEMS) ||
           (m->kind == OC_MANIFEST_COMPOSER_JSON && m->eco == OC_ECO_PACKAGIST);
}

/* ASCII case-insensitive equality (npm/packagist names are ASCII; the
 * fold is a fixed table, not locale-dependent tolower). */
static int dep_ci_eq(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z')
            ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z')
            cb = (char)(cb - 'A' + 'a');
        if (ca != cb)
            return 0;
        a++;
        b++;
    }
    return *a == *b;
}

/* The segment of `s` before the first occurrence of any of `seps`,
 * copied into out (bounded; an over-long segment truncates -- the
 * bounded-reader discipline). */
static void dep_first_segment(const char *s, const char *seps, char *out, size_t cap) {
    size_t n = 0;
    for (; *s && n + 1 < cap && !strchr(seps, *s); s++)
        out[n++] = *s;
    out[n] = '\0';
}

/* The npm root length of an import specifier: deep imports `'pkg/sub'`
 * root `pkg`; scoped imports `'@scope/name/...'` root `@scope/name`
 * (the two-segment rule). */
static size_t dep_npm_root_len(const char *spec) {
    if (spec[0] == '@') {
        const char *slash = strchr(spec + 1, '/');
        if (!slash)
            return strlen(spec);
        const char *slash2 = strchr(slash + 1, '/');
        if (!slash2)
            return strlen(spec);
        return (size_t)(slash2 - spec);
    }
    const char *slash = strchr(spec, '/');
    return slash ? (size_t)(slash - spec) : strlen(spec);
}

/* Ruby normalization: `-` and `/` collapse to `_` (RubyGems' own
 * require mapping: `net-http-persistent` requires as
 * `net/http/persistent`; hyphenless gems load their underscored
 * files). One char in, one char out -- lengths are preserved. */
static void dep_ruby_norm(const char *s, char *out, size_t cap) {
    size_t n = 0;
    for (; *s && n + 1 < cap; s++)
        out[n++] = (*s == '-' || *s == '/') ? '_' : *s;
    out[n] = '\0';
}

#endif /* OC_PASSES_DEP_NAMES_H */
