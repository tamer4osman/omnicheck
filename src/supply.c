#include "oc/supply.h"
#include "oc/xmlmini.h"

#include "pathutil.h" /* oc_path_dirname (go.mod module-root licence probe) */
#include <stdio.h>
#include <stdlib.h>

/* SPRINT-30 W4 dogfood: the repeated literals this file's gate named. */
static const char *const MSG_OUT_MEMORY_STORING_DEPENDENCY = "out of memory storing dependency";
static const char *const MSG_MANIFEST_S_JSON_OBJECT = "manifest '%s' is not a JSON object";
static const char *const MSG_OUT_MEMORY_LOADING_OSV_SNAPSHOT = "out of memory loading OSV snapshot";
static const char *const MSG_OUT_MEMORY_FORMATTING_FINDING = "out of memory formatting finding";

/*
 * Supply-chain tier (WBS 4.2). See supply.h for the contract. Everything
 * here is deterministic: fixed manifest set, fixed pattern list, fixed
 * comparison rules, vendored snapshot data with a visible date.
 */
#define OC_SUPPLY_SECRET_RULE "OC011"

/* (SPRINT-26) the exact manifest basenames, one table for both
 * directions (kind_name reports the manifest's own spelling,
 * manifest_kind_of discovers it). Exact basenames are mutually
 * exclusive, so one scan serves both. The two ASYMMETRIC spellings
 * stay outside the table: kind_name(OC_MANIFEST_CSPROJ) reports the
 * ".csproj" suffix spelling, while manifest_kind_of keeps the
 * SDK-style "*.csproj" SUFFIX rule (a file named exactly ".csproj" is
 * NOT a manifest -- the rule requires a longer name) and the
 * "build.gradle.kts" alias. docs/LANGUAGES.md C# section 6. */
static const struct {
    const char *name;
    oc_manifest_kind kind;
} MANIFEST_KIND_NAMES[] = {
    {"package.json", OC_MANIFEST_PACKAGE_JSON},
    {"pyproject.toml", OC_MANIFEST_PYPROJECT},
    {"requirements.txt", OC_MANIFEST_REQUIREMENTS},
    {"pom.xml", OC_MANIFEST_POM},
    {"go.mod", OC_MANIFEST_GOMOD},
    {"build.gradle", OC_MANIFEST_GRADLE},
    {"packages.config", OC_MANIFEST_PKGS_CONFIG},
    {"packages.lock.json", OC_MANIFEST_PKGS_LOCK},
    {"Cargo.toml", OC_MANIFEST_CARGO_TOML},
    {"Cargo.lock", OC_MANIFEST_CARGO_LOCK},
    {"Gemfile", OC_MANIFEST_GEMFILE},
    {"Gemfile.lock", OC_MANIFEST_GEMFILE_LOCK},
    {"composer.json", OC_MANIFEST_COMPOSER_JSON},
    {"composer.lock", OC_MANIFEST_COMPOSER_LOCK},
};
#define OC_MANIFEST_KIND_N_NAMES (sizeof(MANIFEST_KIND_NAMES) / sizeof(MANIFEST_KIND_NAMES[0]))

static const char *kind_name(oc_manifest_kind k) {
    if (k == OC_MANIFEST_CSPROJ)
        return ".csproj"; /* the suffix spelling, outside the table */
    for (size_t i = 0; i < OC_MANIFEST_KIND_N_NAMES; i++)
        if (MANIFEST_KIND_NAMES[i].kind == k)
            return MANIFEST_KIND_NAMES[i].name;
    return "?";
}

/* The stable spelling of a manifest kind. */
const char *oc_manifest_kind_str(oc_manifest_kind k) {
    return kind_name(k);
}

/* The stable spelling of an ecosystem (npm/PyPI/Go/Maven/NuGet/crates.io/RubyGems/Packagist). */
const char *oc_ecosystem_str(oc_ecosystem e) {
    switch (e) {
    case OC_ECO_NPM:
        return "npm";
    case OC_ECO_PYPI:
        return "PyPI";
    case OC_ECO_GO:
        return "Go";
    case OC_ECO_MAVEN:
        return "Maven";
    case OC_ECO_NUGET:
        return "NuGet";
    case OC_ECO_CRATES:
        return "crates.io";
    case OC_ECO_RUBYGEMS:
        return "rubygems";
    case OC_ECO_PACKAGIST:
        return "packagist";
    case OC_ECO_NONE:
        return "none";
    default:
        return "?";
    }
}

/* ------------------------------------------------------------ manifests */

/* Initializes an empty manifest vector. */
void oc_manifests_init(oc_manifest_vec *v) {
    v->items = NULL;
    v->n = 0;
    v->cap = 0;
}

/* Frees the manifests and each one's dependency array. */
void oc_manifests_destroy(oc_manifest_vec *v) {
    for (size_t i = 0; i < v->n; i++)
        free(v->items[i].deps); /* each manifest owns its dep array */
    free(v->items);
    oc_manifests_init(v);
}

static int manifest_push(oc_manifest_vec *v, oc_manifest m) {
    if (v->n == v->cap) {
        size_t ncap = v->cap ? v->cap * 2 : 4;
        oc_manifest *grown = (oc_manifest *)realloc(v->items, ncap * sizeof(*grown));
        if (!grown)
            return 0;
        v->items = grown;
        v->cap = ncap;
    }
    v->items[v->n++] = m;
    return 1;
}

static int dep_push(oc_manifest *m, oc_arena *a, const char *name, const char *version, size_t line,
                    int pinned) {
    if (m->n_deps == m->cap_deps) {
        size_t ncap = m->cap_deps ? m->cap_deps * 2 : 8;
        oc_dep *grown = (oc_dep *)realloc(m->deps, ncap * sizeof(*grown));
        if (!grown)
            return 0;
        m->deps = grown;
        m->cap_deps = ncap;
    }
    oc_dep *d = &m->deps[m->n_deps++];
    d->name = oc_arena_strdup(a, name);
    d->version = version ? oc_arena_strdup(a, version) : NULL;
    d->line = line;
    d->pinned = pinned;
    return d->name != NULL && (version == NULL || d->version != NULL);
}

/* A package.json dependency specifier is honestly matchable only when
 * it is an exact pin: digits and dots (optionally a leading 'v'). Range
 * specifiers (^ ~ * x >= < || -) can name many versions. */
static int npm_exact_pin(const char *spec) {
    size_t i = 0;
    if (spec[i] == 'v')
        i++;
    if (spec[i] == '\0')
        return 0;
    for (; spec[i]; i++) {
        char c = spec[i];
        if (!((c >= '0' && c <= '9') || c == '.'))
            return 0;
    }
    return 1;
}

/* BUGFIX N-2: recorded-skip vec for manifests (see supply.h). */
void oc_manifest_skips_init(oc_manifest_skip_vec *v) {
    memset(v, 0, sizeof(*v));
}

/* Frees the manifest-skip vector's backing array. */
void oc_manifest_skips_destroy(oc_manifest_skip_vec *v) {
    free(v->items);
    oc_manifest_skips_init(v);
}

static int manifest_skip_push(oc_manifest_skip_vec *v, oc_arena *a, const char *path,
                              const char *reason) {
    if (v->n == v->cap) {
        size_t ncap = v->cap ? v->cap * 2 : 8;
        oc_manifest_skip *grown = (oc_manifest_skip *)realloc(v->items, ncap * sizeof(*grown));
        if (!grown)
            return 0;
        v->items = grown;
        v->cap = ncap;
    }
    v->items[v->n].path = oc_arena_strdup(a, path);
    v->items[v->n].reason = oc_arena_strdup(a, reason);
    v->n++;
    return v->items[v->n - 1].path != NULL && v->items[v->n - 1].reason != NULL;
}

/* composer.json's platform rows (php, composer, hhvm and the ext-, lib-
 * and php- prefixed rows): platform requirements, not packages --
 * defined below, used by the shared dependency walk. */
static int composer_platform_name(const char *name);

/* SPRINT-27 (OC012/OC013) declared-name widening: one widened row --
 * EVERY dependency name is recorded, ranges included, with the pinned
 * flag carrying the exact-pin verdict. OC009 keeps its exact-pin
 * filter (the pass skips unpinned rows of the two widened manifest
 * kinds -- byte-identical output); OC012/13 match on names alone,
 * which a range hides nothing of. Returns -1 on OOM (status set). */
static int npm_dep_record(oc_manifest *m, oc_arena *a, const char *name, const char *spec,
                          oc_status *st) {
    int pinned = npm_exact_pin(spec);
    if (dep_push(m, a, name, pinned ? spec : NULL, 1, pinned))
        return 0;
    oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
    return -1;
}

/* The two-section dependency walk shared by package.json and
 * composer.json (the SPRINT-27 refactor: one walk, one widened row
 * helper -- the duplication gate caught the first draft duplicating
 * the loop between the two readers). */
static oc_code json_dep_walk(oc_manifest *m, oc_arena *a, const oc_json *root,
                             const char *const *sections, size_t n_sections, int packagist,
                             oc_status *st) {
    for (size_t s = 0; s < n_sections; s++) {
        const oc_json *deps = oc_json_get(root, sections[s]);
        if (!deps || deps->type != OC_JSON_OBJ)
            continue;
        for (size_t i = 0; i < deps->n_fields; i++) {
            const char *name = deps->keys[i];
            const char *spec = oc_json_as_str(deps->vals[i], "");
            if (packagist && composer_platform_name(name))
                continue; /* php / ext- / lib- rows: platform, not a package */
            if (npm_dep_record(m, a, name, spec, st) < 0)
                return OC_ERR_ALLOC;
        }
    }
    return OC_OK;
}

static const char *const NPM_DEP_SECTIONS[] = {"dependencies", "devDependencies"};

static oc_code load_package_json(oc_manifest *m, const char *path, const char *data, size_t len,
                                 oc_arena *a, oc_status *st) {
    oc_json *root = oc_json_parse(a, data, len, st);
    if (!root || root->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE, MSG_MANIFEST_S_JSON_OBJECT, path);
        return OC_ERR_USAGE;
    }
    const oc_json *lic = oc_json_get(root, "license");
    if (lic && lic->type == OC_JSON_STR && lic->str[0])
        m->license = lic->str;
    /* SPRINT-27 (OC013): the project's own name -- the self-import
     * exemption reads exactly this field, as written. */
    const oc_json *pname = oc_json_get(root, "name");
    if (pname && pname->type == OC_JSON_STR && pname->str[0])
        m->project_name = pname->str;
    return json_dep_walk(m, a, root, NPM_DEP_SECTIONS, 2, 0, st);
}

/* pyproject.toml: minimal line scan for the two fields the licence rule
 * and the dependency rule need. This is NOT a TOML parser; it is an
 * honest bounded reader for [project] license = "..." and dependencies
 * from `dependencies = [...]` on one logical line. Anything ambiguous is
 * skipped (recorded in docs), never guessed. */
/* (SPRINT-26) the PEP 508 name token: copy the leading name up to the
 * first extras/specifier/space boundary into namebuf. */
static size_t pyproject_dep_name(const char *start, const char *c, char *namebuf, size_t cap) {
    size_t nlen = 0;
    const char *s = start;
    while (s < c && nlen < cap - 1) {
        if (*s == '[' || *s == '(' || *s == '=' || *s == '>' || *s == '<' || *s == '!' ||
            *s == '~' || *s == ' ' || *s == ';')
            break;
        namebuf[nlen++] = *s++;
    }
    namebuf[nlen] = '\0';
    return nlen;
}

/* (SPRINT-26) the pinned-version extract of one dependency item: an
 * exact '==' whose version fits the bounded buffer; NULL when unpinned
 * or unrepresentable. */
static const char *pyproject_dep_version(oc_arena *a, const char *start, size_t nlen, const char *c,
                                         int *pinned) {
    *pinned = ((size_t)(c - start) >= nlen + 2 && start[nlen] == '=' && start[nlen + 1] == '=');
    const char *ver = NULL;
    if (*pinned) {
        const char *vs = start + nlen + 2;
        size_t vlen = (size_t)(c - vs);
        char vbuf[64];
        if (vlen < sizeof(vbuf)) {
            memcpy(vbuf, vs, vlen);
            vbuf[vlen] = '\0';
            ver = oc_arena_strdup(a, vbuf);
        }
    }
    return ver;
}

/* (SPRINT-26) one quoted dependency item inside a [project]
 * dependencies list: PEP 508 name[extras](op version) -- keep the
 * NAME; pinned only with an exact '=='. Returns 1 on OOM (status
 * set, load fails). */
static int pyproject_dep_item(oc_manifest *m, oc_arena *a, oc_status *st, const char *start,
                              const char *c) {
    char namebuf[128];
    size_t nlen = pyproject_dep_name(start, c, namebuf, sizeof(namebuf));
    int pinned = 0;
    const char *ver = pyproject_dep_version(a, start, nlen, c, &pinned);
    if (nlen > 0 && !dep_push(m, a, namebuf, ver, 1, pinned && ver != NULL)) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
        return 1;
    }
    return 0;
}

/* (SPRINT-26) skip to the next quote or the list end inside a
 * [project] dependencies bracket range. */
static const char *pyproject_skip_to_quote(const char *c, const char *end) {
    while (c < end && *c != '"' && *c != '\'' && *c != ']')
        c++;
    return c;
}

/* (SPRINT-26) the [project] dependencies line: scan the bounded
 * bracket range for quoted items and record each. Returns 1 on OOM
 * (status set, load fails). */
static int pyproject_dependencies(oc_manifest *m, oc_arena *a, oc_status *st, const char *line,
                                  size_t i, size_t linelen) {
    const char *q = memchr(line + i, '[', linelen - i);
    const char *end = memchr(line + i, ']', linelen - i);
    if (!(q && end && end > q))
        return 0;
    const char *c = q + 1;
    while (c < end) {
        c = pyproject_skip_to_quote(c, end);
        if (c >= end)
            break;
        char quote = *c++;
        const char *start = c;
        while (c < end && *c != quote)
            c++;
        if (c > start && pyproject_dep_item(m, a, st, start, c))
            return 1;
        if (c < end)
            c++; /* past closing quote */
    }
    return 0;
}

/* (SPRINT-26) the [project] license line: the first quoted string is
 * the license expression (recorded once). */
static void pyproject_license(oc_manifest *m, oc_arena *a, const char *line, size_t i,
                              size_t linelen) {
    if (m->license)
        return;
    const char *q = memchr(line + i, '"', linelen - i);
    if (!q)
        return;
    const char *q2 = memchr(q + 1, '"', (size_t)(line + linelen - q - 1));
    if (q2 && q2 > q + 1)
        m->license = oc_arena_strndup(a, q + 1, (size_t)(q2 - q - 1));
}

/* (SPRINT-26) classify one pyproject line after leading-whitespace
 * strip: 0 = section header, 1 = license, 2 = dependencies, -1 =
 * ignorable. *i receives the first non-blank offset. */
static int pyproject_line_kind(const char *line, size_t linelen, size_t *i) {
    size_t w = 0;
    while (w < linelen && (line[w] == ' ' || line[w] == '\t'))
        w++;
    *i = w;
    if (w < linelen && line[w] == '[')
        return 0;
    if (linelen - w >= 9 && memcmp(line + w, "license =", 9) == 0)
        return 1;
    if (linelen - w >= 14 && memcmp(line + w, "dependencies =", 14) == 0)
        return 2;
    return -1;
}

static oc_code load_pyproject(oc_manifest *m, const char *path, const char *data, oc_arena *a,
                              oc_status *st) {
    m->kind = OC_MANIFEST_PYPROJECT;
    m->eco = OC_ECO_PYPI;
    (void)path;
    int in_project = 0;
    const char *p = data;
    while (p && *p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        /* strip a trailing \r */
        if (linelen > 0 && p[linelen - 1] == '\r')
            linelen--;
        size_t i = 0;
        int kind = pyproject_line_kind(p, linelen, &i);
        if (kind == 0) {
            in_project = (linelen - i >= 9 && memcmp(p + i, "[project]", 9) == 0);
        } else if (in_project && kind == 1) {
            pyproject_license(m, a, p, i, linelen);
        } else if (in_project && kind == 2) {
            /* dependencies = ["name==1.2.3", 'x>=2'] */
            if (pyproject_dependencies(m, a, st, p, i, linelen))
                return OC_ERR_ALLOC;
        }
        p = eol ? eol + 1 : NULL;
    }
    return OC_OK;
}

