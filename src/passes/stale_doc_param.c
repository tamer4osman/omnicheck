/* OC020 stale-doc-param (SPRINT-27 W5) -- a doc block directly above a
 * function names a parameter (`@param X`, `:param X:`, `\param X`)
 * that the signature does not declare.
 *
 * The rule's language row is the spec's: js/ts/tsx, java, php, python,
 * c/cpp -- the grammars whose syn_lang row carries a paramlist kind;
 * every other grammar produces nothing (the table absence is the
 * contract, never a guess).
 *
 * The doc side: the shared gap walk (syn_util.h) collects the
 * contiguous comment segments above the definition; python adds the
 * docstring (the language's own doc convention lives INSIDE the
 * function: the first body statement when it is a bare string -- its
 * raw text carries the offsets, so the finding lands on the exact
 * tag). The signature side: the grammar's parameter-list node text
 * (the parameter list precedes the body in every enabled grammar, so
 * the bounded kind search never reaches the body). Agreement is the
 * whole-identifier word scan: a doc name that appears nowhere in the
 * signature is provably stale; a type word shared by chance keeps a
 * correct doc quiet (the false-negative direction is safe, the
 * determinism discipline's honest side).
 *
 * Tags: '@param' and '\param' skip an optional [..] attribute group
 * (Doxygen directions) and {..} type group (JSDoc/PHPDoc types) and
 * read the next identifier word; ':param' (sphinx) reads the LAST
 * identifier word before the terminating colon, so ':param int x:'
 * names x, not int. PHPDoc's '$x' loses the sigil (the signature
 * carries it as an identifier byte-run). One finding per stale name
 * per function (the first occurrence anchors it). Budgets: at most
 * 8192 chars per segment scanned, at most 16 segments and 32 names
 * per function. */
#include "passes.h"

#include <stdio.h>
#include <string.h>

#include "syn_util.h"

#define OC020_SEG_CHARS 8192
#define OC020_SEGS      16
#define OC020_NAMES     32

typedef struct oc020_name {
    char text[64];
    uint32_t line, col;
} oc020_name;

typedef struct oc020_state {
    const syn_decor_map *decors;
    const syn_doc_index *ix;
    int is_py;
} oc020_state;

static inline int oc020_skip_ws(const char *t, size_t len, size_t *p) {
    while (*p < len && (t[*p] == ' ' || t[*p] == '\t'))
        (*p)++;
    return *p;
}

static inline size_t oc020_span_to(const char *t, size_t len, size_t p, char open, char close) {
    if (p < len && t[p] == open) {
        size_t q = p + 1;
        while (q < len && t[q] != close)
            q++;
        return q < len ? q + 1 : len; /* unterminated group: consumed to the cap */
    }
    return p;
}

static inline size_t oc020_read_ident(const char *t, size_t len, size_t p, char *out, size_t cap) {
    size_t n = 0;
    while (p < len && syn_is_ident(t[p])) {
        if (n + 1 < cap)
            out[n++] = t[p];
        p++;
    }
    out[n] = '\0';
    return p;
}

static inline void oc020_line_of(const syn_doc_seg *seg, size_t off, uint32_t *line,
                                 uint32_t *col) {
    uint32_t nl = 0;
    size_t bol = 0;
    for (size_t i = 0; i < off && i < seg->len; i++)
        if (seg->text[i] == '\n') {
            nl++;
            bol = i + 1;
        }
    *line = seg->line + nl;
    *col = seg->col + (uint32_t)(off - bol);
}

/* One at-sign or backslash tag occurrence: skip the optional [..]
 * attribute group and {..} type group, then read the name. Returns 1
 * with `h` filled, 0 when no name follows. */
static inline int oc020_at_tag(const syn_doc_seg *seg, size_t off, oc020_name *h) {
    const char *t = seg->text;
    size_t len = seg->len < OC020_SEG_CHARS ? seg->len : OC020_SEG_CHARS;
    size_t p = off + 6; /* past the tag character and "param" */
    p = oc020_skip_ws(t, len, &p);
    p = oc020_span_to(t, len, p, '[', ']');
    p = oc020_skip_ws(t, len, &p);
    p = oc020_span_to(t, len, p, '{', '}');
    p = oc020_skip_ws(t, len, &p);
    char name[64];
    p = oc020_read_ident(t, len, p, name, sizeof(name));
    if (name[0] == '\0')
        return 0;
    size_t n = strlen(name);
    if (name[0] == '$' && n > 1)
        memmove(name, name + 1, n); /* phpdoc sigil; the signature carries the bare run */
    snprintf(h->text, sizeof(h->text), "%s", name);
    oc020_line_of(seg, off, &h->line, &h->col);
    return 1;
}

