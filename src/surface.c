#include "oc/surface.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oc/imports.h"
#include "oc/tsconfig.h"
#include "pathutil.h"

/* ------------------------------------------------------------ vecs --- */

/* Initializes an empty export vector. */
void oc_surface_exports_init(oc_export_vec *v) {
    memset(v, 0, sizeof(*v));
}

/* Frees the export vector's backing array. */
void oc_surface_exports_destroy(oc_export_vec *v) {
    free(v->items);
    memset(v, 0, sizeof(*v));
}

/* Appends one export record (arena-owned copies); 0 on allocation failure. */
int oc_surface_export_push(oc_export_vec *v, oc_arena *a, const char *path, const char *name,
                           size_t line, int from_all) {
    if (v->n == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 64;
        oc_export_rec *grown = (oc_export_rec *)realloc(v->items, cap * sizeof(*grown));
        if (!grown)
            return 0;
        v->items = grown;
        v->cap = cap;
    }
    oc_export_rec *r = &v->items[v->n++];
    r->path = oc_arena_strdup(a, path);
    r->name = oc_arena_strdup(a, name);
    r->line = line;
    r->from_all = from_all;
    r->used = 0;
    return r->path != NULL && r->name != NULL;
}

/* Initializes an empty import-binding vector. */
void oc_surface_binds_init(oc_bind_vec *v) {
    memset(v, 0, sizeof(*v));
}

/* Frees the binding vector's backing array. */
void oc_surface_binds_destroy(oc_bind_vec *v) {
    free(v->items);
    memset(v, 0, sizeof(*v));
}

/* Appends one import-binding record (arena-owned copies); 0 on allocation failure. */
int oc_surface_bind_push(oc_bind_vec *v, oc_arena *a, const char *from_path, const char *specifier,
                         const char *name, oc_lang_family family) {
    if (v->n == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 64;
        oc_bind_rec *grown = (oc_bind_rec *)realloc(v->items, cap * sizeof(*grown));
        if (!grown)
            return 0;
        v->items = grown;
        v->cap = cap;
    }
    oc_bind_rec *r = &v->items[v->n++];
    r->from_path = oc_arena_strdup(a, from_path);
    r->specifier = oc_arena_strdup(a, specifier);
    r->name = name ? oc_arena_strdup(a, name) : NULL;
    r->family = family;
    return r->from_path != NULL && r->specifier != NULL && (name == NULL || r->name != NULL);
}

/* Initializes an empty parse-fact hint vector. */
void oc_surface_hints_init(oc_hint_vec *v) {
    memset(v, 0, sizeof(*v));
}

/* Frees the hint vector's backing array. */
void oc_surface_hints_destroy(oc_hint_vec *v) {
    free(v->items);
    memset(v, 0, sizeof(*v));
}

/* (SPRINT-26) Reserve one slot at the end of the hint vec, growing the
 * backing array by doubling when full. Returns the new (uninitialized)
 * slot or NULL on allocation failure. Shared tail of every hint pusher
 * -- the duplicated grow blocks collapsed here. */
static oc_file_hint *hint_vec_reserve(oc_hint_vec *v) {
    if (v->n == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 64;
        oc_file_hint *grown = (oc_file_hint *)realloc(v->items, cap * sizeof(*grown));
        if (!grown)
            return NULL;
        v->items = grown;
        v->cap = cap;
    }
    return &v->items[v->n++];
}

/* (SPRINT-26) Default-initialize a fresh hint record: strdup the path
 * into the arena, clear every other fact. The caller sets its specific
 * fact afterwards; returns the path strdup's success. */
static int hint_rec_init(oc_file_hint *h, oc_arena *a, const char *path) {
    h->path = oc_arena_strdup(a, path);
    h->has_shebang = 0;
    h->has_main = 0;
    h->has_top_statements = 0;
    h->package_name = NULL;
    h->namespaces = NULL;
    h->n_namespaces = 0;
    h->symbols = NULL;
    h->n_symbols = 0;
    h->swift_targets = NULL;
    h->swift_target_paths = NULL;
    h->n_swift_targets = 0;
    return h->path != NULL;
}

/* (SPRINT-26) Find the hint for `path` or append a freshly initialized
 * one (the find-or-create discipline shared by the per-fact pushers).
 * NULL on allocation failure; a failed-init record still counts as
 * appended -- exactly the original behavior. */
static oc_file_hint *hint_find_or_create(oc_hint_vec *v, oc_arena *a, const char *path) {
    for (size_t i = 0; i < v->n; i++) {
        if (strcmp(v->items[i].path, path) == 0)
            return &v->items[i];
    }
    oc_file_hint *h = hint_vec_reserve(v);
    if (!h)
        return NULL;
    if (!hint_rec_init(h, a, path))
        return NULL;
    return h;
}

/* (SPRINT-26) Append one string to an arena-owned char* list (a fresh
 * array each time, the old one stays); duplicates collapse to a no-op
 * success. Shared tail of the namespace/symbol pushers -- the
 * duplicated append blocks collapsed here. */
static int hint_str_list_append(oc_arena *a, char ***list, size_t *n, const char *s) {
    for (size_t i = 0; i < *n; i++) {
        if (strcmp((*list)[i], s) == 0)
            return 1;
    }
    char **grown = (char **)oc_arena_alloc(a, (*n + 1) * sizeof(char *));
    if (!grown)
        return 0;
    for (size_t i = 0; i < *n; i++)
        grown[i] = (*list)[i];
    grown[*n] = oc_arena_strdup(a, s);
    if (!grown[*n])
        return 0;
    *list = grown;
    (*n)++;
    return 1;
}