/* requirements.txt: one requirement per line, 'name==version' is a pin.
 * Lines: '#' comments, '-r' includes, blanks are skipped. */
/* (SPRINT-26) the requirement name token: the leading run up to the
 * first specifier/space/extras boundary. */
static size_t req_name(const char *s, size_t len) {
    size_t nlen = 0;
    while (nlen < len) {
        char c = s[nlen];
        if (c == '=' || c == '>' || c == '<' || c == '!' || c == '~' || c == ' ' || c == ';' ||
            c == '[')
            break;
        nlen++;
    }
    return nlen;
}

/* (SPRINT-26) the pinned requirement version: an exact '==' whose
 * version token (up to blank/semicolon/comma) fits the bounded buffer;
 * NULL when unpinned or unrepresentable (*pinned stays 1 so the caller
 * keeps the pre-split flag, downgraded at the push by the NULL). */
static const char *req_version(oc_arena *a, const char *line, size_t i, size_t nlen, size_t linelen,
                               int *pinned) {
    *pinned = (i + nlen + 1 < linelen && line[i + nlen] == '=' && line[i + nlen + 1] == '=');
    if (!*pinned)
        return NULL;
    size_t vs = i + nlen + 2;
    size_t vlen = 0;
    while (vs + vlen < linelen) {
        char c = line[vs + vlen];
        if (c == ' ' || c == ';' || c == ',')
            break;
        vlen++;
    }
    if (vlen == 0 || vlen >= 64)
        return NULL;
    char vbuf[64];
    memcpy(vbuf, line + vs, vlen);
    vbuf[vlen] = '\0';
    return oc_arena_strdup(a, vbuf);
}

/* (SPRINT-26) one requirement line item: record the dependency; OOM
 * fails the load (returns 1, status set). */
static int req_item(oc_manifest *m, oc_arena *a, oc_status *st, const char *line, size_t i,
                    size_t linelen, size_t lineno) {
    const char *s = line + i;
    size_t nlen = req_name(s, linelen - i);
    if (nlen == 0 || nlen >= 128)
        return 0;
    char namebuf[128];
    memcpy(namebuf, s, nlen);
    namebuf[nlen] = '\0';
    int pinned = 0;
    const char *ver = req_version(a, line, i, nlen, linelen, &pinned);
    if (!dep_push(m, a, namebuf, ver, lineno, pinned && ver != NULL)) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
        return 1;
    }
    return 0;
}

static oc_code load_requirements(oc_manifest *m, const char *path, const char *data, oc_arena *a,
                                 oc_status *st) {
    m->kind = OC_MANIFEST_REQUIREMENTS;
    m->eco = OC_ECO_PYPI;
    (void)path;
    size_t lineno = 0;
    const char *p = data;
    while (p && *p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        if (linelen > 0 && p[linelen - 1] == '\r')
            linelen--;
        lineno++;
        size_t i = 0;
        while (i < linelen && (p[i] == ' ' || p[i] == '\t'))
            i++;
        if (i < linelen && p[i] != '#' && p[i] != '-' && req_item(m, a, st, p, i, linelen, lineno))
            return OC_ERR_ALLOC;
        p = eol ? eol + 1 : NULL;
    }
    return OC_OK;
}

/* go.mod (SPRINT-11, docs/LANGUAGES.md §Go.6): a minimal line reader
 * for the two things the supply tier needs. This is NOT a go.mod parser;
 * it is an honest bounded reader: the `module` clause names the module
 * (the go.mod directory is its root), `require` entries (single and
 * grouped; `// indirect` included -- they are real build inputs) carry
 * an exact semantic version, so every require is a pin; version ranges
 * do not exist in go.mod. The go/toolchain directives and the
 * exclude/replace/retract statements are not dependencies and are
 * skipped. Comments (`//`) and blanks are skipped; anything ambiguous
 * is skipped (recorded here), never guessed. */
static void gomod_strip_comment(char *s, size_t *len) {
    /* the COMMENT marker is a double slash; module paths contain single
     * slashes ("golang.org/x/crypto"), so scan for "//" as a pair */
    for (size_t i = 0; i + 1 < *len; i++) {
        if (s[i] == '/' && s[i + 1] == '/') {
            *len = i;
            return;
        }
    }
}

static void gomod_tokens(char *s, size_t len, char *tok[3], size_t *n_tok) {
    size_t i = 0, n = 0;
    while (i < len && n < 3) {
        while (i < len && (s[i] == ' ' || s[i] == '\t'))
            i++;
        if (i >= len)
            break;
        tok[n++] = s + i;
        while (i < len && s[i] != ' ' && s[i] != '\t')
            i++;
        s[i] = '\0'; /* safe: the line buffer is writable and mutable */
        i++;
    }
    *n_tok = n;
}

/* (SPRINT-26) shared go.mod dependency push: OOM fails the load
 * (returns 1, status set). */
static int gomod_push_dep(oc_manifest *m, oc_arena *a, oc_status *st, const char *name,
                          const char *ver, size_t lineno) {
    if (dep_push(m, a, name, ver, lineno, 1))
        return 0;
    oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
    return 1;
}

/* (SPRINT-26) one go.mod token line inside/outside the require block:
 * `require (` opens the grouped form, `require mod ver` and bare
 * `mod ver` lines (inside the block) push, `)` closes. Returns 1 on
 * OOM (status set, load fails). */
static int gomod_line(oc_manifest *m, oc_arena *a, oc_status *st, char **tok, size_t n_tok,
                      size_t lineno, int *in_require) {
    if (n_tok == 0)
        return 0;
    if (strcmp(tok[0], "require") == 0) {
        if (n_tok >= 2 && strcmp(tok[1], "(") == 0) {
            *in_require = 1; /* grouped block: entries follow */
        } else if (n_tok >= 3) {
            return gomod_push_dep(m, a, st, tok[1], tok[2], lineno);
        }
        return 0;
    }
    if (*in_require && strcmp(tok[0], ")") != 0 && n_tok >= 2)
        return gomod_push_dep(m, a, st, tok[0], tok[1], lineno);
    if (strcmp(tok[0], ")") == 0)
        *in_require = 0;
    return 0;
}

static oc_code load_gomod(oc_manifest *m, const char *path, const char *data, oc_arena *a,
                          oc_status *st) {
    m->kind = OC_MANIFEST_GOMOD;
    m->eco = OC_ECO_GO;
    (void)path;
    /* arena-owned mutable line buffer (tokens are NUL-terminated in place) */
    char *buf = oc_arena_alloc(a, strlen(data) + 1);
    if (!buf) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory storing go.mod line buffer");
        return OC_ERR_ALLOC;
    }
    size_t lineno = 0;
    int in_require = 0;
    const char *p = data;
    while (p && *p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        if (linelen > 0 && p[linelen - 1] == '\r')
            linelen--;
        lineno++;
        memcpy(buf, p, linelen);
        buf[linelen] = '\0';
        gomod_strip_comment(buf, &linelen);
        size_t i = 0;
        while (i < linelen && (buf[i] == ' ' || buf[i] == '\t'))
            i++;
        char *tok[3];
        size_t n_tok = 0;
        gomod_tokens(buf + i, linelen - i, tok, &n_tok);
        if (gomod_line(m, a, st, tok, n_tok, lineno, &in_require))
            return OC_ERR_ALLOC;
        p = eol ? eol + 1 : NULL;
    }
    return OC_OK;
}

/* OC010 licence detection for go.mod (docs/LANGUAGES.md §Go.6, SPRINT-11
 * amendment): go.mod carries NO licence field. The module clause
 * identifies the module root -- the go.mod's own directory -- and a
 * licence FILE (basename exactly LICENSE, LICENCE, COPYING or NOTICE,
 * compared case-insensitively) directly inside that root, among the
 * DISCOVERED files, decides: found -> the licence is detected (the
 * text is never parsed); absent -> m->license stays NULL and OC010
 * warns, same as the npm/pyproject manifests. In-universe: the probe
 * reads the already-discovered file list, never the filesystem. */
static void gomod_detect_licence(oc_manifest *m, oc_arena *a, const char *const *files,
                                 size_t n_files) {
    static const char *const LICENCE_BASES[] = {"license", "licence", "copying", "notice"};
    char root[1024];
    oc_path_dirname(m->path, root, sizeof(root));
    size_t rl = strlen(root);
    for (size_t i = 0; i < n_files; i++) {
        if (strncmp(files[i], root, rl) != 0 || files[i][rl] != '/')
            continue;
        const char *rest = files[i] + rl + 1;
        if (strchr(rest, '/') != NULL)
            continue; /* not directly inside the module root */
        char base[128];
        size_t bl = strlen(rest);
        if (bl == 0 || bl >= sizeof(base))
            continue;
        for (size_t c = 0; c <= bl; c++)
            base[c] = (char)((rest[c] >= 'A' && rest[c] <= 'Z') ? rest[c] - 'A' + 'a' : rest[c]);
        for (size_t k = 0; k < sizeof(LICENCE_BASES) / sizeof(LICENCE_BASES[0]); k++) {
            if (strcmp(base, LICENCE_BASES[k]) != 0)
                continue;
            m->license = oc_arena_sprintf(a, "module-root file %s", rest);
            return;
        }
    }
}

/* pom.xml (SPRINT-11, docs/LANGUAGES.md §Java.6): a minimal, honest XML
 * scanner for exactly the three facts the supply tier needs -- the
 * project licence clause (OC010) and the dependency coordinates with
 * their versions (OC009, OSV ecosystem Maven, names are the OSV Maven
 * convention "group:artifact"). This is NOT an XML parser; it is a
 * bounded element-stack walk in the pyproject.toml precedent. Scope and
 * never-guess rules, all pinned by the fixtures:
 *   - only the ROOT-LEVEL <dependencies> (a direct child of <project>)
 *     is read; <dependencyManagement>, profile, build and plugin
 *     dependency blocks are NOT dependencies of the project and are
 *     skipped (recorded descope);
 *   - a dependency is pinned only when <version> names ONE usable
 *     version: no property references (${...} is never substituted --
 *     guessing the property value would be fabrication), no Maven
 *     ranges ([..] (..) or anything with a comma), no LATEST/RELEASE;
 *   - a dependency with no <version> is unpinned (inherited from a
 *     parent pom or dependencyManagement -- out of scope) and is
 *     reported by OC009 as warn, never matched;
 *   - the licence is the first <name> inside <licenses><license>
 *     ("the project clause"); licence inheritance from a parent pom is
 *     out of scope and never guessed.
 * Line anchoring: the scanner does not track line numbers, so manifest
 * findings anchor at line 1 (the package.json precedent -- the report
 * must not guess). */
#define OC_POM_MAX_DEPTH 64
#define OC_POM_NAME_CAP  48

typedef struct {
    char name[OC_POM_NAME_CAP];
} pom_frame;

/* True when the element name is one of the simple-text facts the scanner
 * captures. */
static int pom_is_capture_name(const char *n, size_t len) {
    if (len == 7 && memcmp(n, "groupId", 7) == 0)
        return 1;
    if (len == 10 && memcmp(n, "artifactId", 10) == 0)
        return 1;
    if (len == 7 && memcmp(n, "version", 7) == 0)
        return 1;
    if (len == 4 && memcmp(n, "name", 4) == 0)
        return 1;
    return 0;
}

/* A pom <version> is honestly matchable only when it names ONE version:
 * no property references ("${...}" is never substituted), no Maven
 * ranges (anything with [ ] ( ) or a comma), no LATEST/RELEASE aliases. */
static int maven_exact_pin(const char *v) {
    if (!v || v[0] == '\0')
        return 0;
    if (strcmp(v, "LATEST") == 0 || strcmp(v, "RELEASE") == 0)
        return 0;
    for (const char *p = v; *p; p++) {
        if (*p == '$' || *p == '[' || *p == ']' || *p == '(' || *p == ')' || *p == ',')
            return 0;
    }
    return 1;
}

/* (SPRINT-26) a comment/DOCTYPE or processing-instruction construct:
 * skip it whole. Returns 1 skipped (retry the scan), 0 not such a
 * construct, -1 unterminated (the reader stops honestly). *pp sits
 * just past the '<'. */

/* (SPRINT-26) the tag-name run: the bytes up to whitespace or '>'. */

/* (SPRINT-26) one bounded-XML token step, shared by the manifest XML
 * readers (the coverage adapters keep their own identical shape until
 * their own batch): skip comments/DOCTYPE/processing instructions, then
 * parse the next tag head. Outputs: *closing, name (NUL-terminated,
 * capped), *nlen, *selfclosing, *text_start (bytes after '>'); *pp
 * ends past the tag. Returns 1 tag parsed, 3 junk name (empty or
 * over-long: the caller skips it honestly), 2 construct skipped (retry
 * the scan), 0 end of input, -1 unterminated. */
/* (SPRINT-26) the bounded-XML token helpers are shared with the
 * coverage readers (src/xmlmini.c); these are the reader-local
 * spellings. */
static int xml_skip_construct(const char **pp) {
    return oc_xml_skip_construct(pp);
}

static size_t xml_name_len(const char *c) {
    return oc_xml_name_len(c);
}

static char *xml_attr(oc_arena *a, const char *s, const char *attr) {
    return oc_xml_attr_quoted(a, s, attr);
}

static int xml_scan_tag(const char **pp, char *name, size_t cap, size_t *nlen, int *closing,
                        int *selfclosing, const char **text_start) {
    const char *lt = strchr(*pp, '<');
    if (!lt)
        return 0;
    *pp = lt + 1;
    int skip = xml_skip_construct(pp);
    if (skip)
        return skip < 0 ? -1 : 2; /* skipped construct: retry the scan */
    const char *c = *pp;
    *closing = (*c == '/');
    if (*closing)
        c++;
    *nlen = xml_name_len(c);
    const char *gt = strchr(c, '>');
    if (!gt)
        return -1;
    *selfclosing = (gt > c && gt[-1] == '/');
    *text_start = gt + 1;
    *pp = gt + 1;
    if (*nlen == 0 || *nlen >= cap)
        return 3;
    memcpy(name, c, *nlen);
    name[*nlen] = '\0';
    return 1;
}

/* (SPRINT-26) the trimmed [s, e2) span of an element's text (XML
 * whitespace stripped on both ends). */
static void pom_trim_text(const char *text_start, const char *lt2, const char **s,
                          const char **e2) {
    *s = text_start;
    *e2 = lt2;
    while (*s < *e2 && (**s == ' ' || **s == '\t' || **s == '\n' || **s == '\r'))
        (*s)++;
    while (*e2 > *s &&
           ((*e2)[-1] == ' ' || (*e2)[-1] == '\t' || (*e2)[-1] == '\n' || (*e2)[-1] == '\r'))
        (*e2)--;
}

/* (SPRINT-26) the first <licenses><license><name> text is the licence
 * (trimmed; recorded once). */
static void pom_license_text(oc_manifest *m, oc_arena *a, const char *text_start, int *lic_done) {
    const char *lt2 = strchr(text_start, '<');
    if (!lt2 || lt2 <= text_start)
        return;
    const char *s, *e2;
    pom_trim_text(text_start, lt2, &s, &e2);
    if (e2 > s) {
        m->license = oc_arena_strndup(a, s, (size_t)(e2 - s));
        *lic_done = m->license != NULL;
    }
}

/* (SPRINT-27 W6) the pom scanner's mutable state, one struct instead of
 * the eleven threaded parameters (the OC023 self-scan finding): the
 * element stack and depth, the root-project / dependency-block /
 * licence flags, and the bounded group/artifact/version capture
 * buffers. The scanner helpers take the struct by pointer; the state
 * mutations stay exactly what the threaded-pointer shape mutated. */
typedef struct pom_scan {
    pom_frame stack[OC_POM_MAX_DEPTH];
    size_t depth;
    int root_project;
    int in_dep;
    int lic_done;
    char gbuf[160];
    char abuf[160];
    char vbuf[160];
    int have_g, have_a, have_v;
} pom_scan;

/* (SPRINT-26) one simple-text dependency element (groupId/artifactId/
 * version carry no nested markup in a valid pom): the trimmed bytes up
 * to the next '<' are the value, when it fits the bounded buffer. */