/* The start of the LAST identifier run in [lo, hi) (skipping the
 * whitespace that precedes it), or `hi` when the window carries no
 * identifier. */
static inline size_t oc020_last_ident(const char *t, size_t lo, size_t hi) {
    size_t q = hi;
    while (q > lo && (t[q - 1] == ' ' || t[q - 1] == '\t'))
        q--;
    size_t e2 = q;
    while (q > lo && syn_is_ident(t[q - 1]))
        q--;
    return e2 == q ? hi : q;
}

/* One colon-prefixed tag occurrence (the sphinx spelling): the LAST
 * identifier word before the terminating colon, so a type spelled in
 * front of the name still names the NAME. No colon within the line
 * window: no name (the tag is prose, not a parameter). */
static inline int oc020_rst_tag(const syn_doc_seg *seg, size_t off, oc020_name *h) {
    const char *t = seg->text;
    size_t len = seg->len < OC020_SEG_CHARS ? seg->len : OC020_SEG_CHARS;
    size_t end = off + 5; /* past ":param" */
    size_t limit = end + 200 < len ? end + 200 : len;
    while (end < limit && t[end] != '\n' && t[end] != ':')
        end++;
    if (end >= limit || t[end] != ':')
        return 0;
    size_t q = oc020_last_ident(t, off + 5, end);
    if (q == end)
        return 0; /* no identifier before the colon */
    char name[64];
    size_t n = end - q;
    if (n >= sizeof(name))
        n = sizeof(name) - 1;
    memcpy(name, t + q, n);
    name[n] = '\0';
    if (name[0] == '$' && n > 1)
        memmove(name, name + 1, n);
    snprintf(h->text, sizeof(h->text), "%s", name);
    oc020_line_of(seg, q, &h->line, &h->col);
    return 1;
}

/* The doc segments of one function: the comment chain above it plus
 * (python) the docstring. Returns the segment count. */
static size_t oc020_collect_segs(const oc_pass_ctx *ctx, const oc020_state *S, oc_syn_node fn,
                                 syn_doc_seg *segs) {
    size_t n = syn_doc_segments(ctx, S->decors, S->ix, oc_syn_finding_line(fn), segs, OC020_SEGS);
    if (!S->is_py || n >= OC020_SEGS)
        return n;
    /* the docstring (the python doc convention, shared detector) */
    oc_syn_node str = syn_py_docstring(fn);
    if (oc_syn_is_null(str))
        return n;
    segs[n].text = oc_syn_text(str, ctx->arena, ctx->source, ctx->source_len);
    segs[n].len = segs[n].text ? strlen(segs[n].text) : 0;
    segs[n].line = oc_syn_finding_line(str);
    segs[n].col = (uint32_t)oc_syn_col(str) + 1;
    return segs[n].text ? n + 1 : n;
}

/* One tag occurrence: extract the name, skip the seen ones and the
 * names the signature carries, emit the stale ones. Returns 0 on OOM. */
static int oc020_process_tag(const oc_pass_ctx *ctx, oc_status *st, const syn_doc_seg *seg,
                             size_t off, const char *params_text, oc020_name *emitted,
                             size_t *n_emitted) {
    const char *t = seg->text;
    size_t len = seg->len < OC020_SEG_CHARS ? seg->len : OC020_SEG_CHARS;
    if (off + 6 < len && syn_is_ident(t[off + 6]))
        return 1; /* a longer word (parameterized, ...) is prose, not a tag */
    oc020_name h;
    int rst = t[off] == ':';
    int got = rst ? oc020_rst_tag(seg, off, &h) : oc020_at_tag(seg, off, &h);
    if (!got || h.text[0] == '\0')
        return 1;
    for (size_t e = 0; e < *n_emitted; e++)
        if (strcmp(emitted[e].text, h.text) == 0)
            return 1; /* one finding per stale name per function */
    if (syn_word_in(params_text, h.text))
        return 1; /* the signature carries it: the doc is honest */
    if (*n_emitted < OC020_NAMES)
        emitted[(*n_emitted)++] = h;
    char *msg = oc_arena_sprintf(
        ctx->arena, "Doc block names parameter '%s' but the signature does not declare it", h.text);
    if (!msg) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory formatting finding");
        return 0;
    }
    char *sym = oc_arena_strdup(ctx->arena, h.text);
    if (!sym) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory formatting finding");
        return 0;
    }
    syn_loc at = {h.line, h.col, h.line, sym};
    if (!syn_finding_at(ctx, st, "OC020", "stale-doc-param", OC_SEV_WARN, &at, msg))
        return 0;
    return 1;
}