/* (SPRINT-26) Append one Swift target (name + declared path) to the
 * hint's parallel target arrays; duplicates by name collapse to a
 * no-op success (SPM rejects a duplicate target name at build time --
 * the analyzer reports what a second one would claim once, the set
 * semantics). */
static int hint_swift_target_append(oc_arena *a, oc_file_hint *h, const char *name,
                                    const char *declared_path) {
    for (size_t i = 0; i < h->n_swift_targets; i++) {
        if (strcmp(h->swift_targets[i], name) == 0)
            return 1;
    }
    char **gn = (char **)oc_arena_alloc(a, (h->n_swift_targets + 1) * sizeof(char *));
    char **gp = (char **)oc_arena_alloc(a, (h->n_swift_targets + 1) * sizeof(char *));
    if (!gn || !gp)
        return 0;
    for (size_t i = 0; i < h->n_swift_targets; i++) {
        gn[i] = h->swift_targets[i];
        gp[i] = h->swift_target_paths[i];
    }
    gn[h->n_swift_targets] = oc_arena_strdup(a, name);
    gp[h->n_swift_targets] = declared_path ? oc_arena_strdup(a, declared_path) : NULL;
    if (!gn[h->n_swift_targets])
        return 0;
    h->swift_targets = gn;
    h->swift_target_paths = gp;
    h->n_swift_targets++;
    return 1;
}

/* Records a file's shebang fact (creating the file's hint row on demand). */
int oc_surface_hint_push(oc_hint_vec *v, oc_arena *a, const char *path, int has_shebang) {
    oc_file_hint *h = hint_vec_reserve(v);
    if (!h)
        return 0;
    int ok = hint_rec_init(h, a, path);
    h->has_shebang = has_shebang;
    return ok;
}

/* Records a file's package-clause name (the Go entry fact). */
int oc_surface_hint_push_package(oc_hint_vec *v, oc_arena *a, const char *path,
                                 const char *package_name) {
    oc_file_hint *h = hint_find_or_create(v, a, path);
    if (!h)
        return 0;
    h->package_name = oc_arena_strdup(a, package_name);
    return h->package_name != NULL;
}

/* Records that the file defines an entry-point main (the C/Rust/Kotlin parse fact). */
int oc_surface_hint_push_main(oc_hint_vec *v, oc_arena *a, const char *path) {
    oc_file_hint *h = hint_find_or_create(v, a, path);
    if (!h)
        return 0;
    h->has_main = 1;
    return 1;
}

/* Records that the file carries top-level statements (the Swift entry fact). */
int oc_surface_hint_push_top(oc_hint_vec *v, oc_arena *a, const char *path) {
    oc_file_hint *h = hint_find_or_create(v, a, path);
    if (!h)
        return 0;
    h->has_top_statements = 1;
    return 1;
}

/* Records one declared namespace of the file (the C# same-namespace marking fact); duplicates
 * collapse. */
int oc_surface_hint_push_namespace(oc_hint_vec *v, oc_arena *a, const char *path, const char *ns) {
    oc_file_hint *h = hint_find_or_create(v, a, path);
    if (!h)
        return 0;
    /* duplicates within one file collapse (two identical declarations) */
    return hint_str_list_append(a, &h->namespaces, &h->n_namespaces, ns);
}

/* Records one exported symbol name of the file (the C++ symbol claim); duplicates collapse. */
int oc_surface_hint_push_symbol(oc_hint_vec *v, oc_arena *a, const char *path, const char *name) {
    oc_file_hint *h = hint_find_or_create(v, a, path);
    if (!h)
        return 0;
    /* duplicates within one file collapse (an overload set exports one
     * name once -- the import claims the NAME, not a signature) */
    return hint_str_list_append(a, &h->symbols, &h->n_symbols, name);
}

/* Records one declared Swift module target of the file; empty names refuse. */
int oc_surface_hint_push_swift_target(oc_hint_vec *v, oc_arena *a, const char *path,
                                      const char *name, const char *declared_path) {
    if (!v || !a || !path || !name || name[0] == '\0')
        return 0;
    oc_file_hint *h = hint_find_or_create(v, a, path);
    if (!h)
        return 0;
    return hint_swift_target_append(a, h, name, declared_path);
}

/* ---------------------------------------------------------- globs ----- */

/* Entry-point glob matcher (pack entry_points). Supported syntax:
 *   "**"  any number of path segments, including none
 *   "*"   any characters within ONE segment (never '/')
 *   anything else matches literally within a segment.
 * Deterministic and pure; recursion is bounded by the number of literal
 * segments in the pattern (pack-declared data, never user-sized). */

/* Single-segment match with at most one '*' (head/tail literal match). */
static int seg_match(const char *pat, size_t plen, const char *s, size_t slen) {
    const char *star = memchr(pat, '*', plen);
    if (!star)
        return plen == slen && (plen == 0 || memcmp(pat, s, slen) == 0);
    size_t head = (size_t)(star - pat);
    size_t tail = plen - head - 1;
    if (slen < head + tail)
        return 0;
    if (head > 0 && memcmp(pat, s, head) != 0)
        return 0;
    return tail == 0 || memcmp(star + 1, s + slen - tail, tail) == 0;
}

static int glob_match_impl(const char *pat, const char *s);

/* (SPRINT-26) The `**` arm of glob_match_impl, extracted so the main
 * loop stays under the complexity budget. `pat` points just past the
 * two asterisks; a following `/` is consumed. Returns 1 when any
 * remaining-segment alignment of the rest of the pattern matches. */
static int glob_doublestar(const char *pat, const char *s) {
    if (*pat == '/')
        pat++;
    if (*pat == '\0')
        return 1; /* trailing ** swallows the rest */
    if (glob_match_impl(pat, s))
        return 1; /* ** consumed zero segments */
    for (const char *q = s; *q; q++) {
        if (*q == '/' && glob_match_impl(pat, q + 1))
            return 1;
    }
    return 0;
}