static void pom_capture_text(const char *name, const char *text_start, pom_scan *ps) {
    const char *lt2 = strchr(text_start, '<');
    if (!lt2 || lt2 <= text_start)
        return;
    const char *s, *e2;
    pom_trim_text(text_start, lt2, &s, &e2);
    size_t vlen = (size_t)(e2 - s);
    char *dst = strcmp(name, "groupId") == 0
                    ? ps->gbuf
                    : (strcmp(name, "artifactId") == 0 ? ps->abuf : ps->vbuf);
    int *flag = strcmp(name, "groupId") == 0
                    ? &ps->have_g
                    : (strcmp(name, "artifactId") == 0 ? &ps->have_a : &ps->have_v);
    if (vlen < sizeof(ps->gbuf)) {
        memcpy(dst, s, vlen);
        dst[vlen] = '\0';
        *flag = 1;
    }
}

/* (SPRINT-26) a closing tag: pop the frame; the </dependency> close
 * flushes the captured group:artifact (+ the version when exactly
 * pinned). Returns 1 ok, -1 OOM (status set). */
static int pom_close_tag(oc_manifest *m, oc_arena *a, oc_status *st, const char *name,
                         pom_scan *ps) {
    if (ps->in_dep && strcmp(name, "dependency") == 0) {
        ps->in_dep = 0;
        if (ps->have_g && ps->have_a) {
            char depname[324];
            snprintf(depname, sizeof(depname), "%s:%s", ps->gbuf, ps->abuf);
            int pinned = ps->have_v && maven_exact_pin(ps->vbuf);
            if (!dep_push(m, a, depname, pinned ? ps->vbuf : NULL, 1, pinned && ps->have_v)) {
                oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
                return -1;
            }
        }
        ps->have_g = ps->have_a = ps->have_v = 0;
        ps->gbuf[0] = ps->abuf[0] = ps->vbuf[0] = '\0';
    }
    return 1;
}

/* (SPRINT-26) the <licenses><license><name> gate of an opening element. */
static void pom_maybe_license(oc_manifest *m, oc_arena *a, const char *name, pom_scan *ps,
                              const char *text_start) {
    if (ps->depth >= 3 && !ps->lic_done && strcmp(name, "name") == 0 &&
        strcmp(ps->stack[ps->depth - 2].name, "license") == 0 &&
        strcmp(ps->stack[ps->depth - 3].name, "licenses") == 0)
        pom_license_text(m, a, text_start, &ps->lic_done);
}

/* (SPRINT-26) the root-level <project><dependencies><dependency> gate
 * of an opening element: the only dependency block v1 reads
 * (dependencyManagement/profiles/build are not project dependencies --
 * recorded descope). */
static void pom_maybe_dep_open(const char *name, pom_scan *ps) {
    if (ps->depth == 3 && ps->in_dep == 0 && strcmp(name, "dependency") == 0 &&
        strcmp(ps->stack[ps->depth - 2].name, "dependencies") == 0 &&
        strcmp(ps->stack[ps->depth - 3].name, "project") == 0)
        ps->in_dep = 1;
}

/* (SPRINT-26) the capture gate of an opening element: a simple-text
 * element inside a dependency block. */
static void pom_maybe_capture(const char *name, pom_scan *ps, const char *text_start) {
    if (ps->in_dep && ps->depth >= 2 && strcmp(ps->stack[ps->depth - 1].name, name) == 0 &&
        pom_is_capture_name(name, strlen(name)))
        pom_capture_text(name, text_start, ps);
}

/* (SPRINT-26) an opening element: push the frame, then update the
 * scanner state (root-project flag, licence text, dependency block
 * entry, group/artifact/version capture). */
static void pom_open_tag(oc_manifest *m, oc_arena *a, const char *name, const char *text_start,
                         pom_scan *ps) {
    if (ps->depth == 0)
        ps->root_project = (strcmp(name, "project") == 0);
    if (ps->depth < OC_POM_MAX_DEPTH) {
        memcpy(ps->stack[ps->depth].name, name, strlen(name) + 1);
        ps->depth++;
    }
    pom_maybe_license(m, a, name, ps, text_start);
    pom_maybe_dep_open(name, ps);
    pom_maybe_capture(name, ps, text_start);
}

static oc_code load_pom(oc_manifest *m, const char *path, const char *data, oc_arena *a,
                        oc_status *st) {
    m->kind = OC_MANIFEST_POM;
    m->eco = OC_ECO_MAVEN;
    (void)path;
    pom_scan ps;
    memset(&ps, 0, sizeof(ps));
    ps.gbuf[0] = ps.abuf[0] = ps.vbuf[0] = '\0';

    const char *p = data;
    for (;;) {
        char name[OC_POM_NAME_CAP];
        size_t nlen = 0;
        int closing = 0, selfclosing = 0;
        const char *text_start = NULL;
        int t = xml_scan_tag(&p, name, sizeof(name), &nlen, &closing, &selfclosing, &text_start);
        if (t == 2 || t == 3)
            continue; /* skipped construct / junk name */
        if (t <= 0)
            break; /* end of input (-1: unterminated, the rest is unread) */
        if (closing) {
            if (ps.depth == 0)
                continue;
            ps.depth--;
            if (pom_close_tag(m, a, st, name, &ps) < 0)
                return OC_ERR_ALLOC;
            continue;
        }
        if (!selfclosing)
            pom_open_tag(m, a, name, text_start, &ps);
    }
    if (ps.depth != 0 || !ps.root_project) {
        /* the walk must end on the root element's close; anything else is
         * a truncated/foreign file, never silently half-parsed */
        oc_status_set(st, OC_ERR_USAGE, "manifest '%s' is not a complete pom.xml", path);
        return OC_ERR_USAGE;
    }
    return OC_OK;
}
static char *xml_strip_comments(oc_arena *a, const char *data) {
    size_t n = strlen(data);
    char *out = oc_arena_alloc(a, n + 1);
    if (!out)
        return NULL;
    size_t w = 0;
    for (size_t i = 0; i < n;) {
        if (i + 4 <= n && memcmp(data + i, "<!--", 4) == 0) {
            const char *end = strstr(data + i + 4, "-->");
            if (!end)
                break; /* unterminated comment: the rest is dropped, honest */
            i = (size_t)(end - data) + 3;
            continue;
        }
        out[w++] = data[i++];
    }
    out[w] = '\0';
    return out;
}

/* Content of the first <tag>...</tag> block starting at s (NULL when
 * absent or empty). The returned pointer lives in the stripped buffer. */
static const char *xml_block(const char *s, const char *tag, const char **end_out) {
    char open[64], close[64];
    snprintf(open, sizeof(open), "<%s", tag);
    snprintf(close, sizeof(close), "</%s>", tag);
    const char *p = s;
    while ((p = strstr(p, open)) != NULL) {
        p += strlen(open);
        if (*p == '>' || (*p == ' ' && strchr(p, '>'))) {
            const char *gt = strchr(p, '>');
            if (!gt)
                return NULL;
            const char *content = gt + 1;
            const char *closep = strstr(content, close);
            if (!closep)
                return NULL;
            if (end_out)
                *end_out = closep + strlen(close);
            /* trim: return content with the exact span; caller bounds it
             * by the close tag position */
            return content;
        }
    }
    return NULL;
}

static char *xml_text_span(oc_arena *a, const char *content, const char *close_tag) {
    const char *closep = strstr(content, close_tag);
    if (!closep || closep == content)
        return NULL;
    /* trim whitespace both ends */
    const char *s = content;
    const char *e = closep;
    while (s < e && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n'))
        s++;
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
        e--;
    if (e <= s)
        return NULL;
    return oc_arena_strndup(a, s, (size_t)(e - s));
}

/* Value of attr="..." inside the element text starting at s (bounded by
 * the element's '>'). */

/* .csproj (SPRINT-13, docs/LANGUAGES.md C# section 6): the same bounded
 * XML reader as pom.xml -- NOT an XML parser. Comments are stripped
 * first (a commented-out PackageReference must not be read as a real
 * one). OC009 deps: <PackageReference Include="X" Version="v"/> entries
 * (attribute, or child element in the non-self-closing form) record an
 * `X` pin when the version is an EXACT literal -- alphanumeric, dot,
 * dash, plus only; `$(...)` property references, floating `*` versions
 * and ranges are NOT pins (unpinned = warn, never guessed).
 * ProjectReference entries are in-repo project links, not external
 * dependencies -- not read (recorded in the contract).
 * OC010 licence, honestly layered by what the format can declare:
 * <PackageLicenseExpression> (the SPDX expression the project
 * declares) first; else <PackageLicenseFile> naming a licence file
 * that exists among the DISCOVERED files directly inside the project
 * root; else the Go-convention project-root licence-FILE detection
 * (LICENSE, LICENCE, COPYING, NOTICE; case-insensitive basename).
 * Licence text is never parsed; none of the three -> m->license stays
 * NULL and OC010 warns, same as every other manifest. */
static int csproj_exact_pin(const char *v) {
    if (!v || v[0] == '\0')
        return 0;
    for (const char *p = v; *p; p++) {
        char c = *p;
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                 c == '.' || c == '-' || c == '+';
        if (!ok)
            return 0; /* $(), *, [, ], spaces: a moving target is not a pin */
    }
    return 1;
}

/* The project-root licence-FILE probe (the Go convention): a basename
 * exactly LICENSE, LICENCE, COPYING or NOTICE (case-insensitive)
 * directly inside the .csproj's directory, among the DISCOVERED files.
 * In-universe: reads the already-discovered file list, never the FS. */
static const char *csproj_root_licence_file(const char *path, const char *const *files,
                                            size_t n_files, oc_arena *a) {
    static const char *const LICENCE_BASES[] = {"license", "licence", "copying", "notice"};
    char root[1024];
    oc_path_dirname(path, root, sizeof(root));
    size_t rl = strlen(root);
    for (size_t i = 0; i < n_files; i++) {
        if (strncmp(files[i], root, rl) != 0 || files[i][rl] != '/')
            continue;
        const char *rest = files[i] + rl + 1;
        if (strchr(rest, '/') != NULL)
            continue; /* not directly inside the project root */
        char base[128];
        size_t bl = strlen(rest);
        if (bl == 0 || bl >= sizeof(base))
            continue;
        for (size_t c = 0; c <= bl; c++)
            base[c] = (char)((rest[c] >= 'A' && rest[c] <= 'Z') ? rest[c] - 'A' + 'a' : rest[c]);
        for (size_t k = 0; k < sizeof(LICENCE_BASES) / sizeof(LICENCE_BASES[0]); k++) {
            if (strcmp(base, LICENCE_BASES[k]) != 0)
                continue;
            return oc_arena_sprintf(a, "project-root file %s", rest);
        }
    }
    return NULL;
}

/* (SPRINT-26) step 2 of the licence layering: the named licence file
 * must exist among the discovered files in the project root. */
static void csproj_license_file(oc_manifest *m, oc_arena *a, const char *path,
                                const char *const *files, size_t n_files, const char *t) {
    char root[1024];
    oc_path_dirname(path, root, sizeof(root));
    char want[1200];
    if (snprintf(want, sizeof(want), "%s/%s", root, t) >= (int)sizeof(want))
        return;
    for (size_t i = 0; i < n_files; i++) {
        if (strcmp(files[i], want) == 0) {
            m->license = oc_arena_sprintf(a, "PackageLicenseFile %s", t);
            return;
        }
    }
}

/* (SPRINT-26) the OC010 licence layering of a .csproj: step 1
 * PackageLicenseExpression; step 2 PackageLicenseFile naming a licence
 * file that exists among the discovered files in the project root;
 * step 3 the project-root licence-FILE convention (Go's). */
static void csproj_licence_layer(oc_manifest *m, oc_arena *a, const char *buf, const char *path,
                                 const char *const *files, size_t n_files) {
    const char *expr_end = NULL;
    const char *expr = xml_block(buf, "PackageLicenseExpression", &expr_end);
    if (expr && expr_end) {
        char *t = xml_text_span(a, expr, "</PackageLicenseExpression>");
        if (t && t[0])
            m->license = t;
    }
    if (m->license)
        return;
    const char *lf_end = NULL;
    const char *lf = xml_block(buf, "PackageLicenseFile", &lf_end);
    if (lf && lf_end) {
        char *t = xml_text_span(a, lf, "</PackageLicenseFile>");
        if (t && t[0])
            csproj_license_file(m, a, path, files, n_files, t);
    }
    /* step 3: the project-root licence-FILE convention (Go's) */
    if (!m->license)
        m->license = csproj_root_licence_file(path, files, n_files, a);
}

/* (SPRINT-26) one <PackageReference> block: the attribute or
 * child-element version; the pinned rule is the csproj charset. An
 * Include-less block records nothing. Returns the cursor after the
 * block, NULL when the block is unterminated (the caller stops
 * honestly) or on OOM (*oom set, status set). */
static const char *csproj_pkgref(oc_manifest *m, oc_arena *a, oc_status *st, const char *p,
                                 const char *gt, int *oom) {
    int self_closing = gt > p && gt[-1] == '/';
    const char *block_end;
    if (self_closing) {
        block_end = gt + 1;
    } else {
        const char *closep = strstr(gt, "</PackageReference>");
        if (!closep)
            return NULL; /* unterminated: the rest is unread, honest */
        block_end = closep + strlen("</PackageReference>");
    }
    char *inc = xml_attr(a, p, "Include");
    char *ver = xml_attr(a, p, "Version");
    if (!ver && !self_closing) {
        const char *v_end = NULL;
        const char *v = xml_block(gt, "Version", &v_end);
        if (v && v_end && v < v_end)
            ver = xml_text_span(a, v, "</Version>");
    }
    if (inc && inc[0]) {
        int pinned = csproj_exact_pin(ver);
        if (!dep_push(m, a, inc, pinned ? ver : NULL, 1, pinned && ver != NULL)) {
            oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
            *oom = 1;
            return NULL;
        }
    }
    return block_end;
}

static oc_code load_csproj(oc_manifest *m, const char *path, const char *data,
                           const char *const *files, size_t n_files, oc_arena *a, oc_status *st) {
    m->kind = OC_MANIFEST_CSPROJ;
    m->eco = OC_ECO_NUGET;
    (void)path;
    char *buf = xml_strip_comments(a, data);
    if (!buf) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory storing .csproj buffer");
        return OC_ERR_ALLOC;
    }
    csproj_licence_layer(m, a, buf, path, files, n_files);
    /* dependencies: every <PackageReference> block in the WHOLE file
     * (the bounded reader does not track XML scope -- recorded here,
     * the conservative direction); attribute or child-element version */
    const char *p = buf;
    while ((p = strstr(p, "<PackageReference")) != NULL) {
        const char *gt = strchr(p, '>');
        if (!gt)
            break;
        int oom = 0;
        const char *next = csproj_pkgref(m, a, st, p, gt, &oom);
        if (oom)
            return OC_ERR_ALLOC;
        if (!next)
            break;
        p = next;
    }
    return OC_OK;
}

/* ---------------------------------------- gradle (SPRINT-14) ----------- */

/* build.gradle / build.gradle.kts (docs/LANGUAGES.md Java section,
 * SPRINT-14): a BOUNDED reader for dependency coordinates -- NOT a
 * Groovy/Kotlin parser. A dependency is recorded only when the reader
 * finds a dependency-configuration keyword (outside any string/comment)
 * and, within a bounded 512-byte window after it, either an exact
 * `group:artifact:version` literal string (one optional `( )` wrapper;
 * `platform(` between keyword and literal skips the literal -- a BOM
 * node is not a versioned dependency) or the complete map form
 * (group/name/version labels in order, all three quoted). Dynamic/
 * non-exact triplet-shaped versions record as UNPINNED (warn per the
 * standing rule); anything else records nothing -- never guessed.
 * OC010 skips this manifest (gradle carries no licence field). */

static const char *const GRADLE_CONFIGS[] = {
    "api",
    "implementation",
    "compileOnly",
    "runtimeOnly",
    "testImplementation",
    "testCompileOnly",
    "testRuntimeOnly",
    "annotationProcessor",
    "compile",
    "runtime",
    NULL,
};

/* Maven standing rule (SPRINT-12 wording, applied to the gradle tier):
 * an exact literal version only -- LATEST/RELEASE and -SNAPSHOT are NOT
 * pins (the csproj charset, narrowed by the Maven reserved words). */
