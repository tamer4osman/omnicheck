/* OC036 duplicate-string-literal (SPRINT-30 W4) -- the same string
 * literal appearing OC036.min_count (default 3) or more times in one
 * file, each occurrence at least OC036.min_length (default 15) chars.
 * Sonar S1192 (the published knobs: min characters and a threshold;
 * the engine defaults sit on the noise-safe side and the budgets are
 * the same knobs): a repeated literal is a name waiting to exist --
 * the copies drift apart exactly when the value must change.
 *
 * The length gate is the literal TEXT's own length (quotes included);
 * the interpolated template shapes stay out of the rows (their text
 * varies by design). One finding per literal, anchored at the SECOND
 * occurrence (the point where deduplication becomes actionable -- the
 * first may be the natural home, the copies are the defect). The
 * per-file collection is bounded; an overflow file is skipped whole.
 *
 * The data-table boundary: a literal that is an ELEMENT of an
 * initializer-list container (the parent kind's own substring fact --
 * c/cpp initializer_list, java array_initializer, c-sharp
 * initializer_expression) is TABLE DATA: the repetition is the
 * format, and the kind/pattern tables this engine itself ships are
 * the proof. The walk carries the parent kind down (the syn channel
 * names no parent edge), so the check is one substring read per
 * candidate. */
#include "passes.h"

#include <string.h>

#include "syn_util.h"

#define OC036_MAX_STRINGS 1024

typedef struct {
    oc_syn_node node;
    char text[224];
} oc036_string;

typedef struct {
    oc036_string items[OC036_MAX_STRINGS];
    size_t n;
    int overflow;
    oc_arena *arena;
    const char *source;
    size_t source_len;
} oc036_state;

/* The data-table boundary: a literal that is an ELEMENT of an
 * initializer-list container (the parent kind's own substring fact --
 * c/cpp initializer_list, java array_initializer, c-sharp
 * initializer_expression) is TABLE DATA: the repetition is the
 * format, and the kind/pattern tables this engine itself ships are
 * the proof. The same holds for a CONCAT FRAGMENT: a literal whose
 * parent holds two or more string children is one piece of an
 * adjacent-literal concatenation (the tree-sitter query builders) --
 * the fragments compose, they are not standalone values. The walk
 * carries the parent node down (the syn channel names no parent
 * edge), so both checks are one bounded read per candidate. */
static int in_data_table(const syn_lang *L, oc_syn_node parent, const char *parent_kind) {
    if (parent_kind && strstr(parent_kind, "initializer"))
        return 1;
    if (oc_syn_is_null(parent))
        return 0;
    uint32_t cnt = oc_syn_children(parent);
    uint32_t strings = 0;
    for (uint32_t i = 0; i < cnt && strings < 2; i++)
        if (syn_kind_in(oc_syn_kind(oc_syn_child(parent, i)), L->strings))
            strings++;
    return strings >= 2;
}

static int collect_strings(const syn_lang *L, oc_syn_node n, oc_syn_node parent,
                           const char *parent_kind, oc036_state *s, uint32_t depth) {
    if (oc_syn_is_null(n) || s->overflow || depth > 4096)
        return 1;
    const char *k = oc_syn_kind(n);
    if (syn_is_comment(k))
        return 1;
    if (syn_kind_in(k, L->strings) && !in_data_table(L, parent, parent_kind)) {
        if (s->n >= OC036_MAX_STRINGS) {
            s->overflow = 1;
            return 1;
        }
        char *t = oc_syn_text(n, s->arena, s->source, s->source_len);
        if (t) {
            size_t len = syn_trim_tail(t, strlen(t));
            if (len > 0 && len < sizeof(s->items[0].text)) {
                oc036_string *it = &s->items[s->n++];
                it->node = n;
                memcpy(it->text, t, len + 1);
            }
        }
    }
    uint32_t cnt = oc_syn_children(n);
    for (uint32_t i = 0; i < cnt; i++)
        if (!collect_strings(L, oc_syn_child(n, i), n, k, s, depth + 1))
            return 0;
    return 1;
}