static int glob_match_impl(const char *pat, const char *s) {
    while (1) {
        if (*pat == '\0')
            return *s == '\0';
        if (pat[0] == '*' && pat[1] == '*')
            return glob_doublestar(pat + 2, s);
        const char *pslash = strchr(pat, '/');
        size_t plen = pslash ? (size_t)(pslash - pat) : strlen(pat);
        const char *sslash = strchr(s, '/');
        size_t slen = sslash ? (size_t)(sslash - s) : strlen(s);
        if (!seg_match(pat, plen, s, slen))
            return 0;
        if (pslash) {
            if (!sslash)
                return 0; /* pattern has more segments than the path */
            pat = pslash + 1;
            s = sslash + 1;
        } else {
            return sslash == NULL; /* pattern exhausted: path must be too */
        }
    }
}

/* The pack entry-point glob test: ** crosses segments, * stays within one, bare names match the
 * basename too. */
int oc_glob_match_entry(const char *pattern, const char *path) {
    if (pattern[0] == '\0')
        return 0;
    if (pattern[0] == '*' && pattern[1] == '*')
        return glob_match_impl(pattern, path);
    /* Pack-declared bare names ("main.py") match the basename too. */
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (glob_match_impl(pattern, path))
        return 1;
    return seg_match(pattern, strlen(pattern), base, strlen(base));
}

/* (SPRINT-26) The JS/TS runner-collected suffix table: .test/.spec x
 * .js/.ts/.tsx/.jsx/.mjs/.cjs. A suffix match needs a nonempty stem. */
static int test_convention_suffixes(const char *base) {
    static const char *const SUFFIXES[] = {".test.js",  ".test.ts",  ".test.tsx", ".test.jsx",
                                           ".test.mjs", ".test.cjs", ".spec.js",  ".spec.ts",
                                           ".spec.tsx", ".spec.jsx", ".spec.mjs", ".spec.cjs"};
    size_t bl = strlen(base);
    for (size_t i = 0; i < sizeof(SUFFIXES) / sizeof(SUFFIXES[0]); i++) {
        size_t sl = strlen(SUFFIXES[i]);
        if (bl > sl && strcmp(base + bl - sl, SUFFIXES[i]) == 0)
            return 1;
    }
    return 0;
}

/* (SPRINT-26) Go: `go test` runs *_test.go files directly (SPRINT-10,
 * docs/LANGUAGES.md §Go.6) -- language-blind runner convention, like
 * conftest.py. */
static int test_convention_go(const char *base, size_t bl) {
    if (bl > 8 && strcmp(base + bl - 8, "_test.go") == 0)
        return 1;
    return 0;
}

/* (SPRINT-26) Ruby (SPRINT-16, docs/LANGUAGES.md Ruby section 6): the
 * runner-collected NAME conventions -- test_*.rb (minitest), *_test.rb
 * (minitest) and *_spec.rb (RSpec) are runner data: a zero in-degree
 * is expected and is never OC006 material. Same language-blind
 * runner-naming discipline as _test.go and Test*.java. Deliberately
 * NARROW: name-based only, NO directory claiming (the Sprint 2
 * over-broad-directory lesson -- test/support helper files
 * legitimately reference each other and must keep their honest
 * in-degree). */
static int test_convention_ruby(const char *base, size_t bl) {
    if (bl <= 3 || strcmp(base + bl - 3, ".rb") != 0)
        return 0;
    size_t stem = bl - 3;
    if (stem > 5 && memcmp(base + stem - 5, "_test", 5) == 0)
        return 1; /* *_test.rb */
    if (stem > 5 && memcmp(base + stem - 5, "_spec", 5) == 0)
        return 1; /* *_spec.rb */
    if (stem >= 5 && memcmp(base, "test_", 5) == 0)
        return 1; /* test_*.rb (stem >= 5 keeps a bare "test_" name out) */
    return 0;
}

/* (SPRINT-26) Rust (SPRINT-15, docs/LANGUAGES.md Rust section 6): a
 * .rs file DIRECTLY inside a tests/ directory is runner data -- cargo
 * compiles each as its own integration-test crate, so a zero in-degree
 * is expected and is never OC006 material. Deliberately narrow: only
 * <...>/tests/x.rs (the Sprint 2 over-broad-directory lesson;
 * tests/sub/mod.rs support modules are NOT auto-claimed). */
static int test_convention_rust(const char *path) {
    size_t pl = strlen(path);
    if (pl <= 6 || strcmp(path + pl - 3, ".rs") != 0)
        return 0;
    const char *slash = strrchr(path, '/');
    if (!slash)
        return 0;
    /* the dirname's BASENAME must be exactly "tests" */
    const char *d = path;
    for (const char *q = path; q < slash; q++)
        if (*q == '/')
            d = q + 1;
    return slash - d == 5 && memcmp(d, "tests", 5) == 0;
}

/* (SPRINT-26) Java: the Maven Surefire default includes (runner-
 * collected test classes, SPRINT-11, docs/LANGUAGES.md §Java.6):
 * Test*.java, *Test.java, *Tests.java, *TestCase.java. Same
 * language-blind runner-convention discipline as _test.go; a zero
 * in-degree test class is expected and never OC006 material. The
 * suffix match is byte-exact (memcmp of exactly the suffix length): a
 * plain strcmp against a mid-string pointer compares the REST of the
 * name ("Test.java" vs "Test" never matches) -- a bug the gson corpus
 * gate caught live; the resolver fixture alone passed for the wrong
 * reason (its StoreTest had in-degree). */