/* (SPRINT-26) the honest gradle token character set: letters, digits,
 * dot, dash, underscore (the pin and the coordinate segments share
 * it). */
static int gradle_token_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
           c == '-' || c == '_';
}

static int gradle_exact_pin(const char *v) {
    if (!v || !v[0])
        return 0;
    if (strcmp(v, "LATEST") == 0 || strcmp(v, "RELEASE") == 0)
        return 0;
    size_t l = strlen(v);
    if (l >= 9 && strcmp(v + l - 9, "-SNAPSHOT") == 0)
        return 0;
    for (size_t i = 0; v[i]; i++) {
        if (!gradle_token_char(v[i]))
            return 0;
    }
    return 1;
}

/* group:artifact:version -- exactly two ':' separators, every segment
 * non-empty; characters from the honest coordinate set. Dynamic shapes
 * ("1.+", "[1.0,)", "${v}") fail and fall to the unpinned path when the
 * plain two-colon shape still holds. */
static int gradle_exact_coordinate(const char *s) {
    if (!s || !s[0])
        return 0;
    int colons = 0;
    size_t seg_start = 0;
    for (size_t i = 0; s[i]; i++) {
        char c = s[i];
        if (c == ':') {
            if (i == seg_start)
                return 0; /* empty segment */
            colons++;
            if (colons > 2)
                return 0;
            seg_start = i + 1;
        } else if (!gradle_token_char(c)) {
            return 0;
        }
    }
    if (strlen(s) == seg_start)
        return 0; /* empty last segment */
    return colons == 2;
}

/* any two-colon shape with non-empty segments (the unpinned fallback's
 * precondition) */
static int gradle_triplet_shape(const char *s) {
    if (!s || !s[0])
        return 0;
    int colons = 0;
    size_t seg_start = 0;
    for (size_t i = 0; s[i]; i++) {
        if (s[i] == ':') {
            if (i == seg_start)
                return 0;
            colons++;
            if (colons > 2)
                return 0;
            seg_start = i + 1;
        }
    }
    return colons == 2 && strlen(s) > seg_start;
}

/* (SPRINT-26) skip whitespace inside a labeled-value window. */
static const char *gradle_skip_ws(const char *q, const char *to) {
    while (q < to && (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r'))
        q++;
    return q;
}

/* (SPRINT-26) the quoted payload at v (the quote character is already
 * verified); NULL when unterminated or OOM -- both abort the labeled
 * scan. */
static const char *gradle_quoted(oc_arena *a, const char *v, const char *to, char **out) {
    char qc = *v++;
    const char *e = memchr(v, qc, (size_t)(to - v));
    if (!e)
        return NULL;
    size_t sl = (size_t)(e - v);
    char *s = (char *)oc_arena_alloc(a, sl + 1);
    if (!s)
        return NULL;
    memcpy(s, v, sl);
    s[sl] = '\0';
    *out = s;
    return e + 1;
}

/* one label (`group`/`name`/`version`) followed by ':' and a quoted
 * string inside the window; returns the cursor after the closing quote,
 * or NULL. The label must end at a non-identifier boundary. (SPRINT-26:
 * the scan itself, whitespace/quote mechanics split out.) */
static const char *gradle_labeled_value(const char *from, const char *to, const char *label,
                                        char **out, oc_arena *a) {
    size_t ll = strlen(label);
    for (const char *p = from; p + ll <= to; p++) {
        if (memcmp(p, label, ll) != 0)
            continue;
        char prev = p > from ? p[-1] : ' ';
        if ((prev >= 'a' && prev <= 'z') || (prev >= 'A' && prev <= 'Z') || prev == '_')
            continue;
        const char *q = gradle_skip_ws(p + ll, to);
        if (q >= to || *q != ':')
            continue;
        const char *v = gradle_skip_ws(q + 1, to);
        if (v >= to || (*v != '\'' && *v != '"'))
            continue;
        return gradle_quoted(a, v, to, out);
    }
    return NULL;
}

/* (SPRINT-26) the keyword-boundary character class (letters, digits,
 * underscore, dot): a configuration keyword must not sit inside a
 * longer identifier. */
static int gradle_ident_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '.';
}

/* (SPRINT-26) the identifier boundary guards for one keyword match. */
static int gradle_boundary_ok(const char *data, size_t len, size_t i, size_t kl) {
    char prev = i > 0 ? data[i - 1] : ' ';
    if (gradle_ident_char(prev))
        return 0;
    char next = i + kl < len ? data[i + kl] : ' ';
    if (gradle_ident_char(next))
        return 0;
    return 1;
}

/* (SPRINT-26) the configuration keyword starting at i, if one matches
 * with clean identifier boundaries. Longer configurations sort FIRST
 * in GRADLE_CONFIGS, so `compileOnly`/`runtimeOnly` win over the
 * deprecated `compile`/`runtime` shorthands at the same position.
 * Returns the keyword length, or 0. */
static size_t gradle_config_at(const char *data, size_t len, size_t i) {
    for (size_t k = 0; GRADLE_CONFIGS[k]; k++) {
        size_t kl = strlen(GRADLE_CONFIGS[k]);
        if (i + kl > len || memcmp(data + i, GRADLE_CONFIGS[k], kl) != 0)
            continue;
        if (gradle_boundary_ok(data, len, i, kl))
            return kl;
    }
    return 0;
}

/* (SPRINT-26) the line-comment arm: consume through the newline (the
 * caller's step moves past it). */
static size_t gradle_line_comment(const char *data, size_t len, size_t i) {
    while (i < len && data[i] != '\n')
        i++;
    return i;
}

/* (SPRINT-26) the block-comment arm: consume through the closing
 * star-slash; an unterminated comment ends the scan (returns len). */
static size_t gradle_block_comment(const char *data, size_t len, size_t i) {
    const char *e = strstr(data + i + 2, "*/");
    if (!e)
        return len;
    return (size_t)(e - data) + 1;
}

/* (SPRINT-26) one scanner step: skip string-literal bodies (with
 * escapes), line comments and block comments. Returns the index the
 * scan resumes from, or i unchanged when the character is plain code
 * the keyword matcher must see. The int pointed to by in_str and the
 * char pointed to by quote carry the string
 * state. An unterminated block comment ends the scan (index len). */
static size_t gradle_skip(const char *data, size_t len, size_t i, int *in_str, char *quote) {
    char c = data[i];
    if (*in_str) {
        if (c == '\\' && i + 1 < len)
            return i + 2; /* the escaped char is consumed, never examined */
        if (c == *quote)
            *in_str = 0;
        return i + 1;
    }
    if (c == '\'' || c == '"') {
        *in_str = 1;
        *quote = c;
        return i + 1;
    }
    if (c == '/' && i + 1 < len && data[i + 1] == '/')
        return gradle_line_comment(data, len, i);
    if (c == '/' && i + 1 < len && data[i + 1] == '*')
        return gradle_block_comment(data, len, i);
    return i;
}

/* (SPRINT-26) the bounded statement window: up to 512 bytes after the
 * keyword, cut at the first unquoted closing brace OR unquoted newline
 * -- the statement-line cut. The fallback reader never reaches into a
 * later statement, so an unmatched keyword can never steal a
 * dependency from a following line. */
static const char *gradle_window_end(const char *w, const char *wmax) {
    const char *wend = w;
    int win_str = 0;
    char win_quote = 0;
    while (wend < wmax) {
        char wc = *wend;
        if (win_str) {
            if (wc == '\\' && wend + 1 < wmax) {
                wend++;
            } else if (wc == win_quote) {
                win_str = 0;
            }
        } else if (wc == '\'' || wc == '"') {
            win_str = 1;
            win_quote = wc;
        } else if (wc == '}' || wc == '\n') {
            break;
        }
        wend++;
    }
    return wend;
}

/* (SPRINT-26) the first quote character in the window; NULL when the
 * window has no string literal (*qc carries the quote char). */
static const char *gradle_first_quote(const char *w, const char *wend, char *qc) {
    for (const char *s = w; s < wend; s++) {
        if (*s == '\'' || *s == '"') {
            *qc = *s;
            return s + 1;
        }
    }
    return NULL;
}

/* (SPRINT-26) platform(...) between keyword and literal: a BOM node is
 * not a versioned dependency -- skipped honestly. */
static int gradle_is_platform(const char *w, const char *q1) {
    for (const char *s = w; s + 9 <= q1; s++) {
        if (memcmp(s, "platform(", 9) == 0)
            return 1;
    }
    return 0;
}

/* (SPRINT-26) the string-literal form "g:a:v": the exact-pin check
 * runs on the FULL triplet BEFORE the name/version cut; the coordinate
 * is the group:artifact prefix. Returns 1 matched (*resume = the index
 * after the literal), 0 no match, -1 OOM (status set, load fails). */
static int gradle_literal_form(oc_manifest *m, oc_arena *a, oc_status *st, const char *data,
                               const char *w, const char *q1, char qc1, const char *wend,
                               size_t *resume) {
    const char *qe1 = memchr(q1, qc1, (size_t)(wend - q1));
    if (!qe1)
        return 0;
    if (gradle_is_platform(w, q1))
        return 0;
    size_t sl = (size_t)(qe1 - q1);
    char *lit = (char *)oc_arena_alloc(a, sl + 1);
    if (!lit) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory storing gradle literal");
        return -1;
    }
    memcpy(lit, q1, sl);
    lit[sl] = '\0';
    if (!gradle_triplet_shape(lit))
        return 0;
    char *c1 = strchr(lit, ':');
    char *c2 = strchr(c1 + 1, ':');
    int pinned = gradle_exact_coordinate(lit) && gradle_exact_pin(c2 + 1);
    *c2 = '\0'; /* name = group:artifact */
    if (!dep_push(m, a, lit, pinned ? c2 + 1 : NULL, 1, pinned)) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
        return -1;
    }
    *resume = (size_t)(qe1 - data);
    return 1;
}

/* (SPRINT-26) the map form: group/name/version labels, in order; the
 * coordinate is group:name with the version separate. Returns 1
 * matched (*resume = the index after the map form), 0 no match, -1 OOM
 * (status set, load fails). */
static int gradle_map_form(oc_manifest *m, oc_arena *a, oc_status *st, const char *data,
                           const char *w, const char *wend, size_t *resume) {
    char *gv = NULL, *nv = NULL, *vv = NULL;
    const char *after = gradle_labeled_value(w, wend, "group", &gv, a);
    if (after)
        after = gradle_labeled_value(after, wend, "name", &nv, a);
    if (after)
        after = gradle_labeled_value(after, wend, "version", &vv, a);
    if (!(gv && nv && vv && gv[0] && nv[0]))
        return 0;
    char *nm = oc_arena_sprintf(a, "%s:%s", gv, nv);
    if (!nm) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
        return -1;
    }
    int pinned = gradle_exact_pin(vv);
    if (!dep_push(m, a, nm, pinned ? vv : NULL, 1, pinned)) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
        return -1;
    }
    if (after)
        *resume = (size_t)(after - data) - 1;
    return 1;
}

static oc_code load_gradle(oc_manifest *m, const char *path, const char *data, oc_arena *a,
                           oc_status *st) {
    m->kind = OC_MANIFEST_GRADLE;
    m->eco = OC_ECO_MAVEN;
    (void)path;
    size_t len = strlen(data);
    int in_str = 0;
    char quote = 0;
    for (size_t i = 0; i < len;) {
        size_t next = gradle_skip(data, len, i, &in_str, &quote);
        if (next != i) {
            i = next;
            continue;
        }
        size_t kl = gradle_config_at(data, len, i);
        if (kl == 0) {
            i++;
            continue;
        }
        const char *w = data + i + kl;
        const char *wmax = data + (i + kl + 512 < len ? i + kl + 512 : len);
        const char *wend = gradle_window_end(w, wmax);
        char qc1 = 0;
        const char *q1 = gradle_first_quote(w, wend, &qc1);
        size_t resume = 0;
        int matched = 0;
        if (q1)
            matched = gradle_literal_form(m, a, st, data, w, q1, qc1, wend, &resume);
        if (matched == 0)
            matched = gradle_map_form(m, a, st, data, w, wend, &resume);
        if (matched < 0)
            return OC_ERR_ALLOC;
        if (matched) {
            i = resume;
            if (i < (size_t)(w - data))
                i = (size_t)(w - data) - 1; /* never re-scan this keyword */
        }
        i++;
    }
    return OC_OK;
}

/* -------------------------------- legacy NuGet manifests (SPRINT-14) --- */

/* packages.config: the legacy NuGet manifest. A
 * `<package id="X" version="1.2.3" ... />` element records an `X` pin
 * when the version is an exact literal (the csproj charset rule);
 * anything else records the dependency UNPINNED (warn per the standing
 * rule). OC010 skips this manifest (no licence field). */
/* (SPRINT-26) one <package .../> element of packages.config: the id
 * records a pin when the version is an exact literal (the csproj
 * charset rule), unpinned otherwise. Attribute lookup is bounded to
 * THIS tag's text: an id-less tag must never steal a later tag's
 * id="..." (xml_attr searches forward from its argument). Returns 1
 * ok, -1 OOM (status set). */
static int pkgs_config_entry(oc_manifest *m, oc_arena *a, oc_status *st, const char *tag) {
    char *id = xml_attr(a, tag, "id");
    char *ver = xml_attr(a, tag, "version");
    if (!id || !id[0])
        return 1;
    int pinned = ver && csproj_exact_pin(ver);
    if (dep_push(m, a, id, pinned ? ver : NULL, 1, pinned))
        return 1;
    oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
    return -1;
}

static oc_code load_pkgs_config(oc_manifest *m, const char *path, const char *data, oc_arena *a,
                                oc_status *st) {
    m->kind = OC_MANIFEST_PKGS_CONFIG;
    m->eco = OC_ECO_NUGET;
    (void)path;
    char *buf = xml_strip_comments(a, data);
    if (!buf) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory storing packages.config buffer");
        return OC_ERR_ALLOC;
    }
    const char *p = buf;
    while ((p = strstr(p, "<package")) != NULL) {
        /* the <packages> wrapper is not a dependency tag (the next char
         * must not be an identifier character) */
        char na = p[8];
        if ((na >= 'a' && na <= 'z') || (na >= 'A' && na <= 'Z') || (na >= '0' && na <= '9') ||
            na == '_' || na == ':') {
            p += 8;
            continue;
        }
        const char *gt = strchr(p, '>');
        if (!gt)
            break; /* unterminated tag: the rest is unread, honest */
        char tag[4096];
        size_t tl = (size_t)(gt - p);
        if (tl >= sizeof(tag)) {
            p = gt + 1;
            continue; /* pathological tag: unread, honest */
        }
        memcpy(tag, p, tl);
        tag[tl] = '\0';
        if (pkgs_config_entry(m, a, st, tag) < 0)
            return OC_ERR_ALLOC;
        p = gt + 1;
    }
    return OC_OK;
}

/* packages.lock.json: the NuGet lockfile. A `dependencies.<name>` entry
 * whose `resolved` field is an exact literal records the RESOLVED pin
 * (the `requested` range is NEVER substituted -- never guessed); both
 * `type: "Direct"` and `type: "Transitive"` entries are read (transitive
 * pins are real build inputs -- the go.mod `// indirect` precedent).
 * OC010 skips this manifest (no licence field). */
static oc_code load_pkgs_lock(oc_manifest *m, const char *path, const char *data, size_t len,
                              oc_arena *a, oc_status *st) {
    m->kind = OC_MANIFEST_PKGS_LOCK;
    m->eco = OC_ECO_NUGET;
    (void)path;
    oc_json *root = oc_json_parse(a, data, len, st);
    if (!root || root->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE, MSG_MANIFEST_S_JSON_OBJECT, path);
        return OC_ERR_USAGE;
    }
    const oc_json *deps = oc_json_get(root, "dependencies");
    if (!deps || deps->type != OC_JSON_OBJ)
        return OC_OK; /* nothing recorded (honest) */
    for (size_t i = 0; i < deps->n_fields; i++) {
        const char *name = deps->keys[i];
        const oc_json *e = deps->vals[i];
        if (!name || !name[0] || !e || e->type != OC_JSON_OBJ)
            continue;
        const char *resolved = oc_json_as_str(oc_json_get(e, "resolved"), "");
        int pinned = resolved[0] && csproj_exact_pin(resolved);
        if (!dep_push(m, a, name, pinned ? resolved : NULL, 1, pinned))
            return OC_ERR_ALLOC;
    }
    return OC_OK;
}