/* The function-level scan: the doc segments and (python) the
 * docstring, every tag checked against the signature text. Returns 0
 * on OOM, 1 on success. */
static int oc020_scan_function(const oc_pass_ctx *ctx, oc_status *st, const oc020_state *S,
                               oc_syn_node fn, const char *params_text) {
    syn_doc_seg segs[OC020_SEGS];
    size_t n_segs = oc020_collect_segs(ctx, S, fn, segs);
    oc020_name emitted[OC020_NAMES];
    size_t n_emitted = 0;
    for (size_t s = 0; s < n_segs; s++) {
        const char *t = segs[s].text;
        size_t len = segs[s].len < OC020_SEG_CHARS ? segs[s].len : OC020_SEG_CHARS;
        for (size_t i = 0; i + 6 <= len; i++) {
            int tag = ((t[i] == '@' || t[i] == '\\') || t[i] == ':') &&
                      strncmp(t + i + 1, "param", 5) == 0;
            if (tag && !oc020_process_tag(ctx, st, &segs[s], i, params_text, emitted, &n_emitted))
                return 0;
        }
    }
    return 1;
}

/* The decorator-only collector walk (the gap walk needs the complete
 * map before the first function is processed -- two walks, both
 * linear). */
static int oc020_decor_visit(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                             oc_syn_node n, void *ud) {
    (void)st;
    if (syn_kind_in(oc_syn_kind(n), L->decorators))
        syn_decor_record((syn_decor_map *)ud, ctx, n);
    return 1;
}

static int oc020_func_visit(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                            void *ud) {
    if (!syn_kind_in(oc_syn_kind(n), L->funcs))
        return 1;
    oc020_state *S = ud;
    oc_syn_node pl = syn_find_kind(n, L->paramlist);
    if (oc_syn_is_null(pl))
        return 1; /* a function without the grammar's parameter list: nothing to agree with */
    char *params_text = oc_syn_text(pl, ctx->arena, ctx->source, ctx->source_len);
    if (!params_text)
        return 1;
    return oc020_scan_function(ctx, st, S, n, params_text);
}

/* The spec's language row (docs/SPRINT-27.md section 3): js/ts/tsx,
 * java, php, python, c/cpp. The paramlist table column now carries a
 * kind for OC023's benefit on every grammar, so the row is explicit
 * here instead of inferred from the column. */
static const char *const OC020_LANGS[] = {"c",   "cpp",  "python", "javascript", "typescript",
                                          "tsx", "java", "php",    NULL};

static oc_code run_stale_doc_param(const oc_pass_ctx *ctx, oc_status *st) {
    if (!ctx->syn || !ctx->pack)
        return OC_OK; /* no tree or no pack: no input, no guess */
    const syn_lang *L = syn_lang_for(ctx->pack->grammar);
    if (!L || !L->paramlist)
        return OC_OK;
    int in_row = 0;
    for (size_t i = 0; OC020_LANGS[i]; i++)
        if (strcmp(ctx->pack->grammar, OC020_LANGS[i]) == 0)
            in_row = 1;
    if (!in_row)
        return OC_OK; /* the grammar is outside the rule's language row */
    oc020_state S;
    memset(&S, 0, sizeof(S));
    S.is_py = strcmp(ctx->pack->grammar, "python") == 0;
    syn_decor_map decors;
    memset(&decors, 0, sizeof(decors));
    if (!syn_walk(ctx, st, L, oc_syn_root(ctx->syn), oc020_decor_visit, &decors)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory collecting decorators");
        return OC_ERR_ALLOC;
    }
    S.decors = &decors;
    syn_doc_index ix;
    syn_doc_index_build(ctx, ctx->arena, &ix);
    S.ix = &ix;
    if (!syn_walk(ctx, st, L, oc_syn_root(ctx->syn), oc020_func_visit, &S)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory appending finding");
        return OC_ERR_ALLOC;
    }
    oc_status_clear(st);
    return OC_OK;
}

const oc_pass oc_pass_stale_doc_param = {
    "OC020",
    "stale-doc-param",
    OC_SEV_WARN,
    "a doc block directly above a function names a parameter the signature does not declare "
    "(js/ts/tsx, java, php, python, c/cpp)",
    run_stale_doc_param,
};