static int test_convention_java(const char *base, size_t bl) {
    if (bl <= 5 || strcmp(base + bl - 5, ".java") != 0)
        return 0;
    static const char *const JAVA_TEST_SUFFIXES[] = {"Test", "Tests", "TestCase"};
    size_t stem = bl - 5; /* length without ".java" */
    for (size_t i = 0; i < 3; i++) {
        size_t sl = strlen(JAVA_TEST_SUFFIXES[i]);
        if (stem > sl && memcmp(base + stem - sl, JAVA_TEST_SUFFIXES[i], sl) == 0)
            return 1;
    }
    if (stem >= 4 && memcmp(base, "Test", 4) == 0)
        return 1; /* Test*.java */
    return 0;
}

/* (SPRINT-26) Python runner conventions: conftest.py, test_*.py,
 * *_test.py. */
static int test_convention_python(const char *base, size_t bl) {
    static const char *const PY_NAMES[] = {"conftest.py"};
    for (size_t i = 0; i < sizeof(PY_NAMES) / sizeof(PY_NAMES[0]); i++) {
        if (strcmp(base, PY_NAMES[i]) == 0)
            return 1;
    }
    if (bl > 8 && strncmp(base, "test_", 5) == 0 && strcmp(base + bl - 3, ".py") == 0)
        return 1;
    if (bl > 8 && strncmp(base + bl - 8, "_test.py", 8) == 0)
        return 1;
    return 0;
}

/* (SPRINT-26) Jest/vitest runner-collected directory. Deliberately NOT
 * matching bare "tests/" dirs: Sprint 2's own fixtures live under
 * tests/ and over-broad directory matching classified whole repos as
 * entry points, silencing OC006 (caught by test_sprint2 before
 * landing). */
static int test_convention_jest_dir(const char *path) {
    if (strstr(path, "/__tests__/") == path || strstr(path, "/__tests__/"))
        return 1;
    return 0;
}

/* Test-file conventions: files the test runner executes directly, so a
 * zero in-degree is expected and never OC006 material. (SPRINT-26: the
 * per-language groups above are the small predicates; this public
 * predicate keeps the original group order.) */
int oc_path_is_test_convention(const char *path) {
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    size_t bl = strlen(base);
    if (test_convention_suffixes(base))
        return 1;
    if (test_convention_go(base, bl))
        return 1;
    if (test_convention_ruby(base, bl))
        return 1;
    if (test_convention_rust(path))
        return 1;
    if (test_convention_java(base, bl))
        return 1;
    if (test_convention_python(base, bl))
        return 1;
    return test_convention_jest_dir(path);
}

/* ----------------------------------------------------------- build ---- */

/* Bind-branch return codes (SPRINT-26): the orchestrator counts
 * RESOLVED binds, silently drops SKIPped binds, and runs the generic
 * file-probe path only on FALLTHROUGH (the original if-chain's fall
 * through to the generic path). */
#define SURFACE_BIND_FALLTHROUGH 0
#define SURFACE_BIND_SKIP        (-1)
#define SURFACE_BIND_RESOLVED    1

/* (SPRINT-26) The fail-open package/namespace wildcard marking shared
 * by the Java, Go and C# branches: mark every export DIRECTLY inside
 * `dir` used (subdirectories are separate packages/namespaces).
 * `req_suffix` (".java"/".cs") restricts marking to export-bearing
 * files when non-NULL. The duplicated per-family marking loops
 * collapsed here. */
static void surface_mark_exports_under_dir(oc_export_vec *exports, const char *dir,
                                           const char *req_suffix) {
    size_t dl = strlen(dir);
    size_t sl = req_suffix ? strlen(req_suffix) : 0;
    for (size_t j = 0; j < exports->n; j++) {
        oc_export_rec *e = &exports->items[j];
        if (strncmp(e->path, dir, dl) != 0 || e->path[dl] != '/')
            continue;
        if (strchr(e->path + dl + 1, '/') != NULL)
            continue; /* subdirectory: separate package */
        if (req_suffix) {
            size_t pl = strlen(e->path);
            if (pl < sl || strcmp(e->path + pl - sl, req_suffix) != 0)
                continue; /* package-info/module-info and non-.java: not export-bearing */
        }
        e->used = 1;
    }
}

/* (SPRINT-26) The declared-fact resolver entry points (Kotlin/Scala and
 * Swift share the signature). */
typedef long (*surface_resolve_targets_fn)(oc_resolve_ctx *cx, const char *from_path,
                                           const char *spec, oc_arena *a, const char ***out_targets,
                                           size_t *out_n);

/* (SPRINT-26) The Kotlin/Scala/Swift declared-fact bind branch (the
 * shared shape, SPRINT-22/23/24): resolve the import to target files,
 * then mark per-target. A wildcard claim (NULL name) marks each target
 * file's exports used wholesale -- fail-open by contract, the Java
 * wildcard discipline. A named claim (the original last segment) marks
 * only the matching export of each target file: several files may
 * carry the name, the over-mark direction is bounded by the declared
 * facts (docs/LANGUAGES.md Kotlin section 5/6, Scala section 5/6,
 * Swift section 5/6). */
static int surface_bind_declared(oc_resolve_ctx *cx, oc_arena *a, const oc_bind_rec *b,
                                 oc_export_vec *exports, surface_resolve_targets_fn resolve) {
    const char **targets = NULL;
    size_t n_targets = 0;
    if (resolve(cx, b->from_path, b->specifier, a, &targets, &n_targets) < 0)
        return SURFACE_BIND_SKIP;
    if (n_targets == 0)
        return SURFACE_BIND_SKIP;
    for (size_t t = 0; t < n_targets; t++) {
        for (size_t j = 0; j < exports->n; j++) {
            oc_export_rec *e = &exports->items[j];
            if (strcmp(e->path, targets[t]) != 0)
                continue;
            if (b->name == NULL || strcmp(e->name, b->name) == 0)
                e->used = 1;
        }
    }
    return SURFACE_BIND_RESOLVED;
}

