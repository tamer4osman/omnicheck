#include "oc/json.h"

#include <stdio.h>
#include <stdlib.h>

/* =================================================================== */
/* Writer                                                              */
/* =================================================================== */

/* Initializes a streaming JSON writer over an owned string buffer. */
void oc_jsonw_init(oc_jsonw *w) {
    oc_strbuf_init(&w->buf);
    w->depth = 0;
    memset(w->has_item, 0, sizeof(w->has_item));
    memset(w->in_key, 0, sizeof(w->in_key));
}

/* Frees the writer's buffer. */
void oc_jsonw_destroy(oc_jsonw *w) {
    oc_strbuf_destroy(&w->buf);
    w->depth = 0;
}

/* Prefix for a VALUE: values following a key carry no comma; standalone
 * array items are comma-separated via has_item. */
static void jsonw_prefix(oc_jsonw *w) {
    if (w->depth == 0)
        return;
    int d = w->depth - 1;
    if (w->in_key[d]) {
        w->in_key[d] = 0;
        return;
    }
    if (w->has_item[d])
        oc_strbuf_appendc(&w->buf, ',');
    w->has_item[d] = 1;
}

static void jsonw_push(oc_jsonw *w) {
    w->has_item[w->depth] = 0;
    w->in_key[w->depth] = 0;
    w->depth++;
}

static void jsonw_pop(oc_jsonw *w) {
    if (w->depth > 0)
        w->depth--;
}

static void jsonw_write_escaped(oc_jsonw *w, const char *s, size_t n) {
    oc_strbuf_appendc(&w->buf, '"');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"':
            oc_strbuf_appends(&w->buf, "\\\"");
            break;
        case '\\':
            oc_strbuf_appends(&w->buf, "\\\\");
            break;
        case '\b':
            oc_strbuf_appends(&w->buf, "\\b");
            break;
        case '\f':
            oc_strbuf_appends(&w->buf, "\\f");
            break;
        case '\n':
            oc_strbuf_appends(&w->buf, "\\n");
            break;
        case '\r':
            oc_strbuf_appends(&w->buf, "\\r");
            break;
        case '\t':
            oc_strbuf_appends(&w->buf, "\\t");
            break;
        default:
            if (c < 0x20) {
                char tmp[8];
                snprintf(tmp, sizeof(tmp), "\\u%04x", (unsigned)c);
                oc_strbuf_appends(&w->buf, tmp);
            } else {
                /* UTF-8 bytes pass through unchanged (valid JSON). */
                oc_strbuf_appendc(&w->buf, (char)c);
            }
            break;
        }
    }
    oc_strbuf_appendc(&w->buf, '"');
}

/* Writes an object key (comma-separated, colon-terminated); ignored at depth 0. */
void oc_jsonw_key(oc_jsonw *w, const char *key) {
    if (w->depth == 0)
        return;
    int d = w->depth - 1;
    if (w->has_item[d])
        oc_strbuf_appendc(&w->buf, ',');
    w->has_item[d] = 1;
    w->in_key[d] = 1;
    jsonw_write_escaped(w, key, strlen(key));
    oc_strbuf_appendc(&w->buf, ':');
}

/* Writes a JSON string value (NULL writes null). */
void oc_jsonw_str(oc_jsonw *w, const char *s) {
    if (!s) {
        oc_jsonw_null(w);
        return;
    }
    jsonw_prefix(w);
    jsonw_write_escaped(w, s, strlen(s));
}

/* Writes a JSON string value from a bounded run. */
void oc_jsonw_strn(oc_jsonw *w, const char *s, size_t n) {
    if (!s) {
        oc_jsonw_null(w);
        return;
    }
    jsonw_prefix(w);
    jsonw_write_escaped(w, s, n);
}

/* Writes a signed integer value. */
void oc_jsonw_int(oc_jsonw *w, long long v) {
    jsonw_prefix(w);
    oc_strbuf_appendf(&w->buf, "%lld", v);
}

/* Writes an unsigned integer value. */
void oc_jsonw_uint(oc_jsonw *w, size_t v) {
    jsonw_prefix(w);
    oc_strbuf_appendf(&w->buf, "%zu", v);
}

