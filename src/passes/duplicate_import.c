/* OC035 duplicate-import (SPRINT-30 W4) -- the same import/include
 * record appearing twice in one file (normalized: the import node's
 * text, whitespace-collapsed). The no-duplicate-imports family
 * (ESLint, Sonar's duplicate-import checks): a repeated import is a
 * leftover merge artifact at best and a load-order dependency at
 * worst.
 *
 * The grammar rows carry the import kinds; ruby's `require` is a
 * plain call, not a named import kind -- the NULL row is the
 * documented absence. The c/cpp PACKS disable the rule (the pack
 * decides): the C re-include idiom (X-macros, guard hygiene) is the
 * recorded boundary, and #include guards make the duplicate harmless
 * by construction. One finding per duplicated text, anchored at the
 * SECOND occurrence (the point where deduplication becomes
 * actionable). The per-file collection is bounded; an overflow file is
 * skipped whole (the fail-safe direction). */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

#define OC035_MAX_IMPORTS 512

typedef struct {
    oc_syn_node node;
    char text[192];
} oc035_import;

typedef struct {
    oc035_import items[OC035_MAX_IMPORTS];
    size_t n;
    int overflow;
} oc035_state;

/* In-place whitespace collapse + trim of the node text (the
 * normalization: `#include  "x.h"` and `#include "x.h"` are one
 * record; `#include <x.h>` and `#include "x.h"` are not). */
static size_t normalize_text(char *t, size_t len) {
    size_t w = 0;
    int space = 0;
    for (size_t i = 0; i < len; i++) {
        char c = t[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            space = w > 0;
            continue;
        }
        if (space) {
            t[w++] = ' ';
            space = 0;
        }
        t[w++] = c;
    }
    t[w] = '\0';
    return w;
}

static int visit_duplicate_import(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                  oc_syn_node n, void *ud) {
    (void)st;
    oc035_state *s = ud;
    if (!syn_kind_in(oc_syn_kind(n), L->importkinds))
        return 1;
    if (s->n >= OC035_MAX_IMPORTS) {
        s->overflow = 1;
        return 1;
    }
    char *t = oc_syn_text(n, ctx->arena, ctx->source, ctx->source_len);
    if (!t)
        return 1;
    size_t len = syn_trim_tail(t, strlen(t));
    len = normalize_text(t, len);
    if (len == 0 || len >= sizeof(s->items[0].text))
        return 1;
    oc035_import *it = &s->items[s->n++];
    it->node = n;
    memcpy(it->text, t, len + 1);
    return 1;
}

/* Whether an entry with the same text was already recorded before
 * index i (the fire-once discipline: the first occurrence owns the
 * report and every later one is skipped). */
static int has_earlier(const oc035_state *s, size_t i) {
    for (size_t j = 0; j < i; j++)
        if (strcmp(s->items[j].text, s->items[i].text) == 0)
            return 1;
    return 0;
}

/* The index of the SECOND occurrence of items[i].text, or s->n when
 * the record appears once (the second occurrence anchors -- the point
 * where deduplication becomes actionable). */
static size_t second_anchor(const oc035_state *s, size_t i) {
    int seen = 0;
    for (size_t j = 0; j < s->n; j++) {
        if (strcmp(s->items[j].text, s->items[i].text) != 0)
            continue;
        if (seen == 1)
            return j;
        seen++;
    }
    return s->n;
}

static oc_code run_duplicate_import(const oc_pass_ctx *ctx, oc_status *st) {
    if (!ctx->syn || !ctx->pack)
        return OC_OK;
    const syn_lang *L = syn_lang_for(ctx->pack->grammar);
    if (!L)
        return OC_OK;
    oc035_state state;
    memset(&state, 0, sizeof(state));
    if (!syn_walk(ctx, st, L, oc_syn_root(ctx->syn), visit_duplicate_import, &state)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory appending finding");
        return OC_ERR_ALLOC;
    }
    if (state.overflow)
        return OC_OK; /* the fail-safe direction: skip the file whole */
    for (size_t i = 0; i < state.n; i++) {
        if (has_earlier(&state, i))
            continue;
        size_t second = second_anchor(&state, i);
        if (second == state.n)
            continue; /* a single record: no duplicate */
        char *msg = oc_arena_sprintf(ctx->arena,
                                     "The import '%s' is recorded more than "
                                     "once in this file",
                                     state.items[i].text);
        if (!msg)
            return OC_ERR_ALLOC;
        if (!syn_finding(ctx, st, "OC035", "duplicate-import", state.items[second].node, NULL, msg))
            return OC_ERR_ALLOC;
    }
    oc_status_clear(st);
    return OC_OK;
}

const oc_pass oc_pass_duplicate_import = {
    "OC035",
    "duplicate-import",
    OC_SEV_WARN,
    "the same import/include record appears twice in one file (the "
    "c/cpp packs disable it: the X-macro re-include boundary)",
    run_duplicate_import,
};