/* (SPRINT-26) Java bind branch (resolver v1-java, SPRINT-11): a
 * wildcard import `a.b.*` is a package claim -- it marks the whole
 * package used, fail-open by contract (docs/LANGUAGES.md §Java.5/
 * §Java.6); it never binds a name. Only files DIRECTLY inside the
 * package directory are marked: subdirectories are separate packages.
 * (Single-type and static imports never reach the wildcard body; the
 * dispatch falls them through to the generic path, which resolves to
 * the ONE class file and matches the bound class name.) */
static int surface_bind_java(oc_resolve_ctx *cx, oc_arena *a, const oc_bind_rec *b,
                             oc_export_vec *exports) {
    const char *dir = oc_resolve_java_pkg_dir(cx, b->specifier, a);
    if (!dir)
        return SURFACE_BIND_SKIP;
    surface_mark_exports_under_dir(exports, dir, NULL);
    return SURFACE_BIND_RESOLVED;
}

/* (SPRINT-26) Go bind branch (resolver v1-go, SPRINT-10): a package
 * import marks the WHOLE package used -- fail-open by contract
 * (docs/LANGUAGES.md §Go.5/§Go.6); the recorded alias never narrows
 * it. Only files DIRECTLY inside the package directory are marked:
 * subdirectories are separate packages. Consequence (asserted by the
 * acceptance gate): at whole-package granularity OC005's verdict set
 * for Go is empty by construction -- the honest outcome, versus
 * guessing name-level usage. */
static int surface_bind_go(oc_resolve_ctx *cx, oc_arena *a, const oc_bind_rec *b,
                           oc_export_vec *exports) {
    const char *dir = oc_resolve_go_pkg_dir(cx, b->specifier, a);
    if (!dir)
        return SURFACE_BIND_SKIP;
    surface_mark_exports_under_dir(exports, dir, NULL);
    return SURFACE_BIND_RESOLVED;
}

/* (SPRINT-26) The SPRINT-12 Java wildcard branch: `a.b.*` names a
 * PACKAGE -- marks every public top-level type of the package's
 * direct-child .java files used, fail-open by contract
 * (docs/LANGUAGES.md Java section, the same discipline as
 * `export * from`). Reachable only when the first Java branch let the
 * bind through, i.e. never -- kept verbatim as pure motion. */
static int surface_bind_java_strict(oc_resolve_ctx *cx, oc_arena *a, const oc_bind_rec *b,
                                    oc_export_vec *exports) {
    const char *dir = oc_resolve_java_pkg_dir(cx, b->specifier, a);
    if (!dir)
        return SURFACE_BIND_SKIP;
    surface_mark_exports_under_dir(exports, dir, ".java");
    return SURFACE_BIND_RESOLVED;
}

/* (SPRINT-26) C# bind branch (resolver v1-csharp, SPRINT-13): the
 * specifier carries the directive's own tokens.
 *  - `static A.B.C` (name != NULL): a TYPE claim -- falls through to
 *    the generic file path, which marks the export matching the
 *    binding name (the Java single-type discipline);
 *  - `A.B.C` (name == NULL): a NAMESPACE claim -- marks every public
 *    top-level type of the namespace's direct-child .cs files used,
 *    fail-open by contract (docs/LANGUAGES.md C# section, the same
 *    discipline as the Go package import and the Java wildcard);
 *  - `X = A.B.C` (contains " = "): an ALIAS claim -- the documented
 *    ordered probe (type file first, namespace directory second); a
 *    file hit marks the whole file used, a directory hit marks the
 *    namespace fail-open; the alias never narrows marking (the Go
 *    alias discipline). */
static int surface_bind_csharp(oc_resolve_ctx *cx, oc_arena *a, const oc_bind_rec *b,
                               oc_export_vec *exports) {
    const char *spec_target = b->specifier;
    int is_alias = strstr(b->specifier, " = ") != NULL;
    if (is_alias)
        spec_target = strstr(b->specifier, " = ") + 3;
    if (strncmp(spec_target, "static ", 7) == 0 && !is_alias)
        return SURFACE_BIND_FALLTHROUGH; /* static type claim: the generic path */
    if (b->name && !is_alias)
        return SURFACE_BIND_FALLTHROUGH; /* unexpected shape with a name: the generic path */
    const char *type_target = is_alias ? oc_resolve_csharp_type_file(cx, spec_target, a) : NULL;
    if (type_target) {
        /* alias resolved as a TYPE file: fail-open, the alias never
         * narrows marking */
        for (size_t j = 0; j < exports->n; j++) {
            if (strcmp(exports->items[j].path, type_target) == 0)
                exports->items[j].used = 1;
        }
        return SURFACE_BIND_RESOLVED;
    }
    const char *dir = oc_resolve_csharp_ns_dir(cx, spec_target, a);
    if (!dir)
        return SURFACE_BIND_SKIP;
    surface_mark_exports_under_dir(exports, dir, ".cs");
    return SURFACE_BIND_RESOLVED;
}

/* (SPRINT-26) The generic file-probe bind path (the v2 shared
 * resolver): marks the resolved file's matching export used; a NULL
 * binding name is the wildcard/require()/dynamic shape -- all used. */