/* Writes a floating-point value (%.6g). */
void oc_jsonw_float(oc_jsonw *w, double v) {
    jsonw_prefix(w);
    oc_strbuf_appendf(&w->buf, "%.6g", v);
}

/* Writes true/false. */
void oc_jsonw_bool(oc_jsonw *w, int v) {
    jsonw_prefix(w);
    oc_strbuf_appends(&w->buf, v ? "true" : "false");
}

/* Writes null. */
void oc_jsonw_null(oc_jsonw *w) {
    jsonw_prefix(w);
    oc_strbuf_appends(&w->buf, "null");
}

/* Opens an object. */
void oc_jsonw_obj_begin(oc_jsonw *w) {
    jsonw_prefix(w);
    oc_strbuf_appendc(&w->buf, '{');
    jsonw_push(w);
}

/* Closes the innermost object. */
void oc_jsonw_obj_end(oc_jsonw *w) {
    jsonw_pop(w);
    oc_strbuf_appendc(&w->buf, '}');
}

/* Opens an array. */
void oc_jsonw_arr_begin(oc_jsonw *w) {
    jsonw_prefix(w);
    oc_strbuf_appendc(&w->buf, '[');
    jsonw_push(w);
}

/* Closes the innermost array. */
void oc_jsonw_arr_end(oc_jsonw *w) {
    jsonw_pop(w);
    oc_strbuf_appendc(&w->buf, ']');
}

/* =================================================================== */
/* Parser                                                              */
/* =================================================================== */

#define OC_JSON_MAX_TEXT 64
/* H-1 (P-1): a hostile document may carry millions of fields/items; each
 * one costs real arena memory even under geometric growth. 1,000,000
 * entries is far beyond every legitimate manifest/coverage/LSP payload
 * the tool consumes, and anything larger fails the parse LOUDLY
 * (the project contract: never silently partial, never unbounded). */
#define OC_JSON_MAX_ENTRIES 1000000

typedef struct oc_json_parser {
    const char *start;
    const char *p;
    const char *end;
    oc_arena *arena;
    oc_status *st;
    int depth;
    size_t entries; /* H-1: total fields + items pushed so far */
} oc_json_parser;

static void jerr(oc_json_parser *ps, const char *msg) {
    if (ps->st && ps->st->code == OC_OK)
        oc_status_set(ps->st, OC_ERR_PARSE, "JSON: %s (at byte %ld of %ld)", msg,
                      (long)(ps->p - ps->start), (long)(ps->end - ps->start));
}

/* H-1 (P-1): geometric growth for the parser's key/value/item vectors.
 * The arena never reclaims, so the old per-append (n+1)-sized allocation
 * copied the whole vector for EVERY push: O(n^2) bytes and O(n^2) work --
 * measured at 3.6 GB peak RSS for a 30,000-field package.json (T1).
 * Doubling from 16 allocates log2(n) buffers whose total size is a
 * geometric series, i.e. O(final size) arena cost and amortized O(1)
 * copy work per push; outputs are unchanged (the vectors' contents are
 * identical, only the spare capacity differs). */
static void **grow_ptr_vec(oc_arena *a, void **old, size_t n, size_t *cap, size_t elem) {
    if (n < *cap)
        return old;
    size_t ncap = *cap ? *cap * 2 : 16;
    void **g = (void **)oc_arena_alloc(a, ncap * elem);
    if (!g)
        return NULL;
    if (n)
        memcpy(g, old, n * elem); /* copy ONCE per doubling */
    *cap = ncap;
    return g;
}

static void jskip_ws(oc_json_parser *ps) {
    while (ps->p < ps->end) {
        char c = *ps->p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
            ps->p++;
        else
            break;
    }
}

static oc_json *jnew(oc_json_parser *ps, oc_json_type t) {
    oc_json *v = (oc_json *)oc_arena_alloc(ps->arena, sizeof(oc_json));
    if (!v)
        return NULL;
    memset(v, 0, sizeof(*v));
    v->type = t;
    return v;
}

static oc_json *jparse_value(oc_json_parser *ps);

/* (SPRINT-26) the simple-escape lookup table: the old decoder's eight
 * single-char switch arms, one row each (every escape char is unique, so
 * the probe reproduces the switch exactly). */
