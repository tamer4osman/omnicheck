/* The shared bounded-XML token helpers (SPRINT-26).
 *
 * The manifest readers (supply.c: pom/csproj/packages.config) and the
 * coverage XML readers (coverage.c: jacoco) share the same honest
 * bounded-XML shape; the token steps live here. NOT an XML parser:
 * everything the bounded reader cannot see stays unread (the recorded
 * contract of every adopting reader).
 * Contract: byte-identical to the pre-split per-file bodies. */
#ifndef OC_XMLMINI_H
#define OC_XMLMINI_H

#include "oc/arena.h"

/* A comment/DOCTYPE or processing-instruction construct: skip it whole.
 * *pp sits just past the '<'. Returns 1 skipped (the scan retries), 0
 * not such a construct, -1 unterminated (the reader stops honestly). */
int oc_xml_skip_construct(const char **pp);

/* The tag-name run: the bytes up to whitespace or '>'. */
size_t oc_xml_name_len(const char *c);

/* The value of attr="..." inside the element text starting at s
 * (NUL-terminated, as the callers' bounded tag copies are); NULL when
 * absent or empty. */
char *oc_xml_attr_quoted(oc_arena *a, const char *s, const char *attr);

#endif /* OC_XMLMINI_H */