static int surface_bind_generic(oc_resolve_ctx *cx, oc_arena *a, const oc_bind_rec *b,
                                oc_export_vec *exports) {
    const char *target = oc_resolve_specifier(cx, a, b->from_path, b->specifier, b->family);
    if (!target)
        return SURFACE_BIND_SKIP;
    for (size_t j = 0; j < exports->n; j++) {
        oc_export_rec *e = &exports->items[j];
        if (strcmp(e->path, target) != 0)
            continue;
        if (!b->name)
            e->used = 1; /* wildcard/require()/dynamic: all used */
        else if (strcmp(e->name, b->name) == 0)
            e->used = 1;
    }
    return SURFACE_BIND_RESOLVED;
}

/* (SPRINT-26) Per-family bind dispatch: routes one bind record through
 * the original sequential if-chain (the family tests are mutually
 * exclusive; the Java non-wildcard shape falls through to the generic
 * path exactly as before). Reports a SURFACE_BIND_* code. */
static int surface_bind_dispatch(oc_resolve_ctx *cx, oc_arena *a, const oc_bind_rec *b,
                                 oc_export_vec *exports) {
    if (b->family == OC_LANG_JAVA) {
        size_t sl = strlen(b->specifier);
        if (sl >= 2 && strcmp(b->specifier + sl - 2, ".*") == 0)
            return surface_bind_java(cx, a, b, exports);
        /* single-type / static import: the generic path below resolves
         * the file probe and marks the binding name */
    }
    if (b->family == OC_LANG_GO)
        return surface_bind_go(cx, a, b, exports);
    if (b->family == OC_LANG_KOTLIN || b->family == OC_LANG_SCALA)
        return surface_bind_declared(cx, a, b, exports, oc_resolve_kotlin_import);
    if (b->family == OC_LANG_SWIFT)
        return surface_bind_declared(cx, a, b, exports, oc_resolve_swift_import);
    if (b->family == OC_LANG_JAVA && b->name == NULL &&
        strcmp(b->specifier + strlen(b->specifier) - 2, ".*") == 0)
        return surface_bind_java_strict(cx, a, b, exports);
    if (b->family == OC_LANG_CSHARP)
        return surface_bind_csharp(cx, a, b, exports);
    return SURFACE_BIND_FALLTHROUGH;
}

/* (SPRINT-26) One row of the Java package-mate table: analyzed .java
 * files per directory (a directory with count >= 2 means every
 * direct-child .java export has a package-mate). */
typedef struct {
    const char *dir;
    size_t count;
} mate_dir;

/* (SPRINT-26) One row of the C# namespace-mate table: analyzed files
 * per declared namespace (count >= 2 = a namespace-mate file exists). */
typedef struct {
    const char *ns;
    size_t count;
} mate_ns;

/* (SPRINT-26) Build the Java package-mate directory table: one row per
 * directory holding analyzed .java files (graph file nodes -- excluded
 * and pack-less files were never parsed, so they are not mates).
 * Grows the caller's arena table by doubling; returns 0 on arena
 * exhaustion (the partial table stays allocated, exactly like the
 * original inline loop's OOM break). */
static int surface_mate_dirs_build(oc_arena *a, const oc_graph *g, mate_dir **dirs_io,
                                   size_t *cap_io, size_t *n_io) {
    size_t n = 0;
    for (size_t i = 0; i < g->n_nodes; i++) {
        const oc_node *n_node = &g->nodes[i];
        if (n_node->kind != OC_NODE_FILE)
            continue;
        size_t pl = strlen(n_node->path);
        if (pl < 5 || strcmp(n_node->path + pl - 5, ".java") != 0)
            continue;
        char dir[1024];
        oc_path_dirname(n_node->path, dir, sizeof(dir));
        size_t k = 0;
        for (; k < n; k++)
            if (strcmp((*dirs_io)[k].dir, dir) == 0)
                break;
        if (k < n) {
            (*dirs_io)[k].count++;
            continue;
        }
        if (n == *cap_io) {
            size_t ncap = *cap_io * 2;
            mate_dir *grown = (mate_dir *)oc_arena_alloc(a, ncap * sizeof(mate_dir));
            if (!grown)
                return 0;
            memcpy(grown, *dirs_io, n * sizeof(mate_dir));
            *dirs_io = grown;
            *cap_io = ncap;
        }
        (*dirs_io)[n].dir = oc_arena_strdup(a, dir);
        if (!(*dirs_io)[n].dir)
            return 0;
        (*dirs_io)[n].count = 1;
        n++;
    }
    *n_io = n;
    return 1;
}

/* (SPRINT-26) Build the C# namespace-mate table from the declared-
 * namespace parse hints (one FILE per hint -- deduped at push). Grows
 * the caller's arena table by doubling; returns 0 on arena exhaustion. */
static int surface_mate_ns_build(oc_arena *a, const oc_hint_vec *hints, mate_ns **nss_io,
                                 size_t *cap_io, size_t *n_io) {
    size_t n = 0;
    for (size_t i = 0; i < hints->n; i++) {
        const oc_file_hint *h = &hints->items[i];
        if (h->n_namespaces == 0)
            continue;
        for (size_t k = 0; k < h->n_namespaces; k++) {
            size_t m = 0;
            for (; m < n; m++)
                if (strcmp((*nss_io)[m].ns, h->namespaces[k]) == 0)
                    break;
            if (m < n) {
                (*nss_io)[m].count++; /* one FILE per hint (deduped at push) */
                continue;
            }
            if (n == *cap_io) {
                size_t ncap = *cap_io * 2;
                mate_ns *grown = (mate_ns *)oc_arena_alloc(a, ncap * sizeof(mate_ns));
                if (!grown)
                    return 0;
                memcpy(grown, *nss_io, n * sizeof(mate_ns));
                *nss_io = grown;
                *cap_io = ncap;
            }
            (*nss_io)[n].ns = h->namespaces[k]; /* hint-owned string */
            (*nss_io)[n].count = 1;
            n++;
        }
    }
    *n_io = n;
    return 1;
}