/* ------------------------------------------------- Cargo (SPRINT-15) --- */

/* Cargo requirement strings are honestly matchable only in the EXACT
 * form: `=x.y.z...` (the leading `=` is Cargo's own exact operator; the
 * rest is a clean version -- alnum/dot/dash/plus). Caret/tilde/star/
 * comparison/range forms can name many versions: NOT pins (unpinned =
 * warn, never guessed). `*out` receives the version without the `=`. */
static int cargo_exact_pin(const char *req, const char **out) {
    if (!req || req[0] != '=')
        return 0;
    const char *v = req + 1;
    if (!v[0])
        return 0;
    for (const char *q = v; *q; q++) {
        char c = *q;
        int ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 c == '.' || c == '-' || c == '+';
        if (!ok)
            return 0;
    }
    *out = v;
    return 1;
}

/* Strips a `#` comment from one line, respecting double-quoted strings
 * (a # inside a requirement value is data, not a comment). */
static void cargo_strip_comment(char *s, size_t *len) {
    int in_str = 0;
    for (size_t i = 0; i < *len; i++) {
        if (s[i] == '"')
            in_str = !in_str;
        else if (s[i] == '#' && !in_str) {
            *len = i;
            s[i] = '\0';
            return;
        }
    }
}

/* Copies one double-quoted string's payload out of `from`. Returns an
 * arena copy or NULL when the line carries no quoted string. */
static char *cargo_quoted(oc_arena *a, const char *from) {
    const char *q1 = strchr(from, '"');
    if (!q1)
        return NULL;
    const char *q2 = strchr(q1 + 1, '"');
    if (!q2 || q2 == q1 + 1)
        return NULL;
    return oc_arena_strndup(a, q1 + 1, (size_t)(q2 - q1 - 1));
}

/* TRUE when the inline table `{ ... }` on this line declares
 * `workspace = true` (inheritance from [workspace.dependencies]). */
static int cargo_is_workspace_inherit(const char *line) {
    const char *brace = strchr(line, '{');
    if (!brace)
        return 0;
    const char *w = strstr(brace, "workspace");
    if (!w)
        return 0;
    w += strlen("workspace");
    while (*w == ' ' || *w == '\t')
        w++;
    return w[0] == '=' && w[1] != '\0' && w[1] != '"';
}

/* TRUE when the inline table declares `path = ...` (an in-repo link:
 * not an external dependency, not OC009 material -- the ProjectReference
 * precedent). */
static int cargo_is_path_dep(const char *line) {
    const char *brace = strchr(line, '{');
    if (!brace)
        return 0;
    const char *w = strstr(brace, "path");
    if (!w)
        return 0;
    w += strlen("path");
    while (*w == ' ' || *w == '\t')
        w++;
    return w[0] == '=';
}

/* Is `table` (the current [section] header text) one of the dependency
 * tables the reader consumes? [dependencies], [dev-dependencies],
 * [build-dependencies], [workspace.dependencies], and the
 * [target.'cfg(...)'.dependencies] forms (dev/build variants included).
 * docs/LANGUAGES.md Rust section 6. */
static int cargo_is_dep_table(const char *table) {
    static const char *const SUFFIXES[] = {"dependencies", "dev-dependencies",
                                           "build-dependencies"};
    static const char *const EXACT[] = {"dependencies", "dev-dependencies", "build-dependencies",
                                        "workspace.dependencies"};
    for (size_t i = 0; i < sizeof(EXACT) / sizeof(EXACT[0]); i++)
        if (strcmp(table, EXACT[i]) == 0)
            return 1;
    /* [target.'cfg(...)'.X] / [target.<triple>.X] -- the leaf segment
     * after the last dot decides */
    const char *dot = strrchr(table, '.');
    if (dot && strncmp(table, "target.", 7) == 0) {
        for (size_t i = 0; i < sizeof(SUFFIXES) / sizeof(SUFFIXES[0]); i++)
            if (strcmp(dot + 1, SUFFIXES[i]) == 0)
                return 1;
    }
    return 0;
}

/* Pass 1 over the buffer: collect [workspace.dependencies] entries
 * (name -> version + pinned) for the workspace-inheritance resolution.
 * At most 64 entries (bounded, pack-data scale). */
typedef struct {
    char *name[64];
    char *version[64];
    int pinned[64];
    size_t n;
} cargo_ws_table;

/* (SPRINT-26) one [workspace.dependencies] entry line: the key is
 * trimmed of trailing blanks, the value's exact-pin decides what is
 * stored (pinned stores the version, otherwise the whole
 * requirement). */
static void cargo_ws_entry(oc_arena *a, cargo_ws_table *ws, const char *s, const char *eq) {
    char *req = cargo_quoted(a, eq);
    if (!req)
        return;
    const char *ver;
    ws->name[ws->n] = oc_arena_strndup(a, s, (size_t)(eq - s));
    /* trim the key's trailing spaces */
    char *k = ws->name[ws->n];
    size_t kl = strlen(k);
    while (kl > 0 && (k[kl - 1] == ' ' || k[kl - 1] == '\t'))
        k[--kl] = '\0';
    ws->pinned[ws->n] = cargo_exact_pin(req, &ver);
    ws->version[ws->n] = ws->pinned[ws->n] ? oc_arena_strdup(a, ver) : oc_arena_strdup(a, req);
    ws->n++;
}

/* (SPRINT-26) one workspace-scan line: the [workspace.dependencies]
 * header tracks the section, an entry line stores its key/value. */
static void cargo_ws_line(oc_arena *a, cargo_ws_table *ws, const char *s, int *in_ws) {
    if (s[0] == '[') {
        *in_ws = strncmp(s, "[workspace.dependencies]", 24) == 0;
        return;
    }
    if (*in_ws && s[0] != '\0') {
        const char *eq = strchr(s, '=');
        if (eq)
            cargo_ws_entry(a, ws, s, eq);
    }
}

static void cargo_scan_workspace(oc_arena *a, const char *data, cargo_ws_table *ws) {
    memset(ws, 0, sizeof(*ws));
    char linebuf[1024];
    const char *p = data;
    int in_ws = 0;
    while (p && *p && ws->n < 64) {
        const char *eol = strchr(p, '\n');
        size_t ll = eol ? (size_t)(eol - p) : strlen(p);
        if (ll > 0 && p[ll - 1] == '\r')
            ll--;
        if (ll >= sizeof(linebuf)) {
            p = eol ? eol + 1 : NULL;
            continue;
        }
        memcpy(linebuf, p, ll);
        linebuf[ll] = '\0';
        size_t bl = ll;
        cargo_strip_comment(linebuf, &bl);
        linebuf[bl] = '\0';
        const char *s = linebuf;
        while (*s == ' ' || *s == '\t')
            s++;
        cargo_ws_line(a, ws, s, &in_ws);
        p = eol ? eol + 1 : NULL;
    }
}

static const char *cargo_ws_lookup(const cargo_ws_table *ws, const char *name, size_t nl,
                                   int *pinned) {
    for (size_t i = 0; i < ws->n; i++) {
        if (strlen(ws->name[i]) == nl && memcmp(ws->name[i], name, nl) == 0) {
            *pinned = ws->pinned[i];
            return ws->version[i];
        }
    }
    return NULL;
}

/* Cargo.toml (SPRINT-15, docs/LANGUAGES.md Rust section 6). Line-scanned
 * bounded reader (the requirements.txt/pyproject discipline): the
 * dependency tables [dependencies] / [dev-dependencies] /
 * [build-dependencies] / [target.'cfg(...)'.dependencies] and
 * [workspace.dependencies] are all read (dev/build/transitive pins are
 * real build inputs). A requirement is a PIN iff it is the exact form
 * `=x.y.z`; everything else records unpinned (OC009 warns -- Cargo's own
 * semantics, never guessed). `{ path = ... }` entries are in-repo links:
 * nothing recorded. `{ workspace = true }` entries inherit the same
 * manifest's [workspace.dependencies] entry by name (version and
 * pin-ness verbatim); an entry the workspace table does not name records
 * NOTHING (the version is unknowable from this file alone). `{ git = ...
 * }` without a version is an unpinned dependency. OC010 licence,
 * honestly layered: [package] license = "..." first; else license-file =
 * "..." naming a licence file that exists among the DISCOVERED files
 * directly inside the project root; else the Go-convention project-root
 * licence-FILE detection (LICENSE, LICENCE, COPYING, NOTICE;
 * case-insensitive basename); none -> NULL (the warn). */
/* (SPRINT-26) copy the next line (trailing \r stripped) into buf and
 * NUL-terminate it; advances *pp past the line (NULL at end of input);
 * *lineno counts. Returns buf. */
static const char *supply_line(char *buf, const char **pp, size_t *lineno) {
    const char *p = *pp;
    const char *eol = strchr(p, '\n');
    size_t ll = eol ? (size_t)(eol - p) : strlen(p);
    if (ll > 0 && p[ll - 1] == '\r')
        ll--;
    (*lineno)++;
    memcpy(buf, p, ll);
    buf[ll] = '\0';
    *pp = eol ? eol + 1 : NULL;
    return buf;
}

/* (SPRINT-26) the Cargo.toml/Cargo.lock line reader on supply_line: the
 * comment strip, then leading blanks skipped. Returns the token start. */
static const char *cargo_line(char *buf, const char **pp, size_t *lineno) {
    const char *s = supply_line(buf, pp, lineno);
    size_t ll = strlen(buf);
    cargo_strip_comment(buf, &ll);
    buf[ll] = '\0';
    while (*s == ' ' || *s == '\t')
        s++;
    return s;
}

/* (SPRINT-26) the key length of a `key = value` line: the run before
 * '=' with trailing blanks trimmed. */
static size_t cargo_key_len(const char *s, const char *eq) {
    size_t kl = (size_t)(eq - s);
    while (kl > 0 && (s[kl - 1] == ' ' || s[kl - 1] == '\t'))
        kl--;
    return kl;
}

/* (SPRINT-26) a [table] header: remember the table name and whether it
 * is the [package] table. */
static void cargo_table_header(char *table, size_t cap, const char *s, int *in_package) {
    const char *close = strrchr(s, ']');
    if (!close || (size_t)(close - s) >= cap)
        return;
    char cand[256];
    size_t cl = (size_t)(close - s - 1);
    memcpy(cand, s + 1, cl);
    cand[cl] = '\0';
    snprintf(table, cap, "%s", cand);
    *in_package = strcmp(table, "package") == 0;
}

/* (SPRINT-26) the [package] table keys: license = "..." and
 * license-file = "..." (first one wins). */
static void cargo_package_key(char **license, char **license_file, oc_arena *a, const char *s,
                              size_t kl, const char *eq) {
    if (kl == 7 && memcmp(s, "license", 7) == 0 && !*license)
        *license = cargo_quoted(a, eq);
    else if (kl == 12 && memcmp(s, "license-file", 12) == 0 && !*license_file)
        *license_file = cargo_quoted(a, eq);
}

/* (SPRINT-26) the shared pinned push: cargo_exact_pin decides the
 * version. Returns 1 ok, -1 OOM (status set). */
static int cargo_push_pinned(oc_manifest *m, oc_arena *a, oc_status *st, const char *name,
                             const char *req, size_t lineno) {
    const char *ver;
    int pinned = cargo_exact_pin(req, &ver);
    if (!dep_push(m, a, name, pinned ? ver : NULL, lineno, pinned)) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
        return -1;
    }
    return 1;
}

/* (SPRINT-26) the `{ workspace = true }` inherit arm: the version and
 * pin-ness come from the same manifest's [workspace.dependencies]
 * entry by name; an entry the workspace table does not name records
 * NOTHING (never guessed). Returns 1 handled, 0 not an inherit entry,
 * -1 OOM (status set). */
static int cargo_dep_inherit(oc_manifest *m, oc_arena *a, oc_status *st, const cargo_ws_table *ws,
                             const char *name, const char *eq, size_t lineno) {
    if (!cargo_is_workspace_inherit(eq))
        return 0;
    int wpinned = 0;
    const char *wver = cargo_ws_lookup(ws, name, strlen(name), &wpinned);
    if (wver && !dep_push(m, a, name, wpinned ? wver : NULL, lineno, wpinned)) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
        return -1;
    }
    return 1;
}

/* (SPRINT-26) the inline-table arm of a dependency entry: `version =
 * "..."` inside the braces is the requirement; `{ git = ... }` without
 * a version is an unpinned dependency; anything else records NOTHING
 * (never guessed). Returns 1 ok, -1 OOM (status set). */
static int cargo_dep_inline(oc_manifest *m, oc_arena *a, oc_status *st, const char *name,
                            const char *eq, size_t lineno) {
    const char *brace = strchr(eq, '{');
    const char *close = brace ? strchr(brace, '}') : NULL;
    if (!brace || !close)
        return 1;
    const char *vw = strstr(brace, "version");
    if (vw && vw < close) {
        char *req = cargo_quoted(a, vw);
        if (!req)
            return 1; /* unrepresentable version: records nothing */
        return cargo_push_pinned(m, a, st, name, req, lineno);
    }
    const char *gw = strstr(brace, "git");
    if (gw && gw < close) {
        if (!dep_push(m, a, name, NULL, lineno, 0)) {
            oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
            return -1;
        }
    }
    return 1;
}

/* (SPRINT-26) one dependency-table entry: the requirement string is the
 * quoted form, or an inline table's version field. Returns 1 ok, -1
 * OOM (status set). */
static int cargo_dep_entry(oc_manifest *m, oc_arena *a, oc_status *st, const char *name,
                           const char *eq, size_t lineno) {
    char *req = cargo_quoted(a, eq);
    if (req)
        return cargo_push_pinned(m, a, st, name, req, lineno);
    /* inline table without a plain requirement: look for a version =
     * "..." field inside the braces */
    return cargo_dep_inline(m, a, st, name, eq, lineno);
}

/* (SPRINT-26) one dependency-table entry line: the workspace-inherit
 * arm, the in-repo path arm (not OC009 material), then the plain /
 * inline requirement. Returns 1 ok, -1 OOM (status set). */
static int cargo_dep_line(oc_manifest *m, oc_arena *a, oc_status *st, const cargo_ws_table *ws,
                          const char *s, size_t kl, const char *eq, size_t lineno) {
    char name[256];
    if (kl == 0 || kl >= sizeof(name))
        return 1;
    memcpy(name, s, kl);
    name[kl] = '\0';
    int inh = cargo_dep_inherit(m, a, st, ws, name, eq, lineno);
    if (inh)
        return inh;
    if (cargo_is_path_dep(eq))
        return 1; /* in-repo link: not OC009 material */
    return cargo_dep_entry(m, a, st, name, eq, lineno);
}

/* (SPRINT-26) the OC010 licence layering tail (steps 1-3): the
 * manifest's own license = "..." first; else license-file = "..." naming
 * a licence file that exists among the DISCOVERED files directly inside
 * the project root; else the Go-convention project-root licence-FILE
 * detection (LICENSE, LICENCE, COPYING, NOTICE; case-insensitive
 * basename); none -> NULL (the warn). */
static void cargo_license_layer(oc_manifest *m, oc_arena *a, const char *path,
                                const char *const *files, size_t n_files, char *license,
                                char *license_file) {
    if (license && license[0]) {
        m->license = license;
        return;
    }
    if (license_file && license_file[0]) {
        /* step 2: the named file must exist among the DISCOVERED files
         * directly inside the project root */
        char root[1024];
        oc_path_dirname(path, root, sizeof(root));
        size_t rl = strlen(root);
        for (size_t i = 0; i < n_files; i++) {
            if (strncmp(files[i], root, rl) != 0 || files[i][rl] != '/')
                continue;
            const char *rest = files[i] + rl + 1;
            if (strchr(rest, '/') != NULL)
                continue;
            if (strcmp(rest, license_file) == 0) {
                m->license = oc_arena_sprintf(a, "license-file %s", license_file);
                return;
            }
        }
    }
    /* step 3: the project-root licence-FILE convention (Go's) */
    m->license = csproj_root_licence_file(path, files, n_files, a);
}