static const struct {
    char from, to;
} JESCAPES[] = {
    {'"', '"'},  {'\\', '\\'}, {'/', '/'},  {'b', '\b'},
    {'f', '\f'}, {'n', '\n'},  {'r', '\r'}, {'t', '\t'},
};

/* (SPRINT-26) the simple-escape probe: 1 plus the decoded byte for a
 * known single-char escape, 0 otherwise ('u' and unknown escapes are
 * the caller's arms). */
static int jescape_lookup(char e, char *out) {
    for (size_t i = 0; i < sizeof(JESCAPES) / sizeof(*JESCAPES); i++) {
        if (JESCAPES[i].from == e) {
            *out = JESCAPES[i].to;
            return 1;
        }
    }
    return 0;
}

/* (SPRINT-26) one hex digit of a \u escape: the three-range class of
 * the old decoder. */
static int jhex_val(char h, unsigned *d) {
    if (h >= '0' && h <= '9') {
        *d = (unsigned)(h - '0');
        return 1;
    }
    if (h >= 'a' && h <= 'f') {
        *d = (unsigned)(h - 'a' + 10);
        return 1;
    }
    if (h >= 'A' && h <= 'F') {
        *d = (unsigned)(h - 'A' + 10);
        return 1;
    }
    return 0;
}

/* (SPRINT-26) four hex digits read straight from a pointer (the
 * surrogate probe's shape: no parser state, no error semantics). */
static int jhex4_bytes(const char *h, unsigned *out) {
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        unsigned d;
        if (!jhex_val(h[i], &d))
            return 0;
        v = (v << 4) | d;
    }
    *out = v;
    return 1;
}

/* (SPRINT-26) the parser-driven four-hex-digit read: consumes the
 * digits and fails loud on the first bad one (ps->p lands past the bad
 * byte, the pre-split error position verbatim). */
static int jparse_hex4(oc_json_parser *ps, const char **rp, unsigned *cp) {
    const char *r = *rp;
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        unsigned d;
        char h = *r++;
        if (!jhex_val(h, &d)) {
            ps->p = r;
            jerr(ps, "bad \\u escape");
            return 0;
        }
        v = (v << 4) | d;
    }
    *rp = r;
    *cp = v;
    return 1;
}

/* (SPRINT-26) the UTF-8 encode of one codepoint (cap+1 leaves room:
 * <=4 bytes per codepoint -- the pre-split comment, verbatim). */