/* (SPRINT-26) Java package-mate marking for one export: any other .java
 * file in the same directory (same package by the class-file model;
 * same-directory = same-package is Java's own rule) with count >= 2
 * marks it used, fail-open. */
static void surface_mate_mark_java(const mate_dir *dirs, size_t n_dirs, oc_export_rec *e) {
    char dir[1024];
    oc_path_dirname(e->path, dir, sizeof(dir));
    for (size_t k = 0; k < n_dirs; k++) {
        if (strcmp(dirs[k].dir, dir) == 0 && dirs[k].count >= 2) {
            e->used = 1; /* a package-mate exists: fail-open */
            return;
        }
    }
}

/* (SPRINT-26) C# namespace-mate marking for one export: any other
 * analyzed file declaring the same namespace (the declared-namespace
 * parse hints; never cross-checked against the directory) with count
 * >= 2 marks it used. */
static void surface_mate_mark_csharp(const oc_hint_vec *hints, const mate_ns *nss, size_t n_ns,
                                     oc_export_rec *e) {
    const oc_file_hint *h = NULL;
    for (size_t k = 0; k < hints->n; k++) {
        if (strcmp(hints->items[k].path, e->path) == 0) {
            h = &hints->items[k];
            break;
        }
    }
    if (!h)
        return;
    for (size_t k = 0; k < h->n_namespaces && !e->used; k++) {
        for (size_t m = 0; m < n_ns; m++) {
            if (strcmp(nss[m].ns, h->namespaces[k]) == 0 && nss[m].count >= 2) {
                e->used = 1; /* a namespace-mate file exists */
                break;
            }
        }
    }
}

/* (SPRINT-26) The mate-marking pass over the exports (Java dirs first,
 * then C# namespaces -- the original order). */
static void surface_mates_mark(const oc_hint_vec *hints, oc_export_vec *exports,
                               const mate_dir *dirs, size_t n_dirs, const mate_ns *nss,
                               size_t n_ns) {
    for (size_t i = 0; i < exports->n; i++) {
        oc_export_rec *e = &exports->items[i];
        if (e->used)
            continue;
        size_t pl = strlen(e->path);
        if (pl >= 5 && strcmp(e->path + pl - 5, ".java") == 0) {
            surface_mate_mark_java(dirs, n_dirs, e);
            continue;
        }
        if (pl < 3 || strcmp(e->path + pl - 3, ".cs") != 0)
            continue;
        surface_mate_mark_csharp(hints, nss, n_ns, e);
    }
}

/* (SPRINT-26) Package/namespace-mate marking (SPRINT-14, fail-open):
 * Java same-package types need NO import directive and C#
 * same-namespace types need NO using directive -- the import-driven
 * marking alone under-reported and produced FALSE OC005 positives for
 * types used only by their mates. Over-marking, never fabricating an
 * unused verdict; the OC005 verdict-set consequence is unchanged (the
 * pass's own precondition -- the file must itself be imported -- still
 * bounds the verdict set). Returns 0 on arena exhaustion. The namespace
 * table builds even when the dirs pass ran out of arena -- exactly the
 * original cascade. */
static int surface_mark_mates(oc_arena *a, oc_graph *g, const oc_hint_vec *hints,
                              oc_export_vec *exports) {
    size_t n_dirs = 0, n_ns = 0;
    mate_dir *dirs = (mate_dir *)oc_arena_alloc(a, 64 * sizeof(mate_dir));
    mate_ns *nss = (mate_ns *)oc_arena_alloc(a, 64 * sizeof(mate_ns));
    int oom = dirs == NULL || nss == NULL;
    int dirs_oom = oom, ns_oom = oom;
    size_t cap_dirs = 64, cap_ns = 64;
    if (!dirs_oom)
        dirs_oom = !surface_mate_dirs_build(a, g, &dirs, &cap_dirs, &n_dirs);
    if (!ns_oom)
        ns_oom = !surface_mate_ns_build(a, hints, &nss, &cap_ns, &n_ns);
    if (!dirs_oom && !ns_oom)
        surface_mates_mark(hints, exports, dirs, n_dirs, nss, n_ns);
    return !(dirs_oom || ns_oom);
}

/* (SPRINT-26) Python __all__: when a file declares it, ONLY the listed
 * names are public surface (PEP 8); the other recorded candidates are
 * demoted (from_all = -1, the demoted marker). */
static void surface_demote_python_all(oc_export_vec *exports) {
    for (size_t i = 0; i < exports->n; i++) {
        if (exports->items[i].from_all)
            continue;
        /* demote if the file has __all__ */
        int has_all = 0;
        for (size_t j = 0; j < exports->n; j++) {
            if (exports->items[j].from_all &&
                strcmp(exports->items[j].path, exports->items[i].path) == 0) {
                has_all = 1;
                break;
            }
        }
        if (has_all)
            exports->items[i].from_all = -1; /* demoted marker */
    }
}

/* (SPRINT-26) Drop demoted entries in place (stable compaction). */
static void surface_compact_demoted(oc_export_vec *exports) {
    size_t w = 0;
    for (size_t i = 0; i < exports->n; i++) {
        if (exports->items[i].from_all != -1)
            exports->items[w++] = exports->items[i];
    }
    exports->n = w;
}

/* (SPRINT-26) Allocate the per-node surface arrays and fill the
 * OC_EDGE_IMPORTS in-degree. Returns 0 on arena exhaustion. */