static oc_code load_cargo_toml(oc_manifest *m, const char *path, const char *data,
                               const char *const *files, size_t n_files, oc_arena *a,
                               oc_status *st) {
    m->kind = OC_MANIFEST_CARGO_TOML;
    m->eco = OC_ECO_CRATES;
    cargo_ws_table ws;
    cargo_scan_workspace(a, data, &ws);
    char *buf = oc_arena_alloc(a, strlen(data) + 1);
    if (!buf) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory storing Cargo.toml line buffer");
        return OC_ERR_ALLOC;
    }
    size_t lineno = 0;
    char table[256] = "";
    int in_package = 0;
    char *license = NULL;
    char *license_file = NULL;
    const char *p = data;
    while (p && *p) {
        const char *s = cargo_line(buf, &p, &lineno);
        if (s[0] == '[') {
            cargo_table_header(table, sizeof(table), s, &in_package);
        } else if (s[0] != '\0' && s[0] != '#') {
            const char *eq = strchr(s, '=');
            if (eq) {
                size_t kl = cargo_key_len(s, eq);
                if (in_package)
                    cargo_package_key(&license, &license_file, a, s, kl, eq);
                else if (cargo_is_dep_table(table) &&
                         cargo_dep_line(m, a, st, &ws, s, kl, eq, lineno) < 0)
                    return OC_ERR_ALLOC;
            }
        }
    }
    cargo_license_layer(m, a, path, files, n_files, license, license_file);
    return OC_OK;
}

/* Cargo.lock (SPRINT-15): the lockfile. Every [[package]] entry that
 * carries a `source` field records the RESOLVED pin (registry and git
 * sources are external build inputs -- the packages.lock.json resolved-
 * pin discipline); entries WITHOUT a `source` are the workspace members
 * themselves and record nothing. The requirement ranges of Cargo.toml
 * are never substituted (never guessed). OC010 skips this manifest (no
 * licence field). Line-scanned: entries carry real line numbers. */
/* (SPRINT-26) flush a completed Cargo.lock [[package]] entry (a
 * resolved pin requires name+version+source; the pinned discipline).
 * Returns 0 flushed-or-incomplete, -1 OOM (status set). */
static int cargo_lock_flush(oc_manifest *m, oc_arena *a, oc_status *st, char *name, char *version,
                            int has_source, size_t name_line) {
    if (!name || !version || !has_source)
        return 0;
    if (dep_push(m, a, name, version, name_line, 1))
        return 0;
    oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
    return -1;
}

/* (SPRINT-26) one [[package]] key line: name (with its line number),
 * version, and the source presence flag. */
static void cargo_lock_key(char **name, char **version, int *has_source, size_t *name_line,
                           oc_arena *a, const char *s, size_t kl, const char *eq, size_t lineno) {
    if (kl == 4 && memcmp(s, "name", 4) == 0) {
        *name = cargo_quoted(a, eq);
        *name_line = lineno;
    } else if (kl == 7 && memcmp(s, "version", 7) == 0) {
        *version = cargo_quoted(a, eq);
    } else if (kl == 6 && memcmp(s, "source", 6) == 0) {
        *has_source = cargo_quoted(a, eq) != NULL;
    }
}

static oc_code load_cargo_lock(oc_manifest *m, const char *path, const char *data, oc_arena *a,
                               oc_status *st) {
    m->kind = OC_MANIFEST_CARGO_LOCK;
    m->eco = OC_ECO_CRATES;
    (void)path;
    char *buf = oc_arena_alloc(a, strlen(data) + 1);
    if (!buf) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory storing Cargo.lock line buffer");
        return OC_ERR_ALLOC;
    }
    size_t lineno = 0;
    int in_pkg = 0;
    char *name = NULL;
    char *version = NULL;
    int has_source = 0;
    size_t name_line = 0;
    oc_code rc = OC_OK;
    const char *p = data;
    while (p && *p) {
        const char *s = cargo_line(buf, &p, &lineno);
        if (s[0] == '[') {
            /* flush the previous package on block change */
            if (in_pkg && rc == OC_OK &&
                cargo_lock_flush(m, a, st, name, version, has_source, name_line) < 0)
                rc = OC_ERR_ALLOC;
            name = NULL;
            version = NULL;
            has_source = 0;
            name_line = 0;
            in_pkg = strncmp(s, "[[package]]", 11) == 0;
        } else if (in_pkg && s[0] != '\0') {
            const char *eq = strchr(s, '=');
            if (eq)
                cargo_lock_key(&name, &version, &has_source, &name_line, a, s, cargo_key_len(s, eq),
                               eq, lineno);
        }
    }
    if (rc == OC_OK && cargo_lock_flush(m, a, st, name, version, has_source, name_line) < 0)
        rc = OC_ERR_ALLOC;
    if (rc == OC_ERR_ALLOC) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
        return OC_ERR_ALLOC;
    }
    return OC_OK;
}

/* Gemfile.lock (SPRINT-16, docs/LANGUAGES.md Ruby section 6): the GEM
 * section's specs entries -- `name (version)` at exactly 4-space indent
 * -- are the RESOLVED pins (the Cargo.lock resolved-pin discipline);
 * the 6-space sub-entries under a gem are that gem's own REQUESTED
 * ranges and record NOTHING (every transitively loaded gem's resolved
 * pin appears at the 4-space level anyway); GIT and PATH sections are
 * remote-source/in-repo links, skipped entirely (the Cargo
 * `{ path = ... }` precedent); DEPENDENCIES, PLATFORMS and BUNDLED WITH
 * are not pin material. Bounded line reader, the go.mod discipline. */
/* (SPRINT-26) one GEM section specs entry at 4-space indent: `name
 * (version)` is the resolved pin; an unparseable entry records NOTHING
 * (never guessed). Returns 1 ok, -1 OOM (status set). */
static int gem_specs_entry(oc_manifest *m, oc_arena *a, oc_status *st, const char *s,
                           size_t lineno) {
    const char *open = strchr(s, '(');
    const char *close = open ? strchr(open + 1, ')') : NULL;
    if (!(open && close && close > open + 1 && open > s))
        return 1;
    size_t nl = (size_t)(open - s);
    while (nl > 0 && (s[nl - 1] == ' ' || s[nl - 1] == '\t'))
        nl--;
    if (nl == 0)
        return 1;
    size_t vl = (size_t)(close - open - 1);
    char *name = oc_arena_strndup(a, s, nl);
    char *ver = oc_arena_strndup(a, open + 1, vl);
    if (name && ver && dep_push(m, a, name, ver, lineno, 1))
        return 1;
    oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
    return -1;
}

static oc_code load_gemfile_lock(oc_manifest *m, const char *path, const char *data, oc_arena *a,
                                 oc_status *st) {
    m->kind = OC_MANIFEST_GEMFILE_LOCK;
    m->eco = OC_ECO_RUBYGEMS;
    (void)path;
    char *buf = oc_arena_alloc(a, strlen(data) + 1);
    if (!buf) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory storing Gemfile.lock line buffer");
        return OC_ERR_ALLOC;
    }
    int in_gem_section = 0;
    int in_specs = 0;
    size_t lineno = 0;
    const char *p = data;
    while (p && *p) {
        const char *s0 = supply_line(buf, &p, &lineno);
        char *s = (char *)s0;
        size_t indent = 0;
        while (*s == ' ' || *s == '\t') {
            indent += (*s == '\t') ? 2 : 1;
            s++;
        }
        if (*s == '\0')
            continue;
        if (indent == 0) {
            /* a top-level section header decides what is read */
            in_gem_section = strcmp(s, "GEM") == 0;
            in_specs = 0;
        } else if (in_gem_section) {
            if (indent == 2) {
                in_specs = strcmp(s, "specs:") == 0;
            } else if (in_specs && indent == 4) {
                /* the resolved pin: `name (version)` */
                if (gem_specs_entry(m, a, st, s, lineno) < 0)
                    return OC_ERR_ALLOC;
            }
            /* 6-space entries (a gem's own requested ranges) and any
             * other indent record NOTHING (the contract) */
        }
        /* skipped sections and blank lines: nothing recorded */
    }
    return OC_OK;
}

/* Gemfile (SPRINT-16, docs/LANGUAGES.md Ruby section 6): a bounded
 * single-line reader for `gem "name"[, "spec"]*` calls (comments
 * stripped; the dep name is the first string argument; a `path:` or
 * `:path =>` option marks an in-repo link and records nothing -- the
 * Cargo path-dep precedent). A spec string is a PIN iff it is the bare
 * version form ("1.2.3" -- bundler's own exact-requirement semantics)
 * or the explicit "= x.y.z"; `~>`, `>=`, `>`, `<`, `<=`, `!=` and
 * ranges are NOT pins -- unpinned = warn, never guessed. No spec at all
 * is unpinned. This is NOT a Ruby parser; anything the bounded reader
 * cannot see stays unread (the .gemspec boundary). */
static int gemfile_exact_pin(const char *spec) {
    /* bare version: every char is a digit or a dot, at least one digit,
     * no comparator operator anywhere */
    if (spec[0] == '\0')
        return 0;
    if (spec[0] == '=' && spec[1] == ' ')
        return 1; /* the explicit "= x.y.z" exact form */
    for (const char *q = spec; *q; q++) {
        if (*q == '~' || *q == '>' || *q == '<' || *q == '!')
            return 0; /* a comparator range: bundler semantics, not a pin */
        if (*q != '.' && (*q < '0' || *q > '9'))
            return 0;
    }
    return 1;
}

/* (SPRINT-26) strip a Ruby `#` line comment (a bounded reader never
 * sees strings spanning lines): the reader strips at a `#` that is not
 * inside a quoted region (quotes scanned first, or the comment would
 * misfire inside the quoted name/spec). */
static void gem_strip_comment(char *buf) {
    int in_q = 0;
    char qch = 0;
    for (size_t i = 0; buf[i]; i++) {
        if (!in_q && (buf[i] == '\'' || buf[i] == '"')) {
            in_q = 1;
            qch = buf[i];
        } else if (in_q && buf[i] == qch) {
            in_q = 0;
        } else if (!in_q && buf[i] == '#') {
            buf[i] = '\0';
            break;
        }
    }
}

/* (SPRINT-26) the first quoted string from s (either quote spelling,
 * whichever comes first), or NULL. */
static const char *gem_first_quote(const char *s) {
    const char *q1 = strchr(s, '"');
    const char *q1s = strchr(s, '\'');
    if (q1s && (!q1 || q1s < q1))
        q1 = q1s;
    return q1;
}

/* (SPRINT-26) the spec string of a gem call (the first quoted string
 * after the name); NULL when absent, unterminated or unallocatable
 * (*oom set with status on OOM). */
static char *gem_spec(oc_arena *a, oc_status *st, const char *from, int *oom) {
    const char *sp1 = gem_first_quote(from);
    if (!sp1)
        return NULL;
    char qch3 = *sp1;
    const char *sp2 = strchr(sp1 + 1, qch3);
    if (!(sp2 && sp2 > sp1 + 1))
        return NULL;
    size_t vl = (size_t)(sp2 - sp1 - 1);
    char *spec = oc_arena_strndup(a, sp1 + 1, vl);
    if (!spec) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
        *oom = 1;
    }
    return spec;
}

/* (SPRINT-26) one `gem "name"[, "spec"]*` call: the name is the first
 * string literal; a `path:` option anywhere on the line marks an
 * in-repo link and records nothing (the Cargo { path = ... } precedent:
 * not OC009 material, the code lives in this repo); the FIRST remaining
 * quoted string is the spec, a pin iff gemfile_exact_pin. The explicit
 * "= x.y.z" form records the bare version. Returns 1 ok, -1 OOM
 * (status set). */
static int gem_call_entry(oc_manifest *m, oc_arena *a, oc_status *st, const char *s,
                          size_t lineno) {
    size_t gl = strlen("gem");
    const char *q1 = gem_first_quote(s + gl);
    if (!q1)
        return 1;
    char qch2 = *q1;
    const char *q2 = strchr(q1 + 1, qch2);
    if (!(q2 && q2 > q1 + 1))
        return 1;
    size_t nl = (size_t)(q2 - q1 - 1);
    char *name = oc_arena_strndup(a, q1 + 1, nl);
    if (!name) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
        return -1;
    }
    if (strstr(s, "path:") != NULL || strstr(s, ":path") != NULL)
        return 1;
    int oom = 0;
    char *spec = gem_spec(a, st, q2 + 1, &oom);
    if (oom)
        return -1;
    const char *ver = NULL;
    int pinned = 0;
    if (spec && gemfile_exact_pin(spec)) {
        /* the explicit "= x.y.z" form records the bare version */
        ver = spec[0] == '=' ? spec + 2 : spec;
        pinned = 1;
    }
    if (dep_push(m, a, name, ver, lineno, pinned))
        return 1;
    oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
    return -1;
}

static oc_code load_gemfile(oc_manifest *m, const char *path, const char *data, oc_arena *a,
                            oc_status *st) {
    m->kind = OC_MANIFEST_GEMFILE;
    m->eco = OC_ECO_RUBYGEMS;
    (void)path;
    char *buf = oc_arena_alloc(a, strlen(data) + 1);
    if (!buf) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory storing Gemfile line buffer");
        return OC_ERR_ALLOC;
    }
    size_t lineno = 0;
    const char *p = data;
    while (p && *p) {
        supply_line(buf, &p, &lineno);
        gem_strip_comment(buf);
        char *s = buf;
        while (*s == ' ' || *s == '\t')
            s++;
        size_t gl = strlen("gem");
        int is_gem_call =
            strncmp(s, "gem", gl) == 0 && (s[gl] == ' ' || s[gl] == '\t' || s[gl] == '(');
        if (is_gem_call && gem_call_entry(m, a, st, s, lineno) < 0)
            return OC_ERR_ALLOC;
    }
    return OC_OK;
}

/* The Gemfile/Gemfile.lock licence probe: the manifests carry NO licence
 * field -- the project-root licence-FILE probe (the go.mod discipline;
 * LICENSE, LICENCE, COPYING, NOTICE; case-insensitive basename among the
 * discovered files directly inside the project root). */
static void gem_detect_licence(oc_manifest *m, oc_arena *a, const char *const *files,
                               size_t n_files) {
    gomod_detect_licence(m, a, files, n_files); /* same rule, same bases */
}

/* Platform requirements (php, ext-*, lib-*, php-*, composer, hhvm) name
 * the runtime, not a packagist package: both composer readers record
 * nothing for them (never guessed). */
static int composer_platform_name(const char *name) {
    return strcmp(name, "php") == 0 || strcmp(name, "composer") == 0 || strcmp(name, "hhvm") == 0 ||
           strncmp(name, "ext-", 4) == 0 || strncmp(name, "lib-", 4) == 0 ||
           strncmp(name, "php-", 4) == 0;
}

/* composer.json (SPRINT-19, docs/LANGUAGES.md PHP section 6): the
 * bounded reader takes `require` / `require-dev` string version specs
 * and the `license` field. A composer spec is honestly matchable only
 * when it is an EXACT pin: digits and dots (optionally a leading 'v')
 * -- constraint ranges (^ ~ > < >= <= * x || - and every other operator
 * form) can name many versions and are NOT pins, unpinned = warn, never
 * guessed (composer's own semantics; the npm discipline). The autoload
 * PSR-4/PSR-0 prefixes are RESOLVER CONFIG (not an imports edge) and
 * are read by the resolver directly from the analysis root; `path`
 * repositories are in-repo links, not OC009 material of their own. The
 * licence conventions follow package.json (a non-empty `license`
 * string; composer.lock is the OC009-only lockfile tier). */
/* SPRINT-27 (OC013 php): the PSR-4/PSR-0 prefixes as written (bounded
 * at 16 -- the bounded-reader discipline). The prefixes are the
 * in-repo-namespace exemption's declared facts. */
static void composer_autoload_roots(oc_manifest *m, const oc_json *root) {
    static const char *const SECTIONS[] = {"psr-4", "psr-0"};
    const oc_json *autoload = oc_json_get(root, "autoload");
    if (!autoload || autoload->type != OC_JSON_OBJ)
        return;
    for (size_t s = 0; s < 2 && m->n_autoload_roots < 16; s++) {
        const oc_json *map = oc_json_get(autoload, SECTIONS[s]);
        if (!map || map->type != OC_JSON_OBJ)
            continue;
        for (size_t i = 0; i < map->n_fields && m->n_autoload_roots < 16; i++)
            m->autoload_roots[m->n_autoload_roots++] = map->keys[i];
    }
}