static void jutf8_emit(char *buf, size_t *o, unsigned cp) {
    if (cp < 0x80) {
        buf[(*o)++] = (char)cp;
    } else if (cp < 0x800) {
        buf[(*o)++] = (char)(0xC0 | (cp >> 6));
        buf[(*o)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        buf[(*o)++] = (char)(0xE0 | (cp >> 12));
        buf[(*o)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[(*o)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        buf[(*o)++] = (char)(0xF0 | (cp >> 18));
        buf[(*o)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        buf[(*o)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[(*o)++] = (char)(0x80 | (cp & 0x3F));
    }
}

/* (SPRINT-26) the surrogate-pair merge: a high surrogate followed by a
 * well-formed low surrogate combines into one codepoint and consumes
 * the six extra bytes; any other shape leaves the stream untouched (the
 * low half then decodes as its own escape). */
static void jsurrogate_pair(const char **rp, const char *q, unsigned *cp) {
    const char *r = *rp;
    if (!(*cp >= 0xD800 && *cp <= 0xDBFF && r + 6 <= q && r[0] == '\\' && r[1] == 'u'))
        return;
    unsigned lo = 0;
    if (!jhex4_bytes(r + 2, &lo))
        return;
    if (lo >= 0xDC00 && lo <= 0xDFFF) {
        *cp = 0x10000 + ((*cp - 0xD800) << 10) + (lo - 0xDC00);
        r += 6;
    }
    *rp = r;
}

/* (SPRINT-26) the \uXXXX escape arm: four hex digits (fail loud), then
 * the surrogate merge, then the UTF-8 encode. */
static int junicode_escape(oc_json_parser *ps, const char **rp, const char *q, char *buf,
                           size_t *o) {
    const char *r = *rp;
    unsigned cp = 0;
    if (!jparse_hex4(ps, &r, &cp))
        return 0;
    jsurrogate_pair(&r, q, &cp);
    jutf8_emit(buf, o, cp);
    *rp = r;
    return 1;
}

/* (SPRINT-26) the raw string scan: find the closing quote of the body
 * starting after the opening one, validating escape shapes and raw
 * control bytes; sets ps->p + jerr on any violation and returns NULL. */
static const char *jstring_scan_body(oc_json_parser *ps, const char *q) {
    while (q < ps->end && *q != '"') {
        if (*q == '\\') {
            if (q + 1 >= ps->end) {
                ps->p = q;
                jerr(ps, "unterminated escape");
                return NULL;
            }
            q += (q[1] == 'u') ? 6 : 2;
        } else if ((unsigned char)*q < 0x20) {
            ps->p = q;
            jerr(ps, "raw control character inside string");
            return NULL;
        } else {
            q++;
        }
    }
    return q;
}

/* (SPRINT-26) the decode pass: copy the scanned body [r, q) into buf,
 * resolving escapes; 0 on a malformed escape (ps->p + jerr set). */
static int jstring_decode_body(oc_json_parser *ps, const char *r, const char *q, char *buf,
                               size_t *o) {
    while (r < q) {
        char c = *r;
        if (c != '\\') {
            buf[(*o)++] = c;
            r++;
            continue;
        }
        r++;
        char e = *r++;
        char dec;
        if (jescape_lookup(e, &dec)) {
            buf[(*o)++] = dec;
        } else if (e == 'u') {
            if (!junicode_escape(ps, &r, q, buf, o))
                return 0;
        } else {
            ps->p = r;
            jerr(ps, "unknown escape");
            return 0;
        }
    }
    return 1;
}

/* Parses a string body (assumes current char is the opening quote) into an
 * arena buffer, resolving escapes including \uXXXX surrogate pairs. */
static char *jparse_string_raw(oc_json_parser *ps, size_t *out_len) {
    if (ps->p >= ps->end || *ps->p != '"') {
        jerr(ps, "expected string");
        return NULL;
    }
    const char *q = jstring_scan_body(ps, ps->p + 1);
    if (!q)
        return NULL;
    if (q >= ps->end) {
        ps->p = q;
        jerr(ps, "unterminated string");
        return NULL;
    }

    size_t cap = (size_t)(q - (ps->p + 1)) + 8;
    char *buf = (char *)oc_arena_alloc(ps->arena, cap + 1);
    if (!buf) {
        ps->st->code = OC_ERR_ALLOC;
        oc_status_set(ps->st, OC_ERR_ALLOC, "JSON: out of memory");
        return NULL;
    }
    size_t o = 0;
    if (!jstring_decode_body(ps, ps->p + 1, q, buf, &o))
        return NULL;
    buf[o] = '\0';
    *out_len = o;
    ps->p = q + 1;
    return buf;
}

/* (SPRINT-26) the string value arm: parse the raw string, wrap it in an
 * OC_JSON_STR node. */
static oc_json *jparse_string_value(oc_json_parser *ps) {
    size_t slen = 0;
    char *s = jparse_string_raw(ps, &slen);
    if (!s)
        return NULL;
    oc_json *v = jnew(ps, OC_JSON_STR);
    if (!v)
        return NULL;
    v->str = s;
    return v;
}

/* (SPRINT-26) one keyword literal (true/false/null): the whole token
 * must be present verbatim, otherwise "bad literal" (the pre-split
 * error, shared by all three arms). A BOOL gets its flag, NULL is
 * bare. */
static oc_json *jparse_keyword(oc_json_parser *ps, const char *kw, oc_json_type t, int boolean) {
    size_t klen = strlen(kw);
    if ((size_t)(ps->end - ps->p) >= klen && memcmp(ps->p, kw, klen) == 0) {
        ps->p += klen;
        oc_json *v = jnew(ps, t);
        if (v && t == OC_JSON_BOOL)
            v->boolean = boolean;
        return v;
    }
    jerr(ps, "bad literal");
    return NULL;
}

/* (SPRINT-26) the number-token character class: the run the scanner
 * accepts before the strtod validation (loose on purpose -- strtod is
 * the authority). */
static int jnumber_char(char c) {
    return c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E' || (c >= '0' && c <= '9');
}

/* (SPRINT-26) the number arm: scan the loose numeric run, validate with
 * strtod (the full token must consume), wrap in an OC_JSON_NUM node. */
static oc_json *jparse_number(oc_json_parser *ps) {
    const char *start = ps->p;
    const char *q = ps->p;
    while (q < ps->end && jnumber_char(*q))
        q++;
    size_t tlen = (size_t)(q - start);
    if (tlen == 0 || tlen > OC_JSON_MAX_TEXT) {
        jerr(ps, "bad number");
        return NULL;
    }
    char tok[OC_JSON_MAX_TEXT + 1];
    memcpy(tok, start, tlen);
    tok[tlen] = '\0';
    char *endp = NULL;
    double d = strtod(tok, &endp);
    if (!endp || *endp != '\0') {
        jerr(ps, "bad number");
        return NULL;
    }
    ps->p = q;
    oc_json *v = jnew(ps, OC_JSON_NUM);
    if (!v)
        return NULL;
    v->number = d;
    return v;
}

/* (SPRINT-26) one object field push: grow both vectors (H-1 geometric
 * growth), store key and value, advance the count and the entry
 * budget. 0 on allocation failure (the parse fails loud). */
static int jobj_push(oc_json_parser *ps, oc_json *v, char *key, oc_json *val) {
    const char **nk = (const char **)grow_ptr_vec(ps->arena, (void **)v->keys, v->n_fields,
                                                  &v->cap_keys, sizeof(char *));
    oc_json **nv = (oc_json **)grow_ptr_vec(ps->arena, (void **)v->vals, v->n_fields, &v->cap_vals,
                                            sizeof(oc_json *));
    if (!nk || !nv)
        return 0;
    nk[v->n_fields] = key;
    nv[v->n_fields] = val;
    v->keys = nk;
    v->vals = nv;
    v->n_fields++;
    ps->entries++;
    return 1;
}

/* (SPRINT-26) one array item push: grow the item vector, store the
 * value, advance the count and the entry budget. 0 on allocation
 * failure. */
static int jarr_push(oc_json_parser *ps, oc_json *v, oc_json *item) {
    oc_json **ni = (oc_json **)grow_ptr_vec(ps->arena, (void **)v->items, v->n_items, &v->cap_items,
                                            sizeof(oc_json *));
    if (!ni)
        return 0;
    ni[v->n_items] = item;
    v->items = ni;
    v->n_items++;
    ps->entries++;
    return 1;
}

/* (SPRINT-26) the container delimiter step shared by the object and
 * array loops (same-shape arms, one helper): consumes ',' (1 = another
 * element) or the closing bracket (0 = container complete, depth
 * popped); -1 = malformed (jerr names the expected byte). */
static int jcontainer_delim(oc_json_parser *ps, char closer, const char *errmsg) {
    jskip_ws(ps);
    if (ps->p < ps->end && *ps->p == ',') {
        ps->p++;
        return 1;
    }
    if (ps->p < ps->end && *ps->p == closer) {
        ps->p++;
        ps->depth--;
        return 0;
    }
    jerr(ps, errmsg);
    return -1;
}

/* (SPRINT-26) the ':' separator step after one object key (fail loud,
 * the pre-split error verbatim). */
static int jobject_expect_colon(oc_json_parser *ps) {
    jskip_ws(ps);
    if (ps->p >= ps->end || *ps->p != ':') {
        jerr(ps, "expected ':'");
        return 0;
    }
    ps->p++;
    return 1;
}

/* (SPRINT-26) the object arm of jparse_value: depth gate, the empty
 * object fast path, then the key ':' value / delimiter loop. */
static oc_json *jparse_object(oc_json_parser *ps) {
    if (++ps->depth > OC_JSON_MAX_DEPTH) {
        jerr(ps, "nesting too deep");
        return NULL;
    }
    oc_json *v = jnew(ps, OC_JSON_OBJ);
    if (!v)
        return NULL;
    ps->p++;
    jskip_ws(ps);
    if (ps->p < ps->end && *ps->p == '}') {
        ps->p++;
        ps->depth--;
        return v;
    }
    for (;;) {
        jskip_ws(ps);
        size_t klen = 0;
        char *key = jparse_string_raw(ps, &klen);
        if (!key || !jobject_expect_colon(ps))
            return NULL;
        if (ps->entries >= OC_JSON_MAX_ENTRIES) {
            jerr(ps, "document exceeds the 1,000,000 field/item budget");
            return NULL;
        }
        oc_json *val = jparse_value(ps);
        if (!val)
            return NULL;
        if (!jobj_push(ps, v, key, val))
            return NULL;
        int more = jcontainer_delim(ps, '}', "expected ',' or '}'");
        if (more != 1)
            return more == 0 ? v : NULL;
    }
}

/* (SPRINT-26) the array arm of jparse_value: depth gate, the empty
 * array fast path, then the item / delimiter loop (the delimiter step
 * is the shared jcontainer_delim). */
static oc_json *jparse_array(oc_json_parser *ps) {
    if (++ps->depth > OC_JSON_MAX_DEPTH) {
        jerr(ps, "nesting too deep");
        return NULL;
    }
    oc_json *v = jnew(ps, OC_JSON_ARR);
    if (!v)
        return NULL;
    ps->p++;
    jskip_ws(ps);
    if (ps->p < ps->end && *ps->p == ']') {
        ps->p++;
        ps->depth--;
        return v;
    }
    for (;;) {
        if (ps->entries >= OC_JSON_MAX_ENTRIES) {
            jerr(ps, "document exceeds the 1,000,000 field/item budget");
            return NULL;
        }
        oc_json *item = jparse_value(ps);
        if (!item)
            return NULL;
        if (!jarr_push(ps, v, item))
            return NULL;
        int more = jcontainer_delim(ps, ']', "expected ',' or ']'");
        if (more != 1)
            return more == 0 ? v : NULL;
    }
}

static oc_json *jparse_value(oc_json_parser *ps) {
    jskip_ws(ps);
    if (ps->p >= ps->end) {
        jerr(ps, "unexpected end of input");
        return NULL;
    }

    char c = *ps->p;
    if (c == '{')
        return jparse_object(ps);
    if (c == '[')
        return jparse_array(ps);
    if (c == '"')
        return jparse_string_value(ps);
    if (c == 't')
        return jparse_keyword(ps, "true", OC_JSON_BOOL, 1);
    if (c == 'f')
        return jparse_keyword(ps, "false", OC_JSON_BOOL, 0);
    if (c == 'n')
        return jparse_keyword(ps, "null", OC_JSON_NULL, 0);
    if (c == '-' || (c >= '0' && c <= '9'))
        return jparse_number(ps);
    jerr(ps, "unexpected character");
    return NULL;
}

/* Parses a strict JSON document into an arena-owned tree (the depth and entry budgets fail loud);
 * NULL on any syntax violation. */
oc_json *oc_json_parse(oc_arena *a, const char *text, size_t len, oc_status *st) {
    oc_json_parser ps;
    ps.start = text;
    ps.p = text;
    ps.end = text + len;
    ps.arena = a;
    ps.st = st;
    ps.depth = 0;
    ps.entries = 0;

    oc_json *root = jparse_value(&ps);
    if (!root)
        return NULL;
    jskip_ws(&ps);
    if (ps.p != ps.end) {
        jerr(&ps, "trailing data after value");
        return NULL;
    }
    return root;
}

/*
 * Lenient JSONC variant (tsconfig.json/jsconfig.json): strips // and
 * the arena, then the strict parser runs unchanged. Malformed input
 * still fails loudly -- leniency covers exactly the two JSONC extensions,
 * nothing else. Trailing commas are handled with a pending-comma flag so
 * commas inside string payloads are never touched.
 */

/* (SPRINT-26) the JSONC whitespace class (the strip's skip arm). */
static int jsonc_is_ws(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* (SPRINT-26) the JSONC string arm of the strip: inside a literal every
 * byte is copied verbatim (the escape flag keeps \\" from closing the
 * string); outside, an opening quote becomes a literal start and emits a
 * still-pending comma first (commas inside string payloads are never
 * touched). Returns 1 when the byte was consumed. */
static int jsonc_string_arm(char c, int *in_str, int *esc, int *pending_comma, char *out,
                            size_t *w) {
    if (*in_str) {
        out[(*w)++] = c;
        if (*esc)
            *esc = 0;
        else if (c == '\\')
            *esc = 1;
        else if (c == '"')
            *in_str = 0;
        return 1;
    }
    if (c != '"')
        return 0;
    *in_str = 1;
    if (*pending_comma) {
        out[(*w)++] = ',';
        *pending_comma = 0;
    }
    out[(*w)++] = c;
    return 1;
}

/* (SPRINT-26) the JSONC comment arm: a // line comment runs to the
 * newline, a block comment to its closing pair (unterminated comments
 * run to the end -- the strict parser then sees the result); both emit
 * one token-separator space (prevents gluing). *i enters ON the opening
 * '/' and leaves ON the comment's last byte, so the caller's loop
 * increment lands past it. Returns 1 when a comment was consumed. */
static int jsonc_comment_arm(const char *text, size_t len, size_t *i, char *out, size_t *w) {
    if (*i + 1 >= len)
        return 0;
    if (text[*i + 1] == '/') {
        while (*i < len && text[*i] != '\n')
            (*i)++;
        out[(*w)++] = ' ';
        return 1;
    }
    if (text[*i + 1] != '*')
        return 0;
    *i += 2;
    while (*i + 1 < len && !(text[*i] == '*' && text[*i + 1] == '/'))
        (*i)++;
    *i += 1; /* the loop increment skips the '/' of the closing pair */
    out[(*w)++] = ' ';
    return 1;
}

/* (SPRINT-26) the pending-comma flush of the strip: a comma stays
 * pending across whitespace; a value byte re-emits it (it was a real
 * separator), ] or } drop it (a trailing comma). */
static void jsonc_comma_flush(int *pending_comma, char c, char *out, size_t *w) {
    if (!*pending_comma)
        return;
    if (c != ']' && c != '}')
        out[(*w)++] = ',';
    *pending_comma = 0;
}

static char *jsonc_strip(oc_arena *a, const char *text, size_t len) {
    char *out = (char *)oc_arena_alloc(a, len + 1);
    if (!out)
        return NULL;
    size_t w = 0;
    int in_str = 0, esc = 0, pending_comma = 0;
    for (size_t i = 0; i < len; i++) {
        char c = text[i];
        if (jsonc_string_arm(c, &in_str, &esc, &pending_comma, out, &w))
            continue;
        if (jsonc_is_ws(c))
            continue; /* whitespace: pending comma stays pending */
        if (jsonc_comment_arm(text, len, &i, out, &w))
            continue;
        if (c == ',') {
            pending_comma = 1;
            continue;
        }
        jsonc_comma_flush(&pending_comma, c, out, &w);
        out[w++] = c;
    }
    if (pending_comma)
        out[w++] = ','; /* malformed tail; the strict parser will reject */
    out[w] = '\0';
    return out;
}

/* Parses JSONC: comments and trailing commas are stripped first, the strict parser runs on the
 * cleaned text. */
oc_json *oc_json_parse_lenient(oc_arena *a, const char *text, size_t len, oc_status *st) {
    char *clean = jsonc_strip(a, text, len);
    if (!clean) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory stripping JSONC");
        return NULL;
    }
    return oc_json_parse(a, clean, strlen(clean), st);
}

/* The value of an object field by key, or NULL. */
const oc_json *oc_json_get(const oc_json *obj, const char *key) {
    if (!obj || obj->type != OC_JSON_OBJ)
        return NULL;
    for (size_t i = 0; i < obj->n_fields; i++) {
        if (strcmp(obj->keys[i], key) == 0)
            return obj->vals[i];
    }
    return NULL;
}

/* The item count of an array node (0 otherwise). */
size_t oc_json_size(const oc_json *arr) {
    if (!arr || arr->type != OC_JSON_ARR)
        return 0;
    return arr->n_items;
}

/* The string payload of a string node, or the fallback. */
const char *oc_json_as_str(const oc_json *v, const char *fallback) {
    if (!v || v->type != OC_JSON_STR || !v->str)
        return fallback;
    return v->str;
}

/* The numeric payload of a number node, or the fallback. */
double oc_json_as_num(const oc_json *v, double fallback) {
    if (!v || v->type != OC_JSON_NUM)
        return fallback;
    return v->number;
}

/* The boolean payload of a bool node, or the fallback. */
int oc_json_as_bool(const oc_json *v, int fallback) {
    if (!v || v->type != OC_JSON_BOOL)
        return fallback;
    return v->boolean;
}
