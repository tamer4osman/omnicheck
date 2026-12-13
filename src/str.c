#include "oc/str.h"

#include <stdio.h>
#include <stdlib.h>

/* Initializes an empty string buffer. */
void oc_strbuf_init(oc_strbuf *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

/* Frees the buffer's backing store. */
void oc_strbuf_destroy(oc_strbuf *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

/* Grows the buffer to hold `extra` more bytes (doubling); 0 on allocation failure. */
int oc_strbuf_reserve(oc_strbuf *b, size_t extra) {
    size_t need = b->len + extra + 1;
    if (need <= b->cap)
        return 1;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < need)
        cap *= 2;
    char *d = (char *)realloc(b->data, cap);
    if (!d)
        return 0;
    b->data = d;
    b->cap = cap;
    return 1;
}

/* Appends n bytes; 0 on allocation failure. */
int oc_strbuf_append(oc_strbuf *b, const char *s, size_t n) {
    if (!oc_strbuf_reserve(b, n))
        return 0;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return 1;
}

/* Appends one byte. */
int oc_strbuf_appendc(oc_strbuf *b, char c) {
    return oc_strbuf_append(b, &c, 1);
}

/* Appends a NUL-terminated string. */
int oc_strbuf_appends(oc_strbuf *b, const char *s) {
    return oc_strbuf_append(b, s, strlen(s));
}

/* Appends a formatted string (the size measured with a first vsnprintf pass); 0 on formatting or
 * allocation failure. */
int oc_strbuf_appendf(oc_strbuf *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int needed = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (needed < 0)
        return 0;
    if (!oc_strbuf_reserve(b, (size_t)needed))
        return 0;
    va_start(ap, fmt);
    vsnprintf(b->data + b->len, (size_t)needed + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)needed;
    return 1;
}

/* SPRINT-26: append `s` as a JSON string literal (quoted, escaped).
 * The canonical escaper for every report/protocol writer: quote,
 * backslash, the five short escapes, and \uXXXX for the remaining
 * control bytes. Everything >= 0x20 passes through byte-for-byte (UTF-8
 * stays untouched -- JSON is byte-safe there). Consolidates four
 * byte-identical hand-rolled emitters (brain, reportdiff, spine,
 * triage_embed); the mutate variant missed \b and \f, leaking raw
 * control bytes into strict JSON parsers. Returns 1 on success, 0 on
 * OOM. NULL `s` is the empty string. */
/* (SPRINT-26) the JSON short-escape suffix for one byte, or NULL when
 * the byte has no named escape (printables pass through; the remaining
 * control bytes take the \uXXXX path). */
static const char *json_short_escape(unsigned char c) {
    switch (c) {
    case '"':
        return "\\\"";
    case '\\':
        return "\\\\";
    case '\b':
        return "\\b";
    case '\f':
        return "\\f";
    case '\n':
        return "\\n";
    case '\r':
        return "\\r";
    case '\t':
        return "\\t";
    default:
        return NULL;
    }
}

/* Appends s as a JSON string literal (the shared escaper: short escapes, control bytes as unicode
 * escapes). */
int oc_strbuf_append_json_string(oc_strbuf *b, const char *s) {
    if (!oc_strbuf_appendc(b, '"'))
        return 0;
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        const char *esc = json_short_escape(*p);
        if (esc) {
            if (!oc_strbuf_appends(b, esc))
                return 0;
        } else if (*p < 0x20) {
            if (!oc_strbuf_appendf(b, "\\u%04x", (unsigned)*p))
                return 0;
        } else if (!oc_strbuf_appendc(b, (char)*p)) {
            return 0;
        }
    }
    return oc_strbuf_appendc(b, '"');
}