static const char *const COMPOSER_DEP_SECTIONS[] = {"require", "require-dev"};

static oc_code load_composer_json(oc_manifest *m, const char *path, const char *data, size_t len,
                                  oc_arena *a, oc_status *st) {
    m->kind = OC_MANIFEST_COMPOSER_JSON;
    m->eco = OC_ECO_PACKAGIST;
    oc_json *root = oc_json_parse(a, data, len, st);
    if (!root || root->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE, MSG_MANIFEST_S_JSON_OBJECT, path);
        return OC_ERR_USAGE;
    }
    const oc_json *lic = oc_json_get(root, "license");
    if (lic && lic->type == OC_JSON_STR && lic->str[0])
        m->license = lic->str;
    /* SPRINT-27 (OC013): the project's own name, as written. */
    const oc_json *pname = oc_json_get(root, "name");
    if (pname && pname->type == OC_JSON_STR && pname->str[0])
        m->project_name = pname->str;
    composer_autoload_roots(m, root);
    return json_dep_walk(m, a, root, COMPOSER_DEP_SECTIONS, 2, 1, st);
}

/* composer.lock (SPRINT-19): the `packages` + `packages-dev` arrays'
 * `name` + `version` entries are the RESOLVED pins (a lock file is
 * exact by definition -- the Gemfile.lock / Cargo.lock discipline);
 * platform entries in those arrays record nothing. The lockfile tier
 * is OC009-only (no licence field). */
/* (SPRINT-26) one composer.lock package object: the name+version pair
 * is a RESOLVED pin (a lock file is exact by definition); platform
 * entries record nothing. Returns 1 ok, -1 OOM (status set). */
static int composer_lock_pkg(oc_manifest *m, oc_arena *a, oc_status *st, const oc_json *pkg) {
    const oc_json *nm = oc_json_get(pkg, "name");
    const oc_json *ver = oc_json_get(pkg, "version");
    if (!nm || nm->type != OC_JSON_STR || !nm->str[0])
        return 1;
    if (!ver || ver->type != OC_JSON_STR || !ver->str[0])
        return 1;
    if (composer_platform_name(nm->str))
        return 1;
    if (dep_push(m, a, nm->str, ver->str, 1, 1))
        return 1;
    oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_STORING_DEPENDENCY);
    return -1;
}

static oc_code load_composer_lock(oc_manifest *m, const char *path, const char *data, size_t len,
                                  oc_arena *a, oc_status *st) {
    m->kind = OC_MANIFEST_COMPOSER_LOCK;
    m->eco = OC_ECO_PACKAGIST;
    oc_json *root = oc_json_parse(a, data, len, st);
    if (!root || root->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE, MSG_MANIFEST_S_JSON_OBJECT, path);
        return OC_ERR_USAGE;
    }
    static const char *const SECTIONS[] = {"packages", "packages-dev"};
    for (size_t s = 0; s < 2; s++) {
        const oc_json *arr = oc_json_get(root, SECTIONS[s]);
        if (!arr || arr->type != OC_JSON_ARR)
            continue;
        for (size_t i = 0; i < arr->n_items; i++) {
            const oc_json *pkg = arr->items[i];
            if (!pkg || pkg->type != OC_JSON_OBJ)
                continue;
            if (composer_lock_pkg(m, a, st, pkg) < 0)
                return OC_ERR_ALLOC;
        }
    }
    return OC_OK;
}

static oc_manifest_kind manifest_kind_of(const char *path) {
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    for (size_t i = 0; i < OC_MANIFEST_KIND_N_NAMES; i++)
        if (strcmp(base, MANIFEST_KIND_NAMES[i].name) == 0)
            return MANIFEST_KIND_NAMES[i].kind;
    /* any SDK-style project file is a manifest: C# projects are named
     * after the assembly (Foo.csproj), unlike the single-basename
     * manifests above (SPRINT-13, docs/LANGUAGES.md C# section 6) */
    size_t bl = strlen(base);
    if (bl > 7 && strcmp(base + bl - 7, ".csproj") == 0)
        return OC_MANIFEST_CSPROJ;
    if (strcmp(base, "build.gradle.kts") == 0)
        return OC_MANIFEST_GRADLE;
    return (oc_manifest_kind)-1;
}

/* (SPRINT-26) the BUGFIX N-2 skip contract, one helper for both sites:
 * a manifest that cannot be READ/PARSED is a recorded skip when the
 * caller carries a skip vec (oc check), not a whole-scan veto -- named
 * with its reason, never silent. fatal_alloc (the parse site only)
 * keeps out-of-memory fatal: it is not a property of the manifest.
 * With skips == NULL the legacy fail-loud behavior holds. Returns 1
 * skip recorded (the caller continues), 0 not skipped (the caller
 * fails with rc), -1 OOM on the skip push (status set). */
static int manifest_skip_record(oc_manifest_skip_vec *skips, oc_arena *a, oc_status *st,
                                const char *path, oc_code rc, int fatal_alloc, const char *what,
                                const char *fallback) {
    if (fatal_alloc && rc == OC_ERR_ALLOC)
        return 0;
    if (!skips)
        return 0;
    char reason[192];
    snprintf(reason, sizeof(reason), "%s: %.170s", what, st->msg[0] ? st->msg : fallback);
    if (!manifest_skip_push(skips, a, path, reason)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory storing manifest skip");
        return -1;
    }
    return 1;
}

static oc_code manifest_load_rest(oc_manifest *m, const char *path, char *data, size_t len,
                                  const char *const *files, size_t n_files, oc_arena *a,
                                  oc_status *st, oc_manifest_kind k);

/* (SPRINT-26) load one manifest by its kind, dispatch half A (the
 * pre-split switch, verbatim, in two halves to stay under the decision
 * budget; the enum values are disjoint so the split is inert). */
static oc_code manifest_load_one(oc_manifest *m, const char *path, char *data, size_t len,
                                 const char *const *files, size_t n_files, oc_arena *a,
                                 oc_status *st, oc_manifest_kind k) {
    switch (k) {
    case OC_MANIFEST_PACKAGE_JSON:
        return load_package_json(m, path, data, len, a, st);
    case OC_MANIFEST_PYPROJECT:
        return load_pyproject(m, path, data, a, st);
    case OC_MANIFEST_REQUIREMENTS:
        return load_requirements(m, path, data, a, st);
    case OC_MANIFEST_POM:
        return load_pom(m, path, data, a, st);
    case OC_MANIFEST_GOMOD: {
        oc_code rc = load_gomod(m, path, data, a, st);
        if (rc == OC_OK)
            gomod_detect_licence(m, a, files, n_files);
        return rc;
    }
    case OC_MANIFEST_CSPROJ:
        return load_csproj(m, path, data, files, n_files, a, st);
    case OC_MANIFEST_GRADLE:
        return load_gradle(m, path, data, a, st);
    case OC_MANIFEST_PKGS_CONFIG:
        return load_pkgs_config(m, path, data, a, st);
    default:
        return manifest_load_rest(m, path, data, len, files, n_files, a, st, k);
    }
}

/* (SPRINT-26) dispatch half B: the lock/later kinds. */
static oc_code manifest_load_rest(oc_manifest *m, const char *path, char *data, size_t len,
                                  const char *const *files, size_t n_files, oc_arena *a,
                                  oc_status *st, oc_manifest_kind k) {
    switch (k) {
    case OC_MANIFEST_PKGS_LOCK:
        return load_pkgs_lock(m, path, data, len, a, st);
    case OC_MANIFEST_CARGO_TOML:
        return load_cargo_toml(m, path, data, files, n_files, a, st);
    case OC_MANIFEST_CARGO_LOCK:
        return load_cargo_lock(m, path, data, a, st);
    case OC_MANIFEST_GEMFILE: {
        oc_code rc = load_gemfile(m, path, data, a, st);
        if (rc == OC_OK)
            gem_detect_licence(m, a, files, n_files);
        return rc;
    }
    case OC_MANIFEST_GEMFILE_LOCK: {
        oc_code rc = load_gemfile_lock(m, path, data, a, st);
        if (rc == OC_OK)
            gem_detect_licence(m, a, files, n_files);
        return rc;
    }
    case OC_MANIFEST_COMPOSER_JSON:
        return load_composer_json(m, path, data, len, a, st);
    case OC_MANIFEST_COMPOSER_LOCK:
        return load_composer_lock(m, path, data, len, a, st);
    default:
        return OC_OK;
    }
}

/* Loads every recognized manifest among the files (the kind table routes the readers); bad
 * manifests are recorded as skips when the skip vector is given. */
oc_code oc_supply_load_manifests_ex(oc_manifest_vec *out, oc_manifest_skip_vec *skips,
                                    const char *const *files, size_t n_files, oc_arena *a,
                                    oc_status *st) {
    oc_manifests_init(out);
    for (size_t i = 0; i < n_files; i++) {
        oc_manifest_kind k = manifest_kind_of(files[i]);
        if (k == (oc_manifest_kind)-1)
            continue;
        oc_manifest m;
        memset(&m, 0, sizeof(m));
        m.path = oc_arena_strdup(a, files[i]);
        if (!m.path) {
            oc_status_set(st, OC_ERR_ALLOC, "out of memory storing manifest path");
            return OC_ERR_ALLOC;
        }
        char *data = NULL;
        size_t len = 0;
        oc_code rc = oc_read_file(files[i], &data, &len, st);
        if (rc != OC_OK) {
            int sk =
                manifest_skip_record(skips, a, st, files[i], rc, 0, "unreadable", "read error");
            if (sk < 0)
                return OC_ERR_ALLOC;
            if (sk == 0)
                return rc;
            continue;
        }
        rc = manifest_load_one(&m, files[i], data, len, files, n_files, a, st, k);
        free(data);
        if (rc != OC_OK) {
            int sk =
                manifest_skip_record(skips, a, st, files[i], rc, 1, "unparseable", "parse error");
            if (sk < 0)
                return OC_ERR_ALLOC;
            if (sk == 0)
                return rc;
            continue;
        }
        if (!manifest_push(out, m)) {
            oc_status_set(st, OC_ERR_ALLOC, "out of memory storing manifest");
            return OC_ERR_ALLOC;
        }
    }
    return OC_OK;
}

/* The manifest loader without a skip vector (the legacy fail-loud contract). */
oc_code oc_supply_load_manifests(oc_manifest_vec *out, const char *const *files, size_t n_files,
                                 oc_arena *a, oc_status *st) {
    /* Legacy fail-loud contract (BUGFIX N-2 keeps this for direct API
     * users and the existing suite): no skip vec -> any bad manifest
     * fails the load, exactly as before. */
    return oc_supply_load_manifests_ex(out, NULL, files, n_files, a, st);
}

/* ----------------------------------------------------------------- OSV */

/* Initializes an empty OSV snapshot. */
void oc_osv_init(oc_osv_snapshot *s) {
    memset(s, 0, sizeof(*s));
}

/* Frees the snapshot's records and their range arrays. */
void oc_osv_destroy(oc_osv_snapshot *s) {
    for (size_t i = 0; i < s->n_records; i++) {
        for (size_t p = 0; p < s->records[i].n_packages; p++)
            free(s->records[i].packages[p].ranges);
        free(s->records[i].packages);
    }
    free(s->records);
    oc_osv_init(s);
}

/* (SPRINT-26) one dotted-numeric run: consume the digits at *i and
 * return their value; *has is set when at least one digit was read
 * (a digitless segment and an exhausted string differ for the tail
 * guards). */
static long version_run(const char *s, size_t *i, int *has) {
    long n = 0;
    *has = 0;
    while (s[*i] >= '0' && s[*i] <= '9') {
        n = n * 10 + (s[*i] - '0');
        (*i)++;
        *has = 1;
    }
    return n;
}

/* (SPRINT-26) the suffix boundary of one dotted compare step: a
 * non-numeric, non-dot tail ('-beta', 'b0') sorts BEFORE the plain
 * release ("1.0.0-beta" < "1.0.0"); two suffixes compare lexically and
 * stop conservatively. Returns -1/0/1 when the compare is decided at
 * this step, or 2 when the loop continues with the next segment. */
static int version_suffix_step(const char *a, size_t ia, const char *b, size_t ib) {
    int suffix_a = a[ia] != '\0' && a[ia] != '.';
    int suffix_b = b[ib] != '\0' && b[ib] != '.';
    if (suffix_a && suffix_b) {
        /* compare suffixes lexically, then stop conservatively */
        int c = strcmp(a + ia, b + ib);
        if (c != 0)
            return c < 0 ? -1 : 1;
        return 0;
    }
    if (suffix_a != suffix_b)
        return suffix_a ? -1 : 1; /* "1.0.0-beta" < "1.0.0" */
    return 2;
}

/* (SPRINT-26) the segment tail after a step that did not decide: skip
 * the dots (either side may lack one) and report whether the compare
 * ends here (both exhausted -> 0; two digitless segments -> 0; 2 =
 * continue with the next segment). */
static int version_tail(int sa, int sb, const char *a, size_t *ia, const char *b, size_t *ib) {
    if (a[*ia] == '\0' && b[*ib] == '\0')
        return 0;
    if (a[*ia] == '.')
        (*ia)++;
    if (b[*ib] == '.')
        (*ib)++;
    if (a[*ia] == '\0' && b[*ib] == '\0')
        return 0;
    if (sa == 0 && sb == 0)
        return 0;
    return 2;
}

/* Dotted-numeric version compare (the leading-v scheme prefix skipped on both sides; pre-release
 * suffixes sort before the plain release). */
int oc_version_cmp(const char *a, const char *b) {
    /* Dotted numeric compare; a non-numeric suffix ('-beta', 'b0') sorts
     * before the plain release: 1.0.0-beta < 1.0.0. A leading 'v' is a
     * SCHEME prefix, not a version segment (go.mod says "v1.2.3" while
     * OSV records and npm/PyPI say "1.2.3"; npm pins allow the same
     * leading-v form) -- skipped on both sides before comparing
     * (SPRINT-11: the Go ecosystem needs this boundary to be honest). */
    if (*a == 'v' || *a == 'V')
        a++;
    if (*b == 'v' || *b == 'V')
        b++;
    size_t ia = 0, ib = 0;
    for (;;) {
        int sa = 0, sb = 0;
        long na = version_run(a, &ia, &sa);
        long nb = version_run(b, &ib, &sb);
        if (na != nb)
            return na < nb ? -1 : 1;
        int step = version_suffix_step(a, ia, b, ib);
        if (step != 2)
            return step;
        int tail = version_tail(sa, sb, a, &ia, b, &ib);
        if (tail != 2)
            return tail;
    }
}

static int version_in_range(const char *v, const oc_osv_range *r) {
    if (!v)
        return 0;
    if (strcmp(r->introduced, "0") != 0 && oc_version_cmp(v, r->introduced) < 0)
        return 0;
    if (r->fixed && oc_version_cmp(v, r->fixed) >= 0)
        return 0;
    return 1;
}

/* Whether the snapshot matches ecosystem/name/version (2 = the name is known but the version is
 * unknown; 0 = no match). */
int oc_osv_match(const oc_osv_snapshot *s, const char *name, const char *version,
                 oc_ecosystem eco) {
    if (!s || !name)
        return 0;
    int hit = 0;
    for (size_t r = 0; r < s->n_records; r++) {
        const oc_osv_record *rec = &s->records[r];
        for (size_t p = 0; p < rec->n_packages; p++) {
            const oc_osv_package *pkg = &rec->packages[p];
            if (pkg->eco != eco || strcmp(pkg->name, name) != 0)
                continue;
            if (!version)
                return 2; /* known name, unknown version: not guessed */
            for (size_t i = 0; i < pkg->n_ranges; i++) {
                if (version_in_range(version, &pkg->ranges[i])) {
                    hit = 1;
                    break;
                }
            }
            if (hit)
                return 1;
        }
    }
    return 0;
}

/* (SPRINT-26) the OSV ecosystem spelling -> ecosystem map (unknown
 * spellings record OC_ECO_NONE, the honest unknown). */