static int surface_arrays_build(oc_arena *a, oc_surface *s, const oc_graph *g) {
    s->in_degree = (size_t *)oc_arena_alloc(a, g->n_nodes * sizeof(size_t));
    s->entry = (unsigned char *)oc_arena_alloc(a, g->n_nodes * sizeof(unsigned char));
    if (!s->in_degree || !s->entry)
        return 0;
    memset(s->in_degree, 0, g->n_nodes * sizeof(size_t));
    memset(s->entry, 0, g->n_nodes * sizeof(unsigned char));
    for (size_t i = 0; i < g->n_edges; i++) {
        if (g->edges[i].kind == OC_EDGE_IMPORTS)
            s->in_degree[g->edges[i].to]++;
    }
    return 1;
}

/* (SPRINT-26) Parse-time hint entry facts for one file node: shebang
 * (any language), the parsed package_clause `main` (Go, SPRINT-10),
 * the parsed public static void main fact (Java, SPRINT-12), the
 * parsed static-Main and top-level-statements facts (C#, SPRINT-13):
 * each is a cheap parse fact -- a `package main` file / a main-method
 * file / a top-level-statements file is an entry point exactly like a
 * shebang script is (docs/LANGUAGES.md C# section). */
static int surface_hint_entry(const oc_hint_vec *hints, const char *path) {
    for (size_t h = 0; h < hints->n; h++) {
        if (strcmp(hints->items[h].path, path) != 0)
            continue;
        const oc_file_hint *fh = &hints->items[h];
        int entry = 0;
        if (fh->has_shebang)
            entry = 1;
        if (fh->has_main)
            entry = 1;
        if (fh->has_top_statements)
            entry = 1;
        if (fh->package_name && strcmp(fh->package_name, "main") == 0)
            entry = 1;
        return entry;
    }
    return 0;
}

/* (SPRINT-26) Pack entry_points globs for one file node (the first
 * matching glob claims it). */
static int surface_pack_entry(const oc_pack_set *ps, const char *path) {
    const oc_pack *pack = oc_packs_match_path(ps, path);
    if (!pack)
        return 0;
    for (size_t p = 0; p < pack->n_entry_points; p++) {
        if (oc_glob_match_entry(pack->entry_points[p], path))
            return 1;
    }
    return 0;
}

/* (SPRINT-26) Entry classification per file node, in the original
 * order: 1. parse-time hint facts, 2. test conventions, 3. pack
 * entry_points globs. */
static unsigned char surface_classify_entry(const oc_hint_vec *hints, const oc_pack_set *ps,
                                            const char *path) {
    int entry = surface_hint_entry(hints, path);
    /* 2. test conventions */
    if (!entry && oc_path_is_test_convention(path))
        entry = 1;
    /* 3. pack entry_points globs */
    if (!entry && ps && surface_pack_entry(ps, path))
        entry = 1;
    return (unsigned char)entry;
}

/* (SPRINT-26) Fill s->entry for every file node. */
static void surface_entries_classify(oc_surface *s, const oc_graph *g, const oc_hint_vec *hints,
                                     const oc_pack_set *ps) {
    for (size_t i = 0; i < g->n_nodes; i++) {
        const oc_node *n = &g->nodes[i];
        if (n->kind != OC_NODE_FILE)
            continue;
        s->entry[i] = surface_classify_entry(hints, ps, n->path);
    }
}

/* Builds the surface state: resolves every binding against the export table (fail-open on
 * unprovable claims), marks the used exports and classifies the entry points; NULL on allocation
 * failure. */
oc_surface *oc_surface_build(oc_arena *a, oc_graph *g, const oc_bind_vec *binds,
                             oc_export_vec *exports, const oc_hint_vec *hints,
                             const char *const *roots, size_t n_roots, const oc_pack_set *ps,
                             oc_status *st) {
    oc_surface *s = (oc_surface *)oc_arena_alloc(a, sizeof(*s));
    if (!s) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory building surface");
        return NULL;
    }
    memset(s, 0, sizeof(*s));
    s->g = g;
    s->exports = *exports; /* the vec struct: items pointer + counts; the
                            * used flags below are marked in place, so the
                            * pass-side view sees the same entries */

    /* Bind resolution + usage marking (fail-open for wildcards). */
    oc_resolve_ctx *cx = oc_resolve_ctx_new(a, g, roots, n_roots);
    if (!cx) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory building resolve context");
        return NULL;
    }
    /* the declared-fact parse hints (Kotlin resolver v1-kotlin,
     * SPRINT-22): the same channel the edge pass used */
    oc_resolve_ctx_set_hints(cx, hints);
    for (size_t i = 0; i < binds->n; i++) {
        int rc = surface_bind_dispatch(cx, a, &binds->items[i], exports);
        if (rc == SURFACE_BIND_FALLTHROUGH)
            rc = surface_bind_generic(cx, a, &binds->items[i], exports);
        if (rc == SURFACE_BIND_RESOLVED)
            s->binds_resolved++;
    }

    /* Package/namespace-mate marking (SPRINT-14, fail-open): a file's
     * exports are marked used when a MATE exists among the ANALYZED
     * files. Over-marking, never fabricating an unused verdict. */
    if (!surface_mark_mates(a, g, hints, exports)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory building mate marking");
        return NULL;
    }
    surface_demote_python_all(exports);
    surface_compact_demoted(exports);
    if (!surface_arrays_build(a, s, g)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory building surface arrays");
        return NULL;
    }
    /* Entry classification per file node. */
    surface_entries_classify(s, g, hints, ps);
    oc_status_clear(st);
    return s;
}

/* Whether the file was classified as an entry point. */
int oc_surface_is_entry(const oc_surface *s, const char *path, oc_node_id file_id) {
    if (!s || file_id == OC_NODE_INVALID || file_id >= s->g->n_nodes)
        return 0;
    (void)path;
    return s->entry[file_id] != 0;
}