/* The occurrence census of entry `i`'s text: copies counts every
 * occurrence, `second_out` receives the second one (the anchor). */
static size_t census(const oc036_state *s, size_t i, size_t *second_out) {
    size_t copies = 0, second = i;
    int seen = 0;
    for (size_t j = 0; j < s->n; j++)
        if (strcmp(s->items[j].text, s->items[i].text) == 0) {
            if (seen == 1)
                second = j;
            seen++;
            copies++;
        }
    *second_out = second;
    return copies;
}

/* 1 when an earlier entry carries the same text (the fire-once
 * discipline: the earliest occurrence anchors). */
static int seen_earlier(const oc036_state *s, size_t i) {
    for (size_t j = 0; j < i; j++)
        if (strcmp(s->items[j].text, s->items[i].text) == 0)
            return 1;
    return 0;
}

/* 1 when the literal clears both budgets. */
static int qualifies(const oc036_state *s, size_t i, long long min_count, long long min_length) {
    size_t second;
    size_t copies = census(s, i, &second);
    return copies >= (size_t)min_count && strlen(s->items[i].text) >= (size_t)min_length;
}

/* The emit: one finding per qualified literal, anchored at its second
 * occurrence. */
static oc_code emit_dup_string(const oc_pass_ctx *ctx, oc_status *st, const oc036_state *s,
                               size_t i, long long min_count) {
    size_t second;
    size_t copies = census(s, i, &second);
    char shown[48];
    snprintf(shown, sizeof(shown), "%.44s", s->items[i].text);
    char *msg = oc_arena_sprintf(ctx->arena,
                                 "The string literal '%s' appears %zu times in this file "
                                 "(threshold %lld): name it",
                                 shown, copies, min_count);
    if (!msg)
        return OC_ERR_ALLOC;
    if (!syn_finding(ctx, st, "OC036", "duplicate-string-literal", s->items[second].node, NULL,
                     msg))
        return OC_ERR_ALLOC;
    return OC_OK;
}

static oc_code run_duplicate_string(const oc_pass_ctx *ctx, oc_status *st) {
    if (!ctx->syn || !ctx->pack)
        return OC_OK;
    const syn_lang *L = syn_lang_for(ctx->pack->grammar);
    if (!L)
        return OC_OK;
    long long min_count = oc_config_get_int(ctx->config, "OC036.min_count", 3);
    long long min_length = oc_config_get_int(ctx->config, "OC036.min_length", 15);
    if (min_count < 2)
        min_count = 2;
    if (min_length < 1)
        min_length = 1;
    oc036_state state;
    memset(&state, 0, sizeof(state));
    state.arena = ctx->arena;
    state.source = ctx->source;
    state.source_len = ctx->source_len;
    if (!collect_strings(L, oc_syn_root(ctx->syn), oc_syn_node_invalid(), NULL, &state, 0))
        return OC_ERR_ALLOC;
    if (state.overflow)
        return OC_OK; /* the fail-safe direction: skip the file whole */
    /* 1 when an earlier entry carries the same text: this literal was
     * already anchored at ITS second occurrence (fire-once) */
    for (size_t i = 0; i < state.n; i++) {
        if (seen_earlier(&state, i) || !qualifies(&state, i, min_count, min_length))
            continue;
        if (emit_dup_string(ctx, st, &state, i, min_count) != OC_OK)
            return OC_ERR_ALLOC;
    }
    oc_status_clear(st);
    return OC_OK;
}

const oc_pass oc_pass_duplicate_string = {
    "OC036",
    "duplicate-string-literal",
    OC_SEV_WARN,
    "the same string literal appears OC036.min_count (3) or more times, "
    "each at least OC036.min_length (15) chars (Sonar S1192's knobs; "
    "initializer-table elements are the data-table boundary)",
    run_duplicate_string,
};