static oc_ecosystem osv_eco_of(const char *eco) {
    if (strcmp(eco, "npm") == 0)
        return OC_ECO_NPM;
    if (strcmp(eco, "PyPI") == 0)
        return OC_ECO_PYPI;
    if (strcmp(eco, "Go") == 0)
        return OC_ECO_GO;
    if (strcmp(eco, "Maven") == 0)
        return OC_ECO_MAVEN;
    if (strcmp(eco, "NuGet") == 0) /* SPRINT-13 */
        return OC_ECO_NUGET;
    if (strcmp(eco, "crates.io") == 0) /* SPRINT-15 */
        return OC_ECO_CRATES;
    if (strcmp(eco, "rubygems") == 0) /* SPRINT-16 */
        return OC_ECO_RUBYGEMS;
    if (strcmp(eco, "packagist") == 0) /* SPRINT-19 */
        return OC_ECO_PACKAGIST;
    return OC_ECO_NONE;
}

/* (SPRINT-26) one affected package's ranges: introduced (default "0")
 * and fixed events. Returns 0 ok, -1 OOM (status set). */
static int osv_parse_ranges(oc_status *st, oc_osv_package *pkg, const oc_json *ranges) {
    size_t nr = oc_json_size(ranges);
    if (nr == 0)
        return 0;
    pkg->ranges = (oc_osv_range *)calloc(nr, sizeof(oc_osv_range));
    if (!pkg->ranges) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_LOADING_OSV_SNAPSHOT);
        return -1;
    }
    for (size_t ri = 0; ri < nr; ri++) {
        const oc_json *rg = ranges->items[ri];
        const oc_json *events = oc_json_get(rg, "events");
        if (!events || events->type != OC_JSON_ARR)
            continue;
        oc_osv_range out_range;
        memset(&out_range, 0, sizeof(out_range));
        out_range.introduced = "0";
        for (size_t e = 0; e < oc_json_size(events); e++) {
            const oc_json *ev = events->items[e];
            if (ev->type != OC_JSON_OBJ)
                continue;
            const oc_json *in_ev = oc_json_get(ev, "introduced");
            if (in_ev && in_ev->type == OC_JSON_STR)
                out_range.introduced = in_ev->str;
            const oc_json *fx = oc_json_get(ev, "fixed");
            if (fx && fx->type == OC_JSON_STR)
                out_range.fixed = fx->str;
        }
        pkg->ranges[pkg->n_ranges++] = out_range;
    }
    return 0;
}

/* (SPRINT-26) one OSV affected entry: the package object (name +
 * ecosystem) and its ranges. Returns 0 ok, -1 OOM (status set). */
static int osv_parse_affected(oc_status *st, oc_osv_package *pkg, const oc_json *aj) {
    if (aj->type != OC_JSON_OBJ)
        return 0;
    const oc_json *pj = oc_json_get(aj, "package");
    if (!pj || pj->type != OC_JSON_OBJ)
        return 0;
    pkg->name = oc_json_as_str(oc_json_get(pj, "name"), "");
    pkg->eco = osv_eco_of(oc_json_as_str(oc_json_get(pj, "ecosystem"), ""));
    const oc_json *ranges = oc_json_get(aj, "ranges");
    if (ranges && ranges->type == OC_JSON_ARR)
        return osv_parse_ranges(st, pkg, ranges);
    return 0;
}

/* (SPRINT-26) append one parsed record, growing the snapshot's record
 * array. Returns 0 ok, -1 OOM (status set). */
static int osv_record_append(oc_status *st, oc_osv_snapshot *s, oc_osv_record rec) {
    if (s->n_records == s->cap_records) {
        size_t ncap = s->cap_records ? s->cap_records * 2 : 16;
        oc_osv_record *grown = (oc_osv_record *)realloc(s->records, ncap * sizeof(*grown));
        if (!grown) {
            oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_LOADING_OSV_SNAPSHOT);
            return -1;
        }
        s->records = grown;
        s->cap_records = ncap;
    }
    s->records[s->n_records++] = rec;
    return 0;
}

/* (SPRINT-26) the affected array of one OSV record (calloc'd to the
 * entry count, each entry parsed). Returns 0 ok, -1 OOM (status
 * set). */
static int osv_alloc_affected(oc_status *st, oc_osv_record *rec, const oc_json *affected) {
    rec->n_packages = oc_json_size(affected);
    rec->packages = (oc_osv_package *)calloc(rec->n_packages, sizeof(oc_osv_package));
    if (!rec->packages) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_LOADING_OSV_SNAPSHOT);
        return -1;
    }
    for (size_t p = 0; p < rec->n_packages; p++)
        if (osv_parse_affected(st, &rec->packages[p], affected->items[p]) < 0)
            return -1;
    return 0;
}

/* Loads an OSV snapshot file into the parsed record set. */
oc_code oc_osv_load(oc_osv_snapshot *s, const char *path, oc_arena *a, oc_status *st) {
    char *data = NULL;
    size_t len = 0;
    oc_code rc = oc_read_file(path, &data, &len, st);
    if (rc != OC_OK)
        return rc;
    oc_json *root = oc_json_parse(a, data, len, st);
    free(data);
    if (!root || root->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE, "OSV snapshot '%s' is not a JSON object", path);
        return OC_ERR_USAGE;
    }
    const oc_json *date = oc_json_get(root, "snapshot_date");
    s->snapshot_date = date && date->type == OC_JSON_STR ? date->str : NULL;
    const oc_json *records = oc_json_get(root, "records");
    if (!records || records->type != OC_JSON_ARR) {
        oc_status_set(st, OC_ERR_USAGE, "OSV snapshot '%s' lacks a \"records\" array", path);
        return OC_ERR_USAGE;
    }
    for (size_t i = 0; i < oc_json_size(records); i++) {
        const oc_json *rj = records->items[i];
        if (rj->type != OC_JSON_OBJ)
            continue;
        oc_osv_record rec;
        memset(&rec, 0, sizeof(rec));
        rec.id = oc_json_as_str(oc_json_get(rj, "id"), "");
        const oc_json *affected = oc_json_get(rj, "affected");
        if (affected && affected->type == OC_JSON_ARR && osv_alloc_affected(st, &rec, affected) < 0)
            return OC_ERR_ALLOC;
        if (osv_record_append(st, s, rec) < 0)
            return OC_ERR_ALLOC;
    }
    return OC_OK;
}

/* ------------------------------------------------------------- secrets */

typedef struct oc_secret_pattern {
    const char *needle; /* literal byte prefix */
    size_t needle_len;
    int after_min;       /* min chars after the needle */
    int after_max;       /* max chars after the needle (-1 = unbounded) */
    const char *allowed; /* NULL, or the charset that must cover the run
                          * immediately after the needle; when the run
                          * length is fixed (after_min == after_max), the
                          * char following the run must NOT be in the
                          * charset (boundary) so a quoted 36-char token
                          * still matches inside string literals */
    oc_severity sev;
    const char *label;
} oc_secret_pattern;

/* Fixed, documented pattern list (supply.h). First match per pattern per
 * line wins; every match is byte-precise. */
/* SPRINT-26 FP fix: every pattern carries a charset for the run after
 * the needle. The two previously NULL-charset shapes (PEM, Slack)
 * matched the needle ALONE, so the scanner flagged its own pattern table
 * (this PATTERNS[] array) and any prose naming the tokens -- four
 * self-scan errors, all false positives. A credential shape needs
 * payload, not just a prefix: the charset run enforces the real token
 * grammar (PEM: an RFC 7468 label run; Slack: the alphanumeric token
 * body). Real-shaped fixture tokens are unchanged in behavior. */
static const oc_secret_pattern PATTERNS[] = {
    {"AKIA", 4, 16, 16, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789", OC_SEV_ERROR, "AWS access key id"},
    {"-----BEGIN ", 11, 1, -1, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 ",
     OC_SEV_ERROR, "PEM key header"},
    {"ghp_", 4, 36, 36, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789",
     OC_SEV_ERROR, "GitHub personal access token"},
    {"xox", 3, 10, -1, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-",
     OC_SEV_ERROR, "Slack token"},
};
#define OC_SECRET_N_PATTERNS 4

/* Generic secret-looking assignment: name contains one of the key words
 * and the value is a quoted literal of >= 12 chars. The literal must be
 * TERMINATED on the same line: an unterminated opening quote (the
 * apostrophe in prose like "the token's indentation is dependent on") is
 * not a literal and must not manufacture one out of the rest of the
 * line. Found on the pinned eslint corpus: six prose comment lines were
 * flagged as secret assignments because "token's" + a long tail looked
 * like a 12+ char quoted literal. Outputs the keyword and the literal
 * bounds so the caller can fold them into the fingerprint. */
static int secret_assignment_line(const char *line, size_t len, const char **key_out,
                                  size_t *key_len, const char **lit_out, size_t *lit_len) {
    static const char *const KEYWORDS[] = {"password", "secret", "api_key", "apikey", "token"};
    for (size_t k = 0; k < sizeof(KEYWORDS) / sizeof(KEYWORDS[0]); k++) {
        const char *hit = NULL;
        for (size_t i = 0; i + strlen(KEYWORDS[k]) <= len; i++) {
            if (memcmp(line + i, KEYWORDS[k], strlen(KEYWORDS[k])) == 0) {
                hit = line + i;
                break;
            }
        }
        if (!hit)
            continue;
        *key_out = KEYWORDS[k];
        *key_len = strlen(KEYWORDS[k]);
        /* quoted literal after the keyword? */
        for (const char *p = hit + *key_len; p < line + len; p++) {
            if (*p == '"' || *p == '\'') {
                char q = *p;
                const char *v = p + 1;
                const char *close = memchr(v, q, (size_t)(line + len - v));
                if (!close)
                    continue; /* unterminated opening: prose, not a literal */
                size_t vlen = (size_t)(close - v);
                if (vlen >= 12) {
                    *lit_out = v;
                    *lit_len = vlen;
                    return 1;
                }
                return 0; /* terminated but short: not a secret */
            }
        }
    }
    return 0;
}

/* (SPRINT-26) the charset-run shape (the fixed shapes: a run of
 * allowed characters right after the needle, boundary-enforced when the
 * token length is fixed; bounded runaway for the open shapes). Returns
 * 1 when the payload matches the documented shape. */
static int secret_shape_run(const oc_secret_pattern *pat, const char *line, size_t pos,
                            size_t after) {
    size_t run = 0;
    while (run < after && strchr(pat->allowed, line[pos + pat->needle_len + run]))
        run++;
    if (run < (size_t)pat->after_min)
        return 0;
    if (pat->after_max >= 0 && run != (size_t)pat->after_max)
        return 0; /* fixed-length token: boundary enforced */
    if (pat->after_max < 0 && run > (size_t)pat->after_min + 96)
        return 0; /* runaway: not the documented shape */
    return 1;
}

/* (SPRINT-26) the run-length fallback shape (SPRINT-26 FP fix:
 * after_min applies to UNBOUNDED shapes too -- the old code checked it
 * only when after_max >= 0, so a needle alone (zero payload) matched
 * its own definition line). */
static int secret_shape_after(const oc_secret_pattern *pat, size_t after) {
    if (after < (size_t)pat->after_min)
        return 0;
    if (pat->after_max >= 0 && after > (size_t)pat->after_max)
        return 0;
    return 1;
}

/* (SPRINT-26) one pattern's scan over a line: the first position whose
 * needle matches AND whose payload satisfies the documented shape.
 * Returns the match column offset (0-based) or -1. */
static long secret_pattern_pos(const oc_secret_pattern *pat, const char *line, size_t linelen) {
    for (size_t i = 0; i + pat->needle_len <= linelen; i++) {
        if (memcmp(line + i, pat->needle, pat->needle_len) != 0)
            continue;
        size_t after = linelen - i - pat->needle_len;
        int shape =
            pat->allowed ? secret_shape_run(pat, line, i, after) : secret_shape_after(pat, after);
        if (!shape)
            continue;
        return (long)i;
    }
    return -1;
}

/* (SPRINT-26) the finding for one secret-pattern hit (first match per
 * pattern per line; the fingerprint anchors on the pattern label).
 * Returns 0 ok, -1 OOM (status set). */
static int secret_pattern_finding(oc_arena *a, oc_status *st, oc_finding_vec *out,
                                  const oc_secret_pattern *pat, const char *path, size_t lineno,
                                  long col) {
    char *msg = oc_arena_sprintf(a,
                                 "Source text matches the %s pattern "
                                 "(deterministic supply scan)",
                                 pat->label);
    if (!msg) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_FORMATTING_FINDING);
        return -1;
    }
    char anchor[64];
    snprintf(anchor, sizeof(anchor), "secret:%s", pat->label);
    oc_finding_spec spec;
    memset(&spec, 0, sizeof(spec));
    spec.rule_id = OC_SUPPLY_SECRET_RULE;
    spec.rule_name = "secret-pattern";
    spec.severity = pat->sev;
    spec.file = path;
    spec.line = lineno;
    spec.col = col + 1;
    spec.end_line = lineno;
    spec.symbol = NULL;
    spec.message = msg;
    spec.fp_text = anchor;
    if (!oc_findings_push(out, a, &spec)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory appending finding");
        return -1;
    }
    return 0;
}

/* (SPRINT-26) the finding for a secret-looking assignment (the keyword
 * and the literal are folded into the fingerprint: the old constant
 * made every generic assignment in a file share one identity (even
 * different keywords); identical statements (same keyword, same
 * literal) still share one fingerprint by design -- the location is
 * deliberately excluded). Returns 0 ok, -1 OOM (status set). */
static int secret_assignment_finding(oc_arena *a, oc_status *st, oc_finding_vec *out,
                                     const char *path, size_t lineno, const char *kw, size_t kw_len,
                                     const char *lit, size_t lit_len) {
    char *msg = oc_arena_sprintf(a,
                                 "Assignment to secret-looking name '%.*s' with a "
                                 "quoted literal (deterministic supply scan)",
                                 (int)kw_len, kw);
    if (!msg) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_FORMATTING_FINDING);
        return -1;
    }
    char *fp = oc_arena_sprintf(a, "secret:generic-assignment:%.*s=%.*s", (int)kw_len, kw,
                                (int)lit_len, lit);
    if (!fp) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_FORMATTING_FINDING);
        return -1;
    }
    oc_finding_spec spec;
    memset(&spec, 0, sizeof(spec));
    spec.rule_id = OC_SUPPLY_SECRET_RULE;
    spec.rule_name = "secret-pattern";
    spec.severity = OC_SEV_WARN;
    spec.file = path;
    spec.line = lineno;
    spec.col = 1;
    spec.end_line = lineno;
    spec.symbol = NULL;
    spec.message = msg;
    spec.fp_text = fp;
    if (!oc_findings_push(out, a, &spec)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory appending finding");
        return -1;
    }
    return 0;
}

/* Scans one file line-by-line against the fixed secret-pattern table (OC011); one finding per
 * pattern hit. */
oc_code oc_supply_scan_secrets(const char *path, const char *src, size_t len, oc_arena *a,
                               oc_finding_vec *out, oc_status *st) {
    size_t line_start = 0;
    size_t lineno = 0;
    while (line_start <= len) {
        size_t line_end = line_start;
        while (line_end < len && src[line_end] != '\n')
            line_end++;
        size_t linelen = line_end - line_start;
        lineno++;
        const char *line = src + line_start;
        for (size_t pi = 0; pi < OC_SECRET_N_PATTERNS; pi++) {
            long col = secret_pattern_pos(&PATTERNS[pi], line, linelen);
            if (col < 0)
                continue;
            if (secret_pattern_finding(a, st, out, &PATTERNS[pi], path, lineno, col) < 0)
                return OC_ERR_ALLOC;
            break; /* first match per pattern per line */
        }
        const char *kw = NULL;
        size_t kw_len = 0;
        const char *lit = NULL;
        size_t lit_len = 0;
        if (secret_assignment_line(line, linelen, &kw, &kw_len, &lit, &lit_len) &&
            secret_assignment_finding(a, st, out, path, lineno, kw, kw_len, lit, lit_len) < 0)
            return OC_ERR_ALLOC;
        if (line_end >= len)
            break;
        line_start = line_end + 1;
        if (src[line_end] != '\n')
            break;
    }
    oc_status_clear(st);
    return OC_OK;
}
