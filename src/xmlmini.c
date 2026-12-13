/* The shared bounded-XML token helpers (SPRINT-26) — see
 * include/oc/xmlmini.h for the contract. */
#include "oc/xmlmini.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Skips one XML construct that carries no element content (comment, DOCTYPE, processing
 * instruction); -1 on unterminated input. */
int oc_xml_skip_construct(const char **pp) {
    const char *c = *pp;
    if (*c == '!') { /* comment/DOCTYPE: skip whole construct */
        if (c[1] == '-' && c[2] == '-') {
            const char *end = strstr(c + 3, "-->");
            if (!end)
                return -1;
            *pp = end + 3;
            return 1;
        }
        const char *end = strchr(c, '>');
        if (!end)
            return -1;
        *pp = end + 1;
        return 1;
    }
    if (*c != '?')
        return 0;
    const char *end = strchr(c, '>');
    if (!end)
        return -1;
    *pp = end + 1;
    return 1;
}

/* The length of the element or attribute name starting at c (name bytes run to a delimiter). */
size_t oc_xml_name_len(const char *c) {
    const char *n = c;
    while (*n && *n != '>' && *n != ' ' && *n != '\t' && *n != '\r' && *n != '\n' && *n != '/')
        n++;
    return (size_t)(n - c);
}

/* The value of the first attr="..." occurrence in s, as an arena-owned copy; NULL when absent. */
char *oc_xml_attr_quoted(oc_arena *a, const char *s, const char *attr) {
    char pat[64];
    snprintf(pat, sizeof(pat), "%s=\"", attr);
    const char *p = strstr(s, pat);
    if (!p)
        return NULL;
    p += strlen(pat);
    const char *q = strchr(p, '"');
    if (!q || q == p)
        return NULL;
    return oc_arena_strndup(a, p, (size_t)(q - p));
}
