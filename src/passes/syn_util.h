/* SPRINT-27 W2: the shared helpers of the shape passes (OC014-017)
 * over the syntax-fact channel (oc/syn.h). The per-grammar node-kind
 * tables live in syn_tables.h; every entry there is verified against
 * the vendored node-types.json (scripts/verify_syn_tables.py). */
#ifndef OC_PASSES_SYN_UTIL_H
#define OC_PASSES_SYN_UTIL_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "oc/arena.h"
#include "oc/pass.h"
#include "oc/syn.h"

#include "syn_tables.h"

/* SPRINT-30 W4 dogfood: the repeated literals this file's gate named. */
static const char *const MSG_OUT_MEMORY_APPENDING_FINDING = "out of memory appending finding";

/* The go kinds the write-facts dispatch names twice; the OC036 gate
 * names the repetition, the constant owns the spelling. */
static const char *const KIND_GO_SHORT_VAR = "short_var_declaration";

/* The named child carrying `field`, or the invalid node. */
static inline oc_syn_node syn_child_field(oc_syn_node n, const char *field) {
    uint32_t cnt = oc_syn_children(n);
    for (uint32_t i = 0; i < cnt; i++) {
        const char *f = oc_syn_field(n, i);
        if (f && strcmp(f, field) == 0)
            return oc_syn_child(n, i);
    }
    return oc_syn_node_invalid();
}

/* The byte span between two nodes (the operator slot of an infix
 * node), trimmed of spaces/tabs/newlines. Returns the copied length,
 * 0 when the span is empty, over-long, or out of bounds. */
static inline size_t syn_trim_span(const char *src, uint32_t s, uint32_t e, char *out, size_t cap) {
    while (s < e && (src[s] == ' ' || src[s] == '\t' || src[s] == '\n'))
        s++;
    while (e > s && (src[e - 1] == ' ' || src[e - 1] == '\t' || src[e - 1] == '\n'))
        e--;
    if (e <= s || (size_t)(e - s) >= cap)
        return 0;
    memcpy(out, src + s, (size_t)(e - s));
    out[e - s] = '\0';
    return e - s;
}

static inline size_t syn_span_between(oc_syn_node a, oc_syn_node b, const oc_pass_ctx *ctx,
                                      char *out, size_t cap) {
    if (!ctx || !ctx->source || oc_syn_is_null(a) || oc_syn_is_null(b) || cap == 0)
        return 0;
    uint32_t s = oc_syn_end_byte(a), e = oc_syn_start_byte(b);
    if (e < s || e > ctx->source_len || e - s > 16)
        return 0;
    return syn_trim_span(ctx->source, s, e, out, cap);
}

/* The operator text BETWEEN the first two named children (every infix
 * grammar keeps the operator adjacent; anonymous tokens are invisible
 * to the named walk). Bounded at 8 chars; 0-length when absent. */
static inline size_t syn_infix_op(oc_syn_node n, const oc_pass_ctx *ctx, char *out, size_t cap) {
    if (oc_syn_children(n) < 2)
        return 0;
    return syn_span_between(oc_syn_child(n, 0), oc_syn_child(n, 1), ctx, out, cap);
}

/* In-place trim of trailing whitespace (the leading trim the caller
 * applies where it needs it). Returns the new length. */
static inline size_t syn_trim_tail(char *t, size_t len) {
    while (len &&
           (t[len - 1] == ' ' || t[len - 1] == '\t' || t[len - 1] == '\n' || t[len - 1] == '\r'))
        t[--len] = '\0';
    return len;
}

/* In-place strip of ONE matching outer paren pair (the spec's
 * "normalized operand text" for OC015). Returns the new length. */
static inline size_t syn_strip_parens(char *t, size_t len) {
    if (len > 2 && t[0] == '(' && t[len - 1] == ')') {
        /* strip only a MATCHING pair: depth must not reach zero before
         * the closing byte */
        int depth = 0, ok = 1;
        for (size_t i = 0; i < len; i++) {
            if (t[i] == '(')
                depth++;
            else if (t[i] == ')') {
                depth--;
                if (depth == 0 && i != len - 1) {
                    ok = 0;
                    break;
                }
            }
        }
        if (ok && depth == 0) {
            t[len - 1] = '\0';
            memmove(t, t + 1, len - 2);
            len -= 2;
        }
    }
    return len;
}

/* The node's source text, trimmed, one outer paren pair stripped. */
static inline char *syn_norm_text(oc_syn_node n, const oc_pass_ctx *ctx) {
    char *t = oc_syn_text(n, ctx->arena, ctx->source, ctx->source_len);
    if (!t)
        return NULL;
    size_t len = syn_trim_tail(t, strlen(t));
    size_t s = 0;
    while (s < len && (t[s] == ' ' || t[s] == '\t' || t[s] == '\n' || t[s] == '\r'))
        s++;
    if (s > 0) {
        memmove(t, t + s, len - s + 1);
        len -= s;
    }
    return syn_strip_parens(t, len) ? t : NULL;
}

/* The comment-kind children (every grammar names them with a
 * "comment" substring; tree-sitter keeps them as named sequence
 * members): never statements, never findings material. */
static inline int syn_is_comment(const char *k) {
    return strstr(k, "comment") != NULL;
}

/* One shape finding: anchored at the node's 1-based line and byte
 * column, file = the scanned file node's path (the OC001 anchor
 * discipline). Returns 0 on OOM (status set by the caller). */
static inline int syn_finding(const oc_pass_ctx *ctx, oc_status *st, const char *rule_id,
                              const char *rule_name, oc_syn_node n, const char *symbol,
                              const char *message) {
    const oc_node *file = &ctx->graph->nodes[ctx->file_id];
    oc_finding_spec spec;
    memset(&spec, 0, sizeof(spec));
    spec.rule_id = rule_id;
    spec.rule_name = rule_name;
    spec.severity = OC_SEV_WARN;
    spec.file = file->path;
    spec.line = oc_syn_finding_line(n);
    spec.col = (size_t)oc_syn_col(n) + 1;
    spec.end_line = spec.line;
    spec.symbol = symbol;
    spec.message = message;
    if (!oc_findings_push(ctx->out, ctx->arena, &spec)) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_APPENDING_FINDING);
        return 0;
    }
    return 1;
}

/* The shared DFS of the shape passes: one walk, one comment skip, one
 * OOM discipline; the per-rule decisions live in the visit callback
 * (0 = OOM abort, 1 = continue). The duplication gate caught the
 * first draft repeating this loop in all four passes. */
typedef int (*syn_node_visit)(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                              oc_syn_node n, void *ud);

static inline int syn_walk(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                           syn_node_visit visit, void *ud) {
    if (oc_syn_is_null(n) || syn_is_comment(oc_syn_kind(n)))
        return 1;
    if (!visit(ctx, st, L, n, ud))
        return 0;
    uint32_t cnt = oc_syn_children(n);
    for (uint32_t i = 0; i < cnt; i++)
        if (!syn_walk(ctx, st, L, oc_syn_child(n, i), visit, ud))
            return 0;
    return 1;
}

/* The shared run body: no tree (unclean parse / no backend) and no
 * table row both produce nothing -- no input, no guess. */
static inline oc_code syn_run_shape(const oc_pass_ctx *ctx, oc_status *st, const char *grammar,
                                    syn_node_visit visit, void *ud) {
    if (!ctx->syn || !ctx->pack)
        return OC_OK;
    const syn_lang *L = syn_lang_for(grammar);
    if (!L)
        return OC_OK;
    if (!syn_walk(ctx, st, L, oc_syn_root(ctx->syn), visit, ud)) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_APPENDING_FINDING);
        return OC_ERR_ALLOC;
    }
    oc_status_clear(st);
    return OC_OK;
}

/* ------------------------------------------------------- SPRINT-27 W5 */
/* The doc-gap machinery shared by OC020 and OC021: the decorator map
 * (the only transparent lines between a doc block and its definition),
 * the gap walk itself, the contiguous doc-segment collector, the
 * bounded subtree kind search and the whole-identifier word scan.
 *
 * The gap contract: walking UP from the line above the definition,
 * decorator/attribute lines are transparent; the first other line must
 * END a comment for the doc claim to hold. A blank line breaks the
 * claim (the detached-doc boundary: a comment separated from the
 * definition by a blank line is not its doc block). Languages whose
 * annotations parse INSIDE the definition node (java, c-sharp, kotlin,
 * swift) need no decorator entries -- the recorded def line already
 * includes the annotation lines, so the strict walk is exact. */
#define SYN_DECOR_MAX 256
#define SYN_DEF_MAX   1024

typedef struct syn_decor_span {
    uint32_t start, end; /* 1-based inclusive lines */
} syn_decor_span;

typedef struct syn_decor_map {
    syn_decor_span spans[SYN_DECOR_MAX];
    size_t n;
} syn_decor_map;

/* The byte span of one decorator node folded to an inclusive line
 * range; rows past the budget are dropped (the bounded-collector
 * discipline). */
static inline void syn_decor_record(syn_decor_map *m, const oc_pass_ctx *ctx, oc_syn_node n) {
    if (m->n >= SYN_DECOR_MAX)
        return;
    uint32_t s = oc_syn_start_byte(n), e = oc_syn_end_byte(n);
    if (!ctx->source || e < s || e > ctx->source_len)
        return;
    uint32_t lines = 1;
    for (uint32_t i = s; i < e; i++)
        if (ctx->source[i] == '\n')
            lines++;
    m->spans[m->n].start = oc_syn_line(n) + 1;
    m->spans[m->n].end = m->spans[m->n].start + lines - 1;
    m->n++;
}

static inline int syn_line_is_decor(const syn_decor_map *m, uint32_t line) {
    for (size_t i = 0; i < m->n; i++)
        if (line >= m->spans[i].start && line <= m->spans[i].end)
            return 1;
    return 0;
}

/* The one-walk collector of OC021: the funcs-kind definition lines and
 * the decorator spans, both budgeted. */
typedef struct syn_def_map {
    syn_decor_map decors;
    uint32_t lines[SYN_DEF_MAX];
    size_t n_defs;
} syn_def_map;

static inline int syn_def_collect(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                  oc_syn_node n, void *ud) {
    (void)st;
    syn_def_map *d = ud;
    const char *k = oc_syn_kind(n);
    if (d->n_defs < SYN_DEF_MAX && syn_kind_in(k, L->funcs))
        d->lines[d->n_defs++] = oc_syn_finding_line(n);
    if (syn_kind_in(k, L->decorators))
        syn_decor_record(&d->decors, ctx, n);
    return 1;
}

static inline int syn_def_has_line(const syn_def_map *d, size_t line) {
    for (size_t i = 0; i < d->n_defs; i++)
        if (d->lines[i] == (uint32_t)line)
            return 1;
    return 0;
}

/* The comment-end index: one pass over the doc channel, built once per
 * pass run (the end line of every comment record; a multi-line block
 * comment ends where its text's last newline leaves it). A file
 * without comments builds an empty index -- every doc claim misses. */
typedef struct syn_doc_index {
    uint32_t *ends; /* arena-owned, one per comment record */
    size_t n;
} syn_doc_index;

static inline void syn_doc_index_build(const oc_pass_ctx *ctx, void *arena, syn_doc_index *ix) {
    ix->ends = NULL;
    ix->n = 0;
    if (!ctx->doc || ctx->doc->n_comments == 0)
        return;
    ix->ends = oc_arena_alloc(arena, ctx->doc->n_comments * sizeof(*ix->ends));
    if (!ix->ends)
        return; /* the OOM shape is an empty index: no doc claims (the pass keeps going) */
    for (size_t i = 0; i < ctx->doc->n_comments; i++) {
        const oc_comment *c = &ctx->doc->comments[i];
        uint32_t nl = 0;
        for (size_t j = 0; c->text && j < c->len; j++)
            if (c->text[j] == '\n')
                nl++;
        ix->ends[i] = (uint32_t)c->line + nl;
    }
    ix->n = ctx->doc->n_comments;
}

static inline int syn_line_ends_comment(const syn_doc_index *ix, uint32_t line) {
    for (size_t i = 0; i < ix->n; i++)
        if (ix->ends[i] == line)
            return 1;
    return 0;
}

/* The decorator-stack walk: the transparent steps above `anchor` (the
 * budget covers any honest decorator stack; deeper stacks read as
 * detached -- deterministic either way). Returns the first line the
 * doc claim must land on, 0 when the budget runs out. */
static inline uint32_t syn_gap_anchor(const syn_decor_map *m, uint32_t def_line) {
    if (def_line < 2)
        return 0;
    uint32_t line = def_line - 1;
    for (int steps = 0; line >= 1 && syn_line_is_decor(m, line); steps++) {
        if (steps >= 8)
            return 0;
        line--;
    }
    return line;
}

/* The doc-gap verdict for a definition on `def_line` (1-based): the
 * first non-decorator line above the definition must END a comment. A
 * blank line breaks the claim -- the detached-doc boundary (a comment
 * separated from its definition is not its doc block). */
static inline int syn_doc_above(const oc_pass_ctx *ctx, const syn_decor_map *m,
                                const syn_doc_index *ix, uint32_t def_line) {
    if (!ctx->doc)
        return 0;
    uint32_t anchor = syn_gap_anchor(m, def_line);
    return anchor >= 1 && syn_line_ends_comment(ix, anchor);
}

/* One doc segment: the comment record (or the python docstring's
 * fallback, whose text/start ride the same fields). */
typedef struct syn_doc_seg {
    const char *text;
    size_t len;
    uint32_t line, col; /* 1-based start of `text` */
} syn_doc_seg;

/* The contiguous doc segments ABOVE `def_line`: the gap walk finds the
 * line the doc must end on; the chain then extends upward while
 * further comment records end exactly one line higher (the
 * line-comment run shape; a blank line breaks the chain, the
 * detached-doc boundary). Returns the segment count (capped at `max`). */
static inline size_t syn_doc_segments(const oc_pass_ctx *ctx, const syn_decor_map *m,
                                      const syn_doc_index *ix, uint32_t def_line, syn_doc_seg *out,
                                      size_t max) {
    if (!ctx->doc)
        return 0;
    uint32_t anchor = syn_gap_anchor(m, def_line);
    if (anchor < 1 || !syn_line_ends_comment(ix, anchor))
        return 0;
    size_t n = 0;
    for (size_t i = 0; i < ix->n && n < max; i++) {
        if (ix->ends[i] != anchor)
            continue;
        const oc_comment *c = &ctx->doc->comments[i];
        out[n].text = c->text;
        out[n].len = c->len;
        out[n].line = (uint32_t)c->line;
        out[n].col = (uint32_t)c->col;
        n++;
        if (c->line < 2)
            break;
        anchor = (uint32_t)c->line - 1;
        if (!syn_line_ends_comment(ix, anchor))
            break;
    }
    return n;
}

/* ------------------------------------------------------- SPRINT-27 W6 */
/* The depth-carrying walk shared by the size passes (OC022/OC024).
 * Entering a `nests` kind raises the depth for everything below it;
 * entering a `breaks` kind adds the flat chain break without raising
 * depth (both decided by the VISITOR, which sees the node and the
 * depth it sits AT -- a nests-kind node at depth d opens level d+1,
 * which is the number OC022 compares against the maximum). A nested
 * funcs-kind definition stops the walk: the inner function owns its
 * control flow (the named-def boundary; closure bodies count inward,
 * the Ruby-blocks precedent). Comments are invisible, as everywhere in
 * the syn walk. 0 from the visitor aborts (OOM).
 *
 * The funcs-kind stop applies only BELOW the root (depth > 0): every
 * walk starts AT a definition, which is itself a funcs kind -- the
 * W6 gate caught the first draft stopping right there, scoring every
 * function as its own empty walk. A nested named definition always
 * sits at depth >= 1 (every grammar wraps the body), so the root is
 * the only depth-0 definition the walk ever sees. */
typedef int (*syn_depth_visit)(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                               oc_syn_node n, uint32_t depth, const char *seq_op, void *ud);

/* The logical-operator text of an infix node: read from the span
 * BETWEEN the first and the last named child (uniform over the
 * grammars that spell the operator as an anonymous token -- js/c/go --
 * and the ones that name it -- scala's operator_identifier). Bounded at
 * 8 chars; 0-length when the shape is not infix. */
static inline size_t syn_log_op(oc_syn_node n, const oc_pass_ctx *ctx, char *out, size_t cap) {
    uint32_t cnt = oc_syn_children(n);
    if (cnt < 2 || !ctx || !ctx->source)
        return 0;
    uint32_t s = oc_syn_end_byte(oc_syn_child(n, 0));
    uint32_t e = oc_syn_start_byte(oc_syn_child(n, cnt - 1));
    if (e < s || e > ctx->source_len || e - s > 16)
        return 0;
    return syn_trim_span(ctx->source, s, e, out, cap);
}

/* The sequence operator the children inherit: this node's counted
 * operator when it is a logical node (opening or continuing a run),
 * "" for every other node (a non-logical step clears the run). */
static inline void syn_seq_below(oc_syn_node n, const oc_pass_ctx *ctx, const syn_lang *L,
                                 const char *seq_op, char *out, size_t cap) {
    (void)seq_op;
    out[0] = '\0';
    if (!syn_kind_in(oc_syn_kind(n), L->logicals))
        return;
    char op[9];
    if (!syn_log_op(n, ctx, op, sizeof(op)) || strlen(op) >= cap)
        return;
    snprintf(out, cap, "%s", op);
}

/* `seq_op` rides the walk for the logical-operator sequences: it names
 * the operator of the ENCLOSING logical run ("" outside any). A logical
 * node whose operator differs from `seq_op` opens a new sequence (the
 * chain break); a run of the same operator scores once -- the spec's
 * "chain break" wording, Sonar's sequence semantics. A non-logical
 * step clears the run (separate conditions are separate sequences).
 *
 * `chain_depth` rides the walk for the ELSE-IF chains: the C family
 * parses a chain as NESTED if_statements (each link's else_clause
 * wraps the next if), so the plain nesting increment would compound
 * per link -- the spec scores a chain break FLAT. A breaks-kind node
 * re-opens the chain at its enclosing construct's depth, so every
 * link scores +1+chain_depth -- linear in the chain length. */
static inline int syn_walk_depth(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                 oc_syn_node n, uint32_t depth, uint32_t chain_depth,
                                 const char *seq_op, syn_depth_visit visit, void *ud) {
    if (oc_syn_is_null(n))
        return 1;
    const char *k = oc_syn_kind(n);
    if (syn_is_comment(k))
        return 1;
    if (!visit(ctx, st, L, n, depth, seq_op, ud))
        return 0;
    if (depth > 0 && syn_kind_in(k, L->funcs))
        return 1; /* the nested definition: its own walk owns the inside */
    char below[16] = "";
    syn_seq_below(n, ctx, L, seq_op, below, sizeof(below));
    int is_breaks = syn_kind_in(k, L->breaks) != 0;
    int is_nests = syn_kind_in(k, L->nests) != 0;
    /* a breaks-kind node re-opens the else-if chain at the depth its
     * enclosing construct sits at (the links score linearly, the spec's
     * flat chain break); every other node descends at its own nesting
     * level, and a nests-kind node hands its children the chain level
     * it sits AT (the pre-increment depth). */
    uint32_t child_depth = is_breaks ? chain_depth : (depth + (is_nests ? 1u : 0u));
    uint32_t child_chain = (is_nests && !is_breaks) ? depth : chain_depth;
    uint32_t cnt = oc_syn_children(n);
    for (uint32_t i = 0; i < cnt; i++)
        if (!syn_walk_depth(ctx, st, L, oc_syn_child(n, i), child_depth, child_chain, below, visit,
                            ud))
            return 0;
    return 1;
}

/* The parameter-list node of one function definition: among every
 * paramlist-kind node in the bounded subtree, the one with the
 * SMALLEST start byte (the declaration's own -- the signature precedes
 * the body, and a function-pointer-return declarator's return-type
 * list sits later in the source; the c_own_param_list discipline of
 * the signature channel, expressed in syn terms). The invalid node
 * when the grammar wraps no list. */
static inline oc_syn_node syn_own_paramlist(oc_syn_node fn, const char *kind) {
    if (oc_syn_is_null(fn) || !kind)
        return oc_syn_node_invalid();
    oc_syn_node best = oc_syn_node_invalid();
    uint32_t best_start = 0;
    oc_syn_node stack[128];
    size_t sp = 0;
    stack[sp++] = fn;
    while (sp) {
        oc_syn_node n = stack[--sp];
        if (oc_syn_is_null(n))
            continue;
        const char *k = oc_syn_kind(n);
        if (syn_is_comment(k))
            continue;
        if (k && strcmp(k, kind) == 0) {
            uint32_t start = oc_syn_start_byte(n);
            if (oc_syn_is_null(best) || start < best_start) {
                best = n;
                best_start = start;
            }
            continue; /* a param list never nests inside another */
        }
        if (sp + oc_syn_children(n) <= 128) {
            uint32_t cnt = oc_syn_children(n);
            for (uint32_t i = cnt; i > 0 && sp < 128; i--)
                stack[sp++] = oc_syn_child(n, i - 1);
        }
    }
    return best;
}

/* The parameter count of a list node: the named children (commas and
 * parens are anonymous tokens; comments are invisible). */
static inline uint32_t syn_param_count(oc_syn_node list) {
    uint32_t cnt = oc_syn_children(list);
    uint32_t n = 0;
    for (uint32_t i = 0; i < cnt; i++)
        if (!syn_is_comment(oc_syn_kind(oc_syn_child(list, i))))
            n++;
    return n;
}

/* One finding anchored at an EXPLICIT 1-based line/col (the doc passes'
 * shared emit; the node-anchored shape passes use syn_finding instead).
 * The anchor rides one struct (the OC023 discipline applies to the
 * engine's own helpers): where the finding points and what it names.
 * Returns 0 on OOM (status set). */
typedef struct syn_loc {
    size_t line, col, end_line;
    const char *symbol;
} syn_loc;

static inline int syn_finding_at(const oc_pass_ctx *ctx, oc_status *st, const char *rule_id,
                                 const char *rule_name, oc_severity sev, const syn_loc *at,
                                 const char *message) {
    oc_finding_spec spec;
    memset(&spec, 0, sizeof(spec));
    spec.rule_id = rule_id;
    spec.rule_name = rule_name;
    spec.severity = sev;
    spec.file = ctx->graph->nodes[ctx->file_id].path;
    spec.line = at->line;
    spec.col = at->col;
    spec.end_line = at->end_line;
    spec.symbol = at->symbol;
    spec.message = message;
    if (!oc_findings_push(ctx->out, ctx->arena, &spec)) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_APPENDING_FINDING);
        return 0;
    }
    return 1;
}

/* The first node of kind `kind` in the subtree (comments invisible, as
 * everywhere in the syn walk), children in order. Bounded depth (the
 * parse-time depth guard bounds the tree; 16 covers every grammar's
 * definition -> parameter-list distance with margin). The invalid node
 * when absent. */
static inline oc_syn_node syn_find_kind_d(oc_syn_node n, const char *kind, int depth) {
    if (oc_syn_is_null(n) || depth <= 0)
        return oc_syn_node_invalid();
    const char *k = oc_syn_kind(n);
    if (k && strcmp(k, kind) == 0)
        return n;
    if (syn_is_comment(k))
        return oc_syn_node_invalid();
    uint32_t cnt = oc_syn_children(n);
    for (uint32_t i = 0; i < cnt; i++) {
        oc_syn_node hit = syn_find_kind_d(oc_syn_child(n, i), kind, depth - 1);
        if (!oc_syn_is_null(hit))
            return hit;
    }
    return oc_syn_node_invalid();
}

static inline oc_syn_node syn_find_kind(oc_syn_node root, const char *kind) {
    return syn_find_kind_d(root, kind, 16);
}

/* The python docstring of a function definition: the body's FIRST
 * statement when it is a bare string (the language's own doc
 * convention, which lives INSIDE the definition -- a string elsewhere
 * in the body is data, not the doc). The invalid node when absent. */
static inline oc_syn_node syn_py_docstring(oc_syn_node fn) {
    oc_syn_node body = syn_child_field(fn, "body");
    if (oc_syn_is_null(body) || !oc_syn_children(body))
        return oc_syn_node_invalid();
    oc_syn_node first = oc_syn_child(body, 0);
    const char *k = oc_syn_kind(first);
    if (k && strcmp(k, "string") == 0)
        return first;
    if (k && strcmp(k, "expression_statement") == 0 && oc_syn_children(first) &&
        strcmp(oc_syn_kind(oc_syn_child(first, 0)), "string") == 0)
        return oc_syn_child(first, 0);
    return oc_syn_node_invalid();
}

static inline int syn_is_ident(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* 1 when `word` appears in `text` as a WHOLE identifier (every
 * neighbouring byte outside the identifier alphabet). This is the
 * doc-param/signature agreement check: a type word shared by chance
 * keeps a correct doc quiet (the false-negative direction is safe), a
 * renamed parameter provably absent fires. */
static inline int syn_word_in(const char *text, const char *word) {
    size_t wl = strlen(word);
    if (!wl || !text)
        return 0;
    for (const char *p = text; (p = strstr(p, word)) != NULL; p++) {
        int left_ok = (p == text) || !syn_is_ident(p[-1]);
        int right_ok = !p[wl] || !syn_is_ident(p[wl]);
        if (left_ok && right_ok)
            return 1;
    }
    return 0;
}

/* ------------------------------------------------------- SPRINT-30 W2 */
/* The operator text of a comparison/logical node: the span between the
 * first and the last named child when the operator is an anonymous
 * token (c, js, go, kotlin, python -- the common shape), or the
 * interior named operator child's own text (scala's
 * operator_identifier, ruby's operator). Bounded at 8 chars; 0-length
 * when neither shape fits. */
static inline size_t syn_bin_op(oc_syn_node n, const oc_pass_ctx *ctx, char *out, size_t cap) {
    uint32_t cnt = oc_syn_children(n);
    if (cnt >= 3 && ctx && ctx->source) {
        for (uint32_t i = 1; i + 1 < cnt; i++) {
            oc_syn_node mid = oc_syn_child(n, i);
            const char *mk = oc_syn_kind(mid);
            if (mk && strstr(mk, "operator")) {
                uint32_t s = oc_syn_start_byte(mid), e = oc_syn_end_byte(mid);
                if (e >= s && e <= ctx->source_len)
                    return syn_trim_span(ctx->source, s, e, out, cap);
            }
        }
    }
    return syn_log_op(n, ctx, out, cap);
}

/* The two OPERANDS of a comparison/logical node: the first and the
 * last named child (a named operator child always sits BETWEEN the
 * operands -- scala, ruby -- so first/last are operands in every
 * grammar). 0 when the node holds fewer than two named children. */
static inline int syn_bin_operands(oc_syn_node n, oc_syn_node *left, oc_syn_node *right) {
    uint32_t cnt = oc_syn_children(n);
    if (cnt < 2)
        return 0;
    *left = oc_syn_child(n, 0);
    *right = oc_syn_child(n, cnt - 1);
    return 1;
}

/* The exponent shape of a float literal: the hex-float 'p'/'P' when
 * the text is a hex literal, otherwise a decimal 'e'/'E' followed by a
 * digit or a sign. (The '.' check lives in syn_text_is_float.) */
static inline int syn_has_float_exp(const char *t) {
    int hex = t[0] == '0' && (t[1] == 'x' || t[1] == 'X');
    for (const char *p = t; *p; p++) {
        if (hex) {
            if (*p == 'p' || *p == 'P')
                return 1;
            continue;
        }
        if ((*p == 'e' || *p == 'E') &&
            ((p[1] >= '0' && p[1] <= '9') || p[1] == '+' || p[1] == '-'))
            return 1;
    }
    return 0;
}

/* The f/F float suffix directly after a digit (1e5f, 1.0F). */
static inline int syn_has_float_suffix(const char *t) {
    for (const char *p = t + 1; *p; p++)
        if ((*p == 'f' || *p == 'F') && p[-1] >= '0' && p[-1] <= '9')
            return 1;
    return 0;
}

/* 1 when the literal TEXT is a float literal: a '.', a hex-float 'p'
 * exponent, a decimal exponent, or an f/F suffix directly after a
 * digit. Text-only and deterministic (the shared number kinds --
 * c/cpp's number_literal, the js family's number -- carry integers and
 * floats in one node kind, so the shape of the text is the fact). */
static inline int syn_text_is_float(const char *t) {
    if (!t || !*t)
        return 0;
    if (strchr(t, '.'))
        return 1;
    return syn_has_float_exp(t) || syn_has_float_suffix(t);
}

/* 1 when `op` is one of the `n` spellings in `set` (the comparison-
 * tier operator match, shared by OC025 and OC028). */
static inline int syn_op_in(const char *op, const char *const *set, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (strcmp(op, set[i]) == 0)
            return 1;
    return 0;
}

/* The operand node of a comparison whose side is a float literal: the
 * kind must be the row's float kind AND the text must classify as a
 * float (the double gate keeps a shared kind's integer honest and a
 * distinct kind's text honest). */
static inline int syn_is_float_operand(oc_syn_node n, const syn_lang *L, const oc_pass_ctx *ctx) {
    if (!syn_kind_in(oc_syn_kind(n), L->floats))
        return 0;
    char *t = oc_syn_text(n, ctx->arena, ctx->source, ctx->source_len);
    return syn_text_is_float(t);
}

/* Every parenthesized wrapper stripped (bounded): the if's own parens
 * and any extra pairs are syntax -- the literal fact sits underneath
 * all of them. Returns the innermost non-wrapper node (or `n`). */
static inline oc_syn_node syn_unwrap_parens(oc_syn_node n) {
    int guard = 0;
    while (!oc_syn_is_null(n) && strcmp(oc_syn_kind(n), "parenthesized_expression") == 0 &&
           oc_syn_children(n) && guard++ < 8)
        n = oc_syn_child(n, 0);
    return n;
}

/* The condition EXPRESSION of an if/elif node: the row's condition
 * field (or the first named child where the grammar names none), the
 * cpp condition_clause unwrapped, and every parenthesized wrapper
 * stripped. */
static inline oc_syn_node syn_cond_node(const syn_lang *L, oc_syn_node stmt) {
    oc_syn_node cond = L->cond_field
                           ? syn_child_field(stmt, L->cond_field)
                           : (oc_syn_children(stmt) ? oc_syn_child(stmt, 0)
                                                    : oc_syn_node_invalid());
    if (oc_syn_is_null(cond))
        return cond;
    if (strcmp(oc_syn_kind(cond), "condition_clause") == 0)
        cond = syn_child_field(cond, "value");
    return syn_unwrap_parens(cond);
}

/* The two RESULT branches of a ternary node (`ternaries` kind): the
 * field ladder covers the grammar facts -- consequence/alternative
 * (c, cpp, the js family, java, php, c-sharp), if_true/if_false
 * (swift), body/alternative (php's older shape), and the field-less
 * python conditional_expression whose SOURCE order is
 * [consequence, condition, alternative] (positions 0 and 2; the
 * middle child is the condition). The invalid node on any other
 * shape: no guess. */
static inline int syn_tern_branches(oc_syn_node n, oc_syn_node *t, oc_syn_node *f) {
    static const char *const TRUE_FIELDS[] = {"consequence", "if_true", "body"};
    static const char *const FALSE_FIELDS[] = {"alternative", "if_false", "alternative"};
    for (size_t i = 0; i < 3; i++) {
        *t = syn_child_field(n, TRUE_FIELDS[i]);
        *f = syn_child_field(n, FALSE_FIELDS[i]);
        if (!oc_syn_is_null(*t) && !oc_syn_is_null(*f))
            return 1;
    }
    if (oc_syn_children(n) == 3) {
        *t = oc_syn_child(n, 0);
        *f = oc_syn_child(n, 2);
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------- SPRINT-30 W4 */
/* The scope tier: per-function declaration/identifier collection with
 * bounded budgets (the engine's parse-time depth guard bounds the
 * trees; the budgets bound the VECTORS -- an overflow function is
 * skipped whole, the fail-safe direction being a missed finding, never
 * a wrong one). The name extraction is per-grammar-fact and lives in
 * syn_decl_names below; the walk itself is the one Container/decl/
 * identifier pass both scope rules consume. */

#define SYN_SCOPE_MAX_DECLS  512
#define SYN_SCOPE_MAX_IDENTS 2048
#define SYN_SCOPE_MAX_BLOCKS 256
#define SYN_DECL_NAMES_MAX   16

typedef struct syn_scope_decl {
    oc_syn_node node;     /* the declaration (anchoring uses the name) */
    oc_syn_node name;     /* the declared-name identifier node */
    const char *text;     /* the name's source text (arena-owned) */
    uint32_t end_byte;    /* mentions must START after this byte */
    uint32_t block;       /* the directly-enclosing container id */
} syn_scope_decl;

typedef struct syn_scope_ident {
    const char *text;
    uint32_t start_byte;
} syn_scope_ident;

typedef struct syn_scope_fn {
    syn_scope_decl decls[SYN_SCOPE_MAX_DECLS];
    size_t n_decls;
    syn_scope_ident idents[SYN_SCOPE_MAX_IDENTS];
    size_t n_idents;
    uint32_t parent[SYN_SCOPE_MAX_BLOCKS]; /* block -> enclosing block (0 = function root) */
    uint32_t n_blocks;
    int overflow; /* any budget tripped: the function is skipped whole */
} syn_scope_fn;

/* The bottom identifier of a declarator subtree (bounded DFS; the
 * c/cpp declarator chain: pointer/array/function/parenthesized
 * declarators descend, the first exact `identifier` names the
 * declared entity). The invalid node when none. */
static inline oc_syn_node syn_declarator_bottom(oc_syn_node n, int depth) {
    if (oc_syn_is_null(n) || depth <= 0)
        return oc_syn_node_invalid();
    if (strcmp(oc_syn_kind(n), "identifier") == 0)
        return n;
    if (syn_is_comment(oc_syn_kind(n)))
        return oc_syn_node_invalid();
    uint32_t cnt = oc_syn_children(n);
    for (uint32_t i = 0; i < cnt; i++) {
        oc_syn_node hit = syn_declarator_bottom(oc_syn_child(n, i), depth - 1);
        if (!oc_syn_is_null(hit))
            return hit;
    }
    return oc_syn_node_invalid();
}

static inline int syn_scope_push_decl(syn_scope_fn *out, oc_syn_node decl, oc_syn_node name,
                                      const oc_pass_ctx *ctx) {
    if (out->n_decls >= SYN_SCOPE_MAX_DECLS) {
        out->overflow = 1;
        return 1;
    }
    char *t = oc_syn_text(name, ctx->arena, ctx->source, ctx->source_len);
    if (!t)
        return 1;
    syn_scope_decl *d = &out->decls[out->n_decls++];
    d->node = decl;
    d->name = name;
    d->text = t;
    d->end_byte = oc_syn_end_byte(decl);
    d->block = out->n_blocks ? out->n_blocks - 1 : 0;
    return 1;
}

static inline void syn_scope_push_ident(syn_scope_fn *out, oc_syn_node n, const oc_pass_ctx *ctx) {
    if (out->n_idents >= SYN_SCOPE_MAX_IDENTS) {
        out->overflow = 1;
        return;
    }
    char *t = oc_syn_text(n, ctx->arena, ctx->source, ctx->source_len);
    if (!t)
        return;
    syn_scope_ident *id = &out->idents[out->n_idents++];
    id->text = t;
    id->start_byte = oc_syn_start_byte(n);
}

/* The bounded descendant collector: every node matching the mode --
 * an exact kind name when `kind` is set, otherwise the row's
 * identifier set (comments invisible, budgeted stack). The two thin
 * wrappers below keep the call sites readable. */
static inline size_t syn_collect_nodes(oc_syn_node root, const syn_lang *L, const char *kind,
                                       oc_syn_node *out, size_t max) {
    oc_syn_node stack[64];
    size_t sp = 0, cnt = 0;
    stack[sp++] = root;
    while (sp && cnt < max) {
        oc_syn_node c = stack[--sp];
        if (oc_syn_is_null(c))
            continue;
        if (syn_is_comment(oc_syn_kind(c)))
            continue;
        int hit = kind ? strcmp(oc_syn_kind(c), kind) == 0
                       : syn_kind_in(oc_syn_kind(c), L->idents);
        if (hit) {
            out[cnt++] = c;
            continue;
        }
        uint32_t ch = oc_syn_children(c);
        if (sp + ch <= 64)
            for (uint32_t i = 0; i < ch; i++)
                stack[sp++] = oc_syn_child(c, i);
    }
    return cnt;
}

static inline size_t syn_collect_kind(oc_syn_node root, const char *kind, oc_syn_node *out,
                                      size_t max) {
    return syn_collect_nodes(root, NULL, kind, out, max);
}

static inline size_t syn_collect_idents(const syn_lang *L, oc_syn_node root, oc_syn_node *out,
                                        size_t max) {
    return syn_collect_nodes(root, L, NULL, out, max);
}

/* Rule 1: the `name` FIELD grammars (variable_declarator, var_spec,
 * the swift property_declaration): the field node when it IS a name. */
static inline size_t syn_decl_names_field(const syn_lang *L, oc_syn_node n, oc_syn_node *out,
                                          size_t max) {
    (void)max;
    oc_syn_node nm = syn_child_field(n, "name");
    if (!oc_syn_is_null(nm) && syn_kind_in(oc_syn_kind(nm), L->idents)) {
        out[0] = nm;
        return 1;
    }
    return 0;
}

/* Rule 2: the declarator-child shapes (the js family's
 * variable_declaration/lexical_declaration, java's
 * local_variable_declaration): each variable_declarator child carries
 * the name field. */
static inline size_t syn_decl_names_declarators(oc_syn_node n, oc_syn_node *out, size_t max) {
    size_t cnt = 0;
    oc_syn_node decls[SYN_DECL_NAMES_MAX];
    size_t nd = syn_collect_kind(n, "variable_declarator", decls, SYN_DECL_NAMES_MAX);
    for (size_t i = 0; i < nd && cnt < max; i++) {
        oc_syn_node dn = syn_child_field(decls[i], "name");
        if (!oc_syn_is_null(dn))
            out[cnt++] = dn;
    }
    return cnt;
}

/* Rule 3: go -- the short-var left list names identifiers; the
 * var_declaration descends to its var_specs. */
static inline size_t syn_decl_names_go(const syn_lang *L, oc_syn_node n, oc_syn_node *out,
                                       size_t max) {
    const char *k = oc_syn_kind(n);
    size_t cnt = 0;
    if (strcmp(k, KIND_GO_SHORT_VAR) == 0) {
        oc_syn_node left = syn_child_field(n, "left");
        if (oc_syn_is_null(left))
            return cnt;
        uint32_t ch = oc_syn_children(left);
        for (uint32_t i = 0; i < ch && cnt < max; i++) {
            oc_syn_node c = oc_syn_child(left, i);
            if (syn_kind_in(oc_syn_kind(c), L->idents))
                out[cnt++] = c;
        }
        return cnt;
    }
    oc_syn_node specs[SYN_DECL_NAMES_MAX];
    size_t ns = syn_collect_kind(n, "var_spec", specs, SYN_DECL_NAMES_MAX);
    for (size_t i = 0; i < ns && cnt < max; i++) {
        oc_syn_node dn = syn_child_field(specs[i], "name");
        if (!oc_syn_is_null(dn))
            out[cnt++] = dn;
    }
    return cnt;
}

/* Rule 4: the assignment-left grammars (python/php/ruby): the left is
 * a NAME (a declaration) or a pattern container of names; an
 * attribute/subscript target is a WRITE, not a declaration. */
static inline size_t syn_decl_names_assign_left(const syn_lang *L, oc_syn_node n, oc_syn_node *out,
                                                size_t max) {
    oc_syn_node left = syn_child_field(n, "left");
    if (oc_syn_is_null(left))
        return 0;
    if (syn_kind_in(oc_syn_kind(left), L->idents)) {
        out[0] = left;
        return 1;
    }
    return syn_collect_idents(L, left, out, max);
}

/* Rule 5: the pattern-field grammars (rust let, scala val/var): the
 * pattern is a name or a pattern subtree whose identifiers are the
 * declared names. */
static inline size_t syn_decl_names_pattern(const syn_lang *L, oc_syn_node n, oc_syn_node *out,
                                            size_t max) {
    oc_syn_node pat = syn_child_field(n, "pattern");
    if (oc_syn_is_null(pat))
        return 0;
    if (syn_kind_in(oc_syn_kind(pat), L->idents)) {
        out[0] = pat;
        return 1;
    }
    return syn_collect_idents(L, pat, out, max);
}

/* Rule 6: kotlin -- the name is the simple_identifier AFTER the
 * binding pattern kind (a destructuring pattern carries none). */
static inline size_t syn_decl_names_kotlin(const syn_lang *L, oc_syn_node n, oc_syn_node *out,
                                           size_t max) {
    uint32_t ch = oc_syn_children(n);
    size_t cnt = 0;
    int seen_binding = 0;
    for (uint32_t i = 0; i < ch && cnt < max; i++) {
        oc_syn_node c = oc_syn_child(n, i);
        const char *ck = oc_syn_kind(c);
        if (strcmp(ck, "binding_pattern_kind") == 0) {
            seen_binding = 1;
            continue;
        }
        if (seen_binding && syn_kind_in(ck, L->idents)) {
            out[cnt++] = c;
            break;
        }
    }
    return cnt;
}

/* Rule 7: c/cpp -- the declarator children descend to their bottom
 * identifier (the pack's own symbol discipline). */
static inline size_t syn_decl_names_c(oc_syn_node n, oc_syn_node *out, size_t max) {
    size_t cnt = 0;
    uint32_t ch = oc_syn_children(n);
    for (uint32_t i = 0; i < ch && cnt < max; i++) {
        oc_syn_node c = oc_syn_child(n, i);
        if (strstr(oc_syn_kind(c), "declarator") == NULL)
            continue;
        oc_syn_node dn = syn_declarator_bottom(c, 12);
        if (!oc_syn_is_null(dn))
            out[cnt++] = dn;
    }
    return cnt;
}

/* The declared-name NODES of one declaration: the per-grammar family
 * dispatch (each rule above is a grammar fact, verified against the
 * vendored node-types.json). */
static inline size_t syn_decl_names(const syn_lang *L, oc_syn_node n, oc_syn_node *out,
                                    size_t max) {
    const char *k = oc_syn_kind(n);
    if (!oc_syn_is_null(syn_child_field(n, "name")))
        return syn_decl_names_field(L, n, out, max);
    if (strcmp(k, "variable_declaration") == 0 || strcmp(k, "lexical_declaration") == 0 ||
        strcmp(k, "local_variable_declaration") == 0)
        return syn_decl_names_declarators(n, out, max);
    if (strcmp(k, KIND_GO_SHORT_VAR) == 0 || strcmp(k, "var_declaration") == 0)
        return syn_decl_names_go(L, n, out, max);
    if (strcmp(k, "assignment") == 0 || strcmp(k, "assignment_expression") == 0)
        return syn_decl_names_assign_left(L, n, out, max);
    if (strcmp(k, "let_declaration") == 0 || strcmp(k, "val_definition") == 0 ||
        strcmp(k, "var_definition") == 0)
        return syn_decl_names_pattern(L, n, out, max);
    if (strcmp(k, "property_declaration") == 0)
        return syn_decl_names_kotlin(L, n, out, max);
    if (strcmp(k, "declaration") == 0)
        return syn_decl_names_c(n, out, max);
    return 0;
}

/* The per-node scope record: declarations extract their names, the
 * row's identifier kind records a mention. */
static inline int syn_scope_record(const oc_pass_ctx *ctx, const syn_lang *L, oc_syn_node n,
                                   syn_scope_fn *out) {
    if (syn_kind_in(oc_syn_kind(n), L->decls)) {
        oc_syn_node names[SYN_DECL_NAMES_MAX];
        size_t nn = syn_decl_names(L, n, names, SYN_DECL_NAMES_MAX);
        for (size_t i = 0; i < nn; i++)
            if (!syn_scope_push_decl(out, n, names[i], ctx))
                return 0;
    }
    if (syn_kind_in(oc_syn_kind(n), L->idents))
        syn_scope_push_ident(out, n, ctx);
    return 1;
}

/* The recursive walk body (declared before the entry point below). */
static inline int syn_scope_collect_inner(const oc_pass_ctx *ctx, const syn_lang *L,
                                          oc_syn_node n, syn_scope_fn *out, uint32_t depth) {
    if (oc_syn_is_null(n) || out->overflow)
        return 1;
    const char *k = oc_syn_kind(n);
    if (syn_is_comment(k))
        return 1;
    if (depth > 0 && syn_kind_in(k, L->funcs))
        return 1; /* the nested definition: its own scope */
    int pushed_block = 0;
    if (syn_kind_in(k, L->bodies) && out->n_blocks < SYN_SCOPE_MAX_BLOCKS) {
        out->parent[out->n_blocks] = out->n_blocks ? out->n_blocks - 1 : UINT32_MAX;
        out->n_blocks++;
        pushed_block = 1;
    }
    if (!syn_scope_record(ctx, L, n, out))
        return 0;
    uint32_t ch = oc_syn_children(n);
    for (uint32_t i = 0; i < ch; i++)
        if (!syn_scope_collect_inner(ctx, L, oc_syn_child(n, i), out, depth + 1))
            return 0;
    if (pushed_block)
        out->n_blocks--;
    return 1;
}

/* The one-walk collection of one function's scope facts: containers
 * (bodies kinds) push block ids, declarations extract names, the row's
 * identifier kind records mentions. Nested named definitions are
 * separate scopes (the depth boundary); comments are invisible. */
static inline int syn_scope_collect(const oc_pass_ctx *ctx, const syn_lang *L, oc_syn_node fn,
                                    syn_scope_fn *out) {
    memset(out, 0, sizeof(*out));
    return syn_scope_collect_inner(ctx, L, fn, out, 0);
}

/* The per-function scope callback: the two scope rules differ only in
 * their per-function analysis; the collection and the overflow skip
 * are the shared machinery here (the OC008 duplication gate caught the
 * two copies). The visitor pointer rides a stack struct (the ISO-C
 * legal way through the void* channel). 0 from the callback aborts
 * (OOM). */
typedef int (*syn_scope_visit_fn)(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                  oc_syn_node fn, const syn_scope_fn *scope);

typedef struct {
    syn_scope_visit_fn visit;
} syn_scope_ud;

static inline int syn_scope_visit_cb(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                     oc_syn_node n, void *ud_) {
    const syn_scope_ud *ud = (const syn_scope_ud *)ud_;
    (void)L;
    if (!syn_kind_in(oc_syn_kind(n), L->funcs))
        return 1;
    syn_scope_fn scope;
    if (!syn_scope_collect(ctx, L, n, &scope))
        return 0;
    if (scope.overflow)
        return 1;
    return ud->visit(ctx, st, L, n, &scope);
}

static inline oc_code syn_run_scope(const oc_pass_ctx *ctx, oc_status *st,
                                    syn_scope_visit_fn visit) {
    syn_scope_ud ud = {visit};
    return syn_run_shape(ctx, st, ctx->pack ? ctx->pack->grammar : NULL, syn_scope_visit_cb, &ud);
}

/* ------------------------------------------------------- SPRINT-31 W2 */
/* The proven-state tier: one straight-line state machine per function
 * (syn_flow), consumed by OC037 (the null-proven state at deref
 * receivers) and OC038 (the written-unread state at overwrites). The
 * walk is source order; every transition is a parse fact. The bounded
 * var table overflows into the fail-safe direction: the function is
 * skipped whole (a missed finding, never a wrong one). */

#define SYN_FLOW_MAX_VARS 128
#define SYN_FLOW_NAME_CAP 64

typedef struct syn_flow_var {
    char text[SYN_FLOW_NAME_CAP];
    oc_syn_node anchor;  /* the write anchor (the name node) */
    uint32_t write_byte; /* the anchor's start byte (the skip-read) */
    uint32_t depth;      /* the frame depth the write was registered at */
    int written_unread;  /* OC038: a write with no read since */
    int null_proven;     /* OC037: the last write was the null fact */
    int is_decl;         /* 1 = a declaration (a NEW variable: its frame
                          * pop never touches the outer same-name); 0 = an
                          * assignment write (inside an arm: a POSSIBLE
                          * write to the outer variable) */
} syn_flow_var;

typedef struct syn_flow {
    syn_flow_var vars[SYN_FLOW_MAX_VARS];
    size_t n_vars;
    uint32_t depth;     /* the current frame nesting (blocks + arms) */
    uint32_t arm_depth; /* the enclosing ALTERNATIVE-arm frames: their
                         * writes are possible, never guaranteed */
    int overflow;
    void *ud;
    int (*on_deref)(const oc_pass_ctx *, oc_status *, oc_syn_node member, oc_syn_node recv,
                    void *ud);
    int (*on_dead)(const oc_pass_ctx *, oc_status *, oc_syn_node anchor, void *ud);
} syn_flow;

/* 1 when the node's byte span covers `line` (1-based, the doc comment
 * channel's own). The shared span test of OC030's declared-empty
 * boundary and OC039's fallthrough-doc suppression. */
static inline int syn_span_covers_line(const oc_pass_ctx *ctx, oc_syn_node n, uint32_t line) {
    uint32_t s = oc_syn_start_byte(n), e = oc_syn_end_byte(n);
    if (!ctx->source || e < s || e > ctx->source_len)
        return 0;
    uint32_t nl = 0;
    for (uint32_t i = s; i < e; i++)
        if (ctx->source[i] == '\n')
            nl++;
    uint32_t first = oc_syn_line(n) + 1;
    return line >= first && line <= first + nl;
}

/* The bounded source text of one node (the stack-buffer shape; 0 when
 * the span is missing, over-long, or out of bounds). */
static inline size_t syn_text_bounded(oc_syn_node n, const oc_pass_ctx *ctx, char *out,
                                      size_t cap) {
    uint32_t s = oc_syn_start_byte(n), e = oc_syn_end_byte(n);
    if (!ctx->source || e < s || e > ctx->source_len || (size_t)(e - s) >= cap || e == s)
        return 0;
    memcpy(out, ctx->source + s, (size_t)(e - s));
    out[e - s] = '\0';
    return e - s;
}

/* The variable slot for a name, found innermost-first. Only DECLARED
 * variables enter the table (a declaration proves the name is a
 * local; a bare write may target a global or a parameter the tree
 * cannot attribute here -- the fail-safe direction is a missed
 * finding, never a wrong one). allow_shadow=0 (a plain-assignment
 * write): the innermost live entry IS the target -- an assignment
 * never rebinds, so an outer entry updates in place. allow_shadow=1
 * (a declaration, or a write inside an ALTERNATIVE arm -- possible,
 * not guaranteed): an innermost match at the same depth is the same
 * variable, a match at an outer depth SHADOWS (the frame entry pops
 * on exit, the outer keeps its state). NULL when the name is
 * untracked, exceeds the cap, or the table overflows. */
static inline syn_flow_var *syn_flow_var_get(syn_flow *fl, const char *name, size_t namelen,
                                             int allow_shadow, int is_decl) {
    if (namelen == 0 || namelen >= SYN_FLOW_NAME_CAP)
        return NULL;
    int known = 0;
    for (size_t i = fl->n_vars; i > 0; i--) {
        syn_flow_var *v = &fl->vars[i - 1];
        if (strcmp(v->text, name) == 0) {
            known = 1;
            if (v->depth == fl->depth)
                return v;
            if (!allow_shadow)
                return v; /* the assignment targets the live outer variable */
            break;        /* the shadow: a fresh frame entry */
        }
    }
    if (!known && !is_decl)
        return NULL; /* an undeclared write target: never tracked here */
    if (fl->n_vars >= SYN_FLOW_MAX_VARS) {
        fl->overflow = 1;
        return NULL;
    }
    syn_flow_var *v = &fl->vars[fl->n_vars++];
    memset(v, 0, sizeof(*v));
    memcpy(v->text, name, namelen + 1);
    v->depth = fl->depth;
    v->is_decl = is_decl;
    return v;
}

/* The lookup WITHOUT the create side effect: the read-position branches
 * (member receivers, mutators) must never grow the table -- a function
 * with many distinct receiver names would overflow into a skipped
 * function for nothing. */
static inline syn_flow_var *syn_flow_var_find(syn_flow *fl, const char *name, size_t namelen) {
    if (namelen == 0 || namelen >= SYN_FLOW_NAME_CAP)
        return NULL;
    for (size_t i = fl->n_vars; i > 0; i--)
        if (strcmp(fl->vars[i - 1].text, name) == 0)
            return &fl->vars[i - 1];
    return NULL;
}

/* 1 when the node's text is one of the row's accepted null spellings
 * (the ISO C 7.19 identifier facts: NULL / nullptr). */
static inline int syn_flow_is_nullname(const syn_lang *L, oc_syn_node n, const oc_pass_ctx *ctx) {
    if (!syn_kind_in(oc_syn_kind(n), L->idents))
        return 0;
    char buf[SYN_FLOW_NAME_CAP];
    size_t len = syn_text_bounded(n, ctx, buf, sizeof(buf));
    if (!len)
        return 0;
    for (size_t i = 0; i < 8 && L->nullnames[i]; i++)
        if (strcmp(buf, L->nullnames[i]) == 0)
            return 1;
    return 0;
}

/* 1 when the node IS the null fact (the row's null-literal kinds, or
 * an accepted identifier spelling). */
static inline int syn_flow_is_null_fact(const syn_lang *L, oc_syn_node n, const oc_pass_ctx *ctx) {
    if (oc_syn_is_null(n))
        return 0;
    if (syn_kind_in(oc_syn_kind(n), L->nulls))
        return 1;
    return syn_flow_is_nullname(L, n, ctx);
}

/* The receiver child of a member-access node: the first receiver
 * spelling the grammar actually names (each grammar names exactly one
 * of the spellings -- the ladder is verified against node-types.json
 * per grammar row). The invalid node when none. */
static inline oc_syn_node syn_member_receiver(oc_syn_node n) {
    static const char *const FIELDS[] = {"argument", "object", "value", "operand", "receiver",
                                         "expression", NULL};
    for (size_t i = 0; FIELDS[i]; i++) {
        oc_syn_node r = syn_child_field(n, FIELDS[i]);
        if (!oc_syn_is_null(r))
            return r;
    }
    return oc_syn_node_invalid();
}

/* The operator text of an infix/unary shape: the span between the
 * first two named children (the infix convention -- the operator token
 * is unnamed and sits between them), or the span from the node's own
 * start to its first named child (the unary prefix convention -- the
 * C family's '*' and '&' carry no named sibling). The empty string
 * when neither shape applies. */
static inline size_t syn_unary_op(oc_syn_node n, const oc_pass_ctx *ctx, char *out, size_t cap) {
    uint32_t cnt = oc_syn_children(n);
    if (cnt == 0)
        return 0;
    oc_syn_node c0 = oc_syn_child(n, 0);
    if (cnt == 1)
        return syn_trim_span(ctx->source, oc_syn_start_byte(n), oc_syn_start_byte(c0), out, cap);
    oc_syn_node c1 = oc_syn_child(n, 1);
    return syn_trim_span(ctx->source, oc_syn_end_byte(c0), oc_syn_start_byte(c1), out, cap);
}

/* 1 when this member-access shape is a true dereference (the per-kind
 * gates: the C family's arrow/deref operators -- a '.' or '&' shape
 * proves nothing -- and the js optional chain, which is null-safe by
 * design). */
static inline int syn_member_is_deref(oc_syn_node n, const oc_pass_ctx *ctx) {
    const char *k = oc_syn_kind(n);
    if (strcmp(k, "field_expression") == 0 || strcmp(k, "pointer_expression") == 0) {
        char buf[8];
        size_t len = syn_unary_op(n, ctx, buf, sizeof(buf));
        return len > 0 && (strcmp(buf, "->") == 0 || strcmp(buf, "*") == 0);
    }
    if (strcmp(k, "member_expression") == 0)
        return oc_syn_is_null(syn_child_field(n, "optional_chain"));
    return 1;
}

/* 1 when this node TAKES THE ADDRESS of its receiver (the c/cpp '&'
 * shape: the callee may write through it -- the proof is voided). */
static inline int syn_member_is_addrof(oc_syn_node n, const oc_pass_ctx *ctx) {
    if (strcmp(oc_syn_kind(n), "pointer_expression") != 0)
        return 0;
    char buf[8];
    size_t len = syn_unary_op(n, ctx, buf, sizeof(buf));
    return len > 0 && strcmp(buf, "&") == 0;
}

/* 1 when the node's operand is NEVER EVALUATED (ISO C 6.5.3.4:
 * sizeof's operand is unevaluated -- `p = malloc(n * sizeof(*p))` reads
 * nothing and dereferences nothing). The subtree is skipped whole: no
 * reads, no writes, no derefs. */
static inline int syn_flow_is_noeval(const char *kind) {
    static const char *const KINDS[] = {"sizeof_expression", NULL};
    for (size_t i = 0; KINDS[i]; i++)
        if (strcmp(kind, KINDS[i]) == 0)
            return 1;
    return 0;
}

/* 1 when the node is one of the read-and-unknown-write shapes the
 * table cannot express per grammar (increment/decrement, the
 * compound-assignment spellings whose kinds are outside the assigns
 * column). The contained identifiers lose the null proof. */
static inline int syn_flow_is_mutator(const char *kind) {
    static const char *const KINDS[] = {"update_expression", "inc_dec_statement",
                                        "augmented_assignment", "operator_assignment", NULL};
    for (size_t i = 0; KINDS[i]; i++)
        if (strcmp(kind, KINDS[i]) == 0)
            return 1;
    return 0;
}

/* The write facts of one declaration: for each declared name, whether
 * the declaration carries an initializer for it and whether that
 * initializer is the null fact. The families mirror syn_decl_names
 * (the c declarator descent, the declarator-children shapes, the go
 * shapes, the assignment-left shapes, the pattern shapes); kotlin and
 * swift carry no verified initializer field -- their locals register
 * only plain-assignment writes (the documented v1 boundary). */
/* One write-fact record: the declared-name node, its initializer
 * presence, and the initializer's null-fact verdict. */
static inline void syn_write_fact(const syn_lang *L, oc_syn_node nm, oc_syn_node val,
                                  const oc_pass_ctx *ctx, oc_syn_node *names, size_t max,
                                  size_t *cnt, int *has_init, int *init_null) {
    if (*cnt >= max)
        return;
    names[*cnt] = nm;
    has_init[*cnt] = !oc_syn_is_null(val);
    init_null[*cnt] = has_init[*cnt] && syn_flow_is_null_fact(L, val, ctx);
    (*cnt)++;
}

/* The c/cpp family: each init_declarator child descends to its bottom
 * identifier; the `value` field carries the initializer. */
static inline size_t syn_write_facts_c(const syn_lang *L, oc_syn_node n, const oc_pass_ctx *ctx,
                                       oc_syn_node *names, size_t max, int *has_init,
                                       int *init_null) {
    size_t cnt = 0;
    uint32_t ch = oc_syn_children(n);
    for (uint32_t i = 0; i < ch; i++) {
        oc_syn_node d = oc_syn_child(n, i);
        if (strstr(oc_syn_kind(d), "declarator") == NULL)
            continue;
        oc_syn_node nm = syn_declarator_bottom(d, 12);
        if (oc_syn_is_null(nm))
            continue;
        syn_write_fact(L, nm, syn_child_field(d, "value"), ctx, names, max, &cnt, has_init,
                       init_null);
    }
    return cnt;
}

/* The go family: the := left list, and the var_spec children. */
static inline size_t syn_write_facts_go(const syn_lang *L, oc_syn_node n, const oc_pass_ctx *ctx,
                                        oc_syn_node *names, size_t max, int *has_init,
                                        int *init_null) {
    size_t cnt = 0;
    if (strcmp(oc_syn_kind(n), KIND_GO_SHORT_VAR) == 0) {
        oc_syn_node left = syn_child_field(n, "left");
        oc_syn_node right = syn_child_field(n, "right");
        if (oc_syn_is_null(left))
            return cnt;
        uint32_t ch = oc_syn_children(left);
        for (uint32_t i = 0; i < ch; i++) {
            oc_syn_node c = oc_syn_child(left, i);
            if (syn_kind_in(oc_syn_kind(c), L->idents))
                syn_write_fact(L, c, right, ctx, names, max, &cnt, has_init, init_null);
        }
        return cnt;
    }
    oc_syn_node specs[SYN_DECL_NAMES_MAX];
    size_t ns = syn_collect_kind(n, "var_spec", specs, SYN_DECL_NAMES_MAX);
    for (size_t i = 0; i < ns; i++) {
        oc_syn_node nm = syn_child_field(specs[i], "name");
        if (oc_syn_is_null(nm))
            continue;
        syn_write_fact(L, nm, syn_child_field(specs[i], "value"), ctx, names, max, &cnt, has_init,
                       init_null);
    }
    return cnt;
}

/* The assignment-left families (python/ruby/php): a plain name or a
 * name LIST is the declaration; an attribute or subscript target is a
 * WRITE TO A MEMBER, not a variable write -- the machine descends it
 * as reads. */
static inline size_t syn_write_facts_assign_left(const syn_lang *L, oc_syn_node n,
                                                 const oc_pass_ctx *ctx, oc_syn_node *names,
                                                 size_t max, int *has_init, int *init_null) {
    size_t cnt = 0;
    oc_syn_node left = syn_child_field(n, "left");
    if (oc_syn_is_null(left))
        return cnt;
    oc_syn_node right = syn_child_field(n, "right");
    if (syn_kind_in(oc_syn_kind(left), L->idents)) {
        syn_write_fact(L, left, right, ctx, names, max, &cnt, has_init, init_null);
        return cnt;
    }
    int all_idents = 1;
    uint32_t ch = oc_syn_children(left);
    for (uint32_t i = 0; i < ch && all_idents; i++) {
        oc_syn_node c = oc_syn_child(left, i);
        if (syn_is_comment(oc_syn_kind(c)))
            continue;
        if (!syn_kind_in(oc_syn_kind(c), L->idents))
            all_idents = 0;
    }
    if (!all_idents || ch == 0)
        return cnt; /* the attribute/subscript target: no variable write */
    for (uint32_t i = 0; i < ch; i++)
        syn_write_fact(L, oc_syn_child(left, i), right, ctx, names, max, &cnt, has_init,
                       init_null);
    return cnt;
}

/* The carrier shapes: the pattern families (rust let, scala val/var)
 * carry the whole node; the declarator families (js/java/c-sharp)
 * collect their variable_declarator children. Each carrier answers
 * with its declared name and its `value` field. */
static inline size_t syn_write_facts_carriers(const syn_lang *L, oc_syn_node n,
                                              const oc_pass_ctx *ctx, oc_syn_node *names,
                                              size_t max, int *has_init, int *init_null) {
    size_t cnt = 0;
    oc_syn_node carriers[SYN_DECL_NAMES_MAX];
    size_t nc = 0;
    const char *k = oc_syn_kind(n);
    if (strcmp(k, "let_declaration") == 0 || strcmp(k, "val_definition") == 0 ||
        strcmp(k, "var_definition") == 0) {
        carriers[nc++] = n;
    } else {
        nc = syn_collect_kind(n, "variable_declarator", carriers, SYN_DECL_NAMES_MAX);
    }
    for (size_t i = 0; i < nc; i++) {
        oc_syn_node car = carriers[i];
        oc_syn_node nm = oc_syn_node_invalid();
        size_t nn = syn_decl_names(L, car, &nm, 1);
        if (nn == 0 && !oc_syn_is_null(syn_child_field(car, "name")))
            nm = syn_child_field(car, "name");
        if (nn == 0 && !oc_syn_is_null(syn_child_field(car, "pattern")))
            nm = syn_child_field(car, "pattern");
        if (oc_syn_is_null(nm) || !syn_kind_in(oc_syn_kind(nm), L->idents))
            continue;
        syn_write_fact(L, nm, syn_child_field(car, "value"), ctx, names, max, &cnt, has_init,
                       init_null);
    }
    return cnt;
}

/* The write facts of one declaration: for each declared name, whether
 * the declaration carries an initializer for it and whether that
 * initializer is the null fact. The dispatch is per grammar family;
 * kotlin and swift carry no verified initializer field -- their
 * locals register only plain-assignment writes (the documented v1
 * boundary). */
static inline size_t syn_decl_write_facts(const syn_lang *L, oc_syn_node n, const oc_pass_ctx *ctx,
                                          oc_syn_node *names, size_t max, int *has_init,
                                          int *init_null) {
    const char *k = oc_syn_kind(n);
    if (strcmp(k, "declaration") == 0)
        return syn_write_facts_c(L, n, ctx, names, max, has_init, init_null);
    if (strcmp(k, KIND_GO_SHORT_VAR) == 0 || strcmp(k, "var_declaration") == 0)
        return syn_write_facts_go(L, n, ctx, names, max, has_init, init_null);
    if (strcmp(k, "assignment") == 0 || strcmp(k, "assignment_expression") == 0)
        return syn_write_facts_assign_left(L, n, ctx, names, max, has_init, init_null);
    return syn_write_facts_carriers(L, n, ctx, names, max, has_init, init_null);
}

/* The assignment operator text (the `operator` FIELD where the
 * grammar names one, the span between the first two named children
 * everywhere else -- the codebase's infix convention: the operator
 * token is unnamed and sits between them); the empty string when
 * neither shape applies. */
static inline void syn_assign_op(oc_syn_node n, const oc_pass_ctx *ctx, char *out, size_t cap) {
    out[0] = '\0';
    oc_syn_node op = syn_child_field(n, "operator");
    if (!oc_syn_is_null(op)) {
        syn_text_bounded(op, ctx, out, cap);
        return;
    }
    uint32_t ch = oc_syn_children(n);
    if (ch < 2)
        return;
    uint32_t first_end = 0, second_start = 0;
    int seen = 0;
    for (uint32_t i = 0; i < ch; i++) {
        oc_syn_node c = oc_syn_child(n, i);
        if (syn_is_comment(oc_syn_kind(c)))
            continue;
        if (!seen) {
            first_end = oc_syn_end_byte(c);
            seen = 1;
        } else {
            second_start = oc_syn_start_byte(c);
            break;
        }
    }
    if (seen && second_start > first_end)
        syn_trim_span(ctx->source, first_end, second_start, out, cap);
}

static int syn_flow_visit(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                          syn_flow *fl, int depth);

/* The assignment's operand nodes: the left/right fields where the
 * grammar names them, the positional first/last named child where it
 * does not (kotlin names no fields). */
static inline void syn_flow_assign_parts(oc_syn_node n, oc_syn_node *left, oc_syn_node *rhs) {
    *left = syn_child_field(n, "left");
    *rhs = syn_child_field(n, "right");
    uint32_t ch = oc_syn_children(n);
    if (oc_syn_is_null(*left) && ch)
        *left = oc_syn_child(n, 0);
    if (oc_syn_is_null(*rhs) && ch)
        *rhs = oc_syn_child(n, ch - 1);
}

/* The write landing: the OC038 fire on the unread previous anchor,
 * then the new anchor and the null fact. The arm rule rides the
 * lookup: inside an ALTERNATIVE arm the write is possible, not
 * guaranteed -- it shadows (the frame entry pops), never overwrites
 * the anchor that the skipped path may still read. */
static int syn_flow_register_write(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                   oc_syn_node left, oc_syn_node rhs, syn_flow *fl) {
    char name[SYN_FLOW_NAME_CAP];
    size_t namelen = syn_text_bounded(left, ctx, name, sizeof(name));
    syn_flow_var *v = syn_flow_var_get(fl, name, namelen, fl->arm_depth > 0, 0);
    if (!v)
        return 1; /* the untracked name: nothing to update */
    if (v->written_unread && fl->on_dead) {
        if (!fl->on_dead(ctx, st, v->anchor, fl->ud))
            return 0;
    }
    v->written_unread = 1;
    v->anchor = left;
    v->write_byte = oc_syn_start_byte(left);
    v->depth = fl->depth;
    v->null_proven = syn_flow_is_null_fact(L, rhs, ctx);
    return 1;
}

/* The plain-assignment branch: the RHS walks FIRST (source order --
 * `x = x + 1` reads the old x), then the LHS lands the write. A
 * compound spelling is a READ of the LHS (never a write). A non-plain
 * LHS (`p->f = 1`) is a walk, not a write: its derefs fire and its
 * identifiers read. */
static int syn_flow_visit_assign(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                 oc_syn_node n, syn_flow *fl) {
    char op[8];
    syn_assign_op(n, ctx, op, sizeof(op));
    int plain = strcmp(op, "=") == 0 || strcmp(op, ":=") == 0;
    oc_syn_node left, rhs;
    syn_flow_assign_parts(n, &left, &rhs);
    if (!oc_syn_is_null(rhs) && !syn_flow_visit(ctx, st, L, rhs, fl, 1))
        return 0;
    if (!plain) { /* the compound spellings: a read of the LHS, no write */
        if (!oc_syn_is_null(left) && !syn_flow_visit(ctx, st, L, left, fl, 1))
            return 0;
        return 1;
    }
    if (oc_syn_is_null(left) || !syn_kind_in(oc_syn_kind(left), L->idents)) {
        if (!oc_syn_is_null(left) && !syn_flow_visit(ctx, st, L, left, fl, 1))
            return 0; /* the member-target write: its derefs fire */
        return 1;
    }
    return syn_flow_register_write(ctx, st, L, left, rhs, fl);
}

/* The declaration branch: the names register BEFORE the subtree
 * descends, so a later declarator's initializer reads an earlier one
 * in source order; the anchors' own identifier nodes are skipped as
 * reads by byte coincidence. */
static int syn_flow_visit_decl(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                               oc_syn_node n, syn_flow *fl) {
    oc_syn_node names[SYN_DECL_NAMES_MAX];
    int has_init[SYN_DECL_NAMES_MAX];
    int init_null[SYN_DECL_NAMES_MAX];
    size_t cnt = syn_decl_write_facts(L, n, ctx, names, SYN_DECL_NAMES_MAX, has_init, init_null);
    for (size_t i = 0; i < cnt; i++) {
        char name[SYN_FLOW_NAME_CAP];
        size_t namelen = syn_text_bounded(names[i], ctx, name, sizeof(name));
        syn_flow_var *v = syn_flow_var_get(fl, name, namelen, 1, 1);
        if (!v)
            continue;
        if (v->written_unread && fl->on_dead) {
            if (!fl->on_dead(ctx, st, v->anchor, fl->ud))
                return 0;
        }
        v->written_unread = has_init[i];
        v->anchor = names[i];
        v->write_byte = oc_syn_start_byte(names[i]);
        v->depth = fl->depth;
        v->null_proven = init_null[i];
    }
    uint32_t ch = oc_syn_children(n);
    for (uint32_t i = 0; i < ch; i++)
        if (!syn_flow_visit(ctx, st, L, oc_syn_child(n, i), fl, 1))
            return 0;
    return 1;
}

/* The member-access branch: the deref fires on a null-proven receiver
 * (OC037); an address-taken receiver voids the proof; the receiver
 * identifier reads through the descent below. */
static int syn_flow_visit_member(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                 oc_syn_node n, syn_flow *fl) {
    oc_syn_node recv = syn_member_receiver(n);
    if (!oc_syn_is_null(recv) && syn_kind_in(oc_syn_kind(recv), L->idents)) {
        char name[SYN_FLOW_NAME_CAP];
        size_t namelen = syn_text_bounded(recv, ctx, name, sizeof(name));
        syn_flow_var *v = syn_flow_var_find(fl, name, namelen);
        if (v && syn_member_is_addrof(n, ctx))
            v->null_proven = 0;
        else if (v && v->null_proven && syn_member_is_deref(n, ctx) && fl->on_deref) {
            if (!fl->on_deref(ctx, st, n, recv, fl->ud))
                return 0;
        }
    }
    uint32_t ch = oc_syn_children(n);
    for (uint32_t i = 0; i < ch; i++)
        if (!syn_flow_visit(ctx, st, L, oc_syn_child(n, i), fl, 1))
            return 0;
    return 1;
}

/* The identifier branch: the write anchors' own nodes are skipped by
 * byte coincidence; every other occurrence is a READ (it clears the
 * written-unread state; reads never change the value, so the null
 * proof survives). */
static int syn_flow_visit_ident(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                oc_syn_node n, syn_flow *fl) {
    (void)st;
    (void)L;
    char name[SYN_FLOW_NAME_CAP];
    size_t namelen = syn_text_bounded(n, ctx, name, sizeof(name));
    for (size_t i = fl->n_vars; i > 0; i--) {
        syn_flow_var *v = &fl->vars[i - 1];
        if (strcmp(v->text, name) != 0 || namelen == 0)
            continue;
        if (v->write_byte == oc_syn_start_byte(n))
            return 1; /* the anchor itself, not a read */
        v->written_unread = 0;
        return 1;
    }
    return 1;
}

/* One write-target record (bounded; 0 when the name exceeds the cap). */
static inline void syn_flow_record_target(char names[][SYN_FLOW_NAME_CAP], size_t max,
                                          size_t *cnt, oc_syn_node nm, const oc_pass_ctx *ctx) {
    if (*cnt >= max)
        return;
    char buf[SYN_FLOW_NAME_CAP];
    size_t bl = syn_text_bounded(nm, ctx, buf, sizeof(buf));
    if (!bl)
        return;
    memcpy(names[*cnt], buf, bl + 1);
    (*cnt)++;
}

/* The plain-assignment write target (the left field where the grammar
 * names it, the first named child where it does not). */
static inline void syn_flow_assign_target(const syn_lang *L, oc_syn_node n,
                                          char names[][SYN_FLOW_NAME_CAP], size_t max,
                                          size_t *cnt, const oc_pass_ctx *ctx) {
    oc_syn_node left = syn_child_field(n, "left");
    if (oc_syn_is_null(left)) {
        uint32_t ch = oc_syn_children(n);
        if (ch)
            left = oc_syn_child(n, 0);
    }
    if (!oc_syn_is_null(left) && syn_kind_in(oc_syn_kind(left), L->idents))
        syn_flow_record_target(names, max, cnt, left, ctx);
}

/* The write TARGETS of one subtree (the assignment LHS names and the
 * declaration names, bounded): the loop-entry contract's collector --
 * a loop body runs with the state its own earlier iterations left. */
static inline size_t syn_flow_write_targets(const syn_lang *L, oc_syn_node root,
                                            const oc_pass_ctx *ctx,
                                            char names[][SYN_FLOW_NAME_CAP], size_t max,
                                            int *overflow) {
    oc_syn_node stack[64];
    size_t sp = 0, cnt = 0;
    stack[sp++] = root;
    while (sp && cnt < max) {
        oc_syn_node n = stack[--sp];
        if (oc_syn_is_null(n))
            continue;
        const char *k = oc_syn_kind(n);
        if (syn_is_comment(k) || syn_kind_in(k, L->funcs))
            continue;
        if (syn_kind_in(k, L->decls)) {
            oc_syn_node nm[SYN_DECL_NAMES_MAX];
            int hi[SYN_DECL_NAMES_MAX];
            int hn[SYN_DECL_NAMES_MAX];
            size_t nn = syn_decl_write_facts(L, n, ctx, nm, SYN_DECL_NAMES_MAX, hi, hn);
            for (size_t i = 0; i < nn; i++)
                syn_flow_record_target(names, max, &cnt, nm[i], ctx);
            continue;
        }
        if (syn_kind_in(k, L->assigns)) {
            char op[8];
            syn_assign_op(n, ctx, op, sizeof(op));
            if (strcmp(op, "=") == 0 || strcmp(op, ":=") == 0)
                syn_flow_assign_target(L, n, names, max, &cnt, ctx);
        }
        uint32_t ch = oc_syn_children(n);
        if (sp + ch <= 64)
            for (uint32_t i = 0; i < ch; i++)
                stack[sp++] = oc_syn_child(n, i);
        else
            *overflow = 1;
    }
    if (sp)
        *overflow = 1;
    return cnt;
}

/* One ARM frame: an alternative branch (a conditional arm, a loop
 * body visited conditionally, a switch arm) -- the writes inside are
 * POSSIBLE, never guaranteed: they shadow, and on frame exit every
 * discarded entry voids the outer same-name variable's null proof
 * (the outer value may have changed) while its written-unread state
 * survives (a possible write never reads). The reads inside cleared
 * the outer entries directly: they persist. */
static inline void syn_flow_frame_pop(syn_flow *fl) {
    size_t end = fl->n_vars;
    while (end > 0 && fl->vars[end - 1].depth == fl->depth)
        end--;
    for (size_t i = end; i < fl->n_vars; i++) {
        if (fl->vars[i].is_decl)
            continue; /* a declaration shadow: a different variable */
        for (size_t j = end; j > 0; j--) {
            syn_flow_var *outer = &fl->vars[j - 1];
            if (strcmp(outer->text, fl->vars[i].text) == 0) {
                /* the possible write: the outer variable's null proof dies */
                outer->null_proven = 0;
                break;
            }
        }
    }
    fl->n_vars = end;
}

/* One ARM frame: an alternative branch (a conditional arm, a loop
 * body, a switch arm) -- the writes inside are POSSIBLE, never
 * guaranteed: they shadow, and on frame exit every discarded entry
 * voids the outer same-name variable's null proof (the outer value
 * may have changed) while its written-unread state survives (a
 * possible write never reads). The reads inside cleared the outer
 * entries directly: they persist. A LOOP body carries the stronger
 * entry contract: its own earlier iterations may have written it, so
 * every write target inside voids the outer null proof BEFORE the
 * body walks. */
static int syn_flow_visit_arm_child(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                    oc_syn_node c, syn_flow *fl, int depth, int is_loop_body) {
    if (is_loop_body) {
        char names[64][SYN_FLOW_NAME_CAP];
        int overflow = 0;
        size_t cnt = syn_flow_write_targets(L, c, ctx, names, 64, &overflow);
        for (size_t i = 0; i < cnt; i++) {
            for (size_t j = fl->n_vars; j > 0; j--) {
                if (strcmp(fl->vars[j - 1].text, names[i]) == 0) {
                    fl->vars[j - 1].null_proven = 0;
                    break;
                }
            }
        }
        if (overflow) {
            for (size_t j = 0; j < fl->n_vars; j++)
                fl->vars[j].null_proven = 0;
        }
    }
    fl->depth++;
    fl->arm_depth++;
    int rc = syn_flow_visit(ctx, st, L, c, fl, depth);
    syn_flow_frame_pop(fl);
    fl->arm_depth--;
    fl->depth--;
    return rc;
}

/* The child descent: a control construct's children are ALTERNATIVE
 * arms (the condition child included -- its writes are the
 * loop-condition shapes, equally possible); everything else descends
 * straight-line. A bodies container is the plain block frame (its
 * writes are guaranteed; only declarations shadow). */
static int syn_flow_visit_children(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                   oc_syn_node n, syn_flow *fl, int depth, int arm_parent,
                                   int is_loop) {
    uint32_t ch = oc_syn_children(n);
    for (uint32_t i = 0; i < ch; i++) {
        oc_syn_node c = oc_syn_child(n, i);
        /* the alternative-arm kinds frame wherever they sit -- the
         * switch body is a compound whose case arms are alternatives,
         * invisible to the parent's nests check */
        if (arm_parent || syn_kind_in(oc_syn_kind(c), L->arms)) {
            if (!syn_flow_visit_arm_child(ctx, st, L, c, fl, depth + 1, is_loop))
                return 0;
            continue;
        }
        if (!syn_flow_visit(ctx, st, L, c, fl, depth + 1))
            return 0;
    }
    return 1;
}

/* 1 when the node is a JUMP TARGET the straight-line model cannot
 * see across: a goto (its label's reads may come from anywhere) or a
 * label (the statements after it are reachable from every goto that
 * names them). All written-unread states drop there -- a missed
 * finding, never a wrong one. The null proofs drop too: the reaching
 * path may carry any value. */
static inline int syn_flow_is_jump_target(const char *kind) {
    static const char *const KINDS[] = {"goto_statement", NULL};
    for (size_t i = 0; KINDS[i]; i++)
        if (strcmp(kind, KINDS[i]) == 0)
            return 1;
    return 0;
}

/* The jump-target reset: every written-unread anchor and null proof
 * drops -- the label's statements are reachable from every goto that
 * names them, so the straight-line proof cannot cross. */
static inline void syn_flow_jump_reset(syn_flow *fl) {
    for (size_t i = 0; i < fl->n_vars; i++) {
        fl->vars[i].written_unread = 0;
        fl->vars[i].null_proven = 0;
    }
}

/* The mutator shapes (x++, x += 1, the grammar spellings outside the
 * assigns column): the contained identifiers lose the null proof --
 * the value is unknown after; the read clears the dead-store state
 * through the descent below. */
static inline void syn_flow_mutator_void(const oc_pass_ctx *ctx, const syn_lang *L, oc_syn_node n,
                                         syn_flow *fl) {
    oc_syn_node ids[16];
    size_t ni = syn_collect_idents(L, n, ids, 16);
    for (size_t i = 0; i < ni; i++) {
        char name[SYN_FLOW_NAME_CAP];
        size_t namelen = syn_text_bounded(ids[i], ctx, name, sizeof(name));
        syn_flow_var *v = syn_flow_var_find(fl, name, namelen);
        if (v)
            v->null_proven = 0;
    }
}

/* 1 = the node is skipped whole (no state effect, no descent): the
 * unevaluated operands, the nested definitions, and the jump targets
 * (whose reset ran -- the straight-line proof cannot cross them). */
static inline int syn_flow_gate(const syn_lang *L, oc_syn_node n, const char *k, syn_flow *fl,
                                int depth) {
    if (oc_syn_is_null(n) || fl->overflow)
        return 1;
    if (syn_is_comment(k))
        return 1;
    if (syn_flow_is_noeval(k))
        return 1; /* sizeof's operand is unevaluated (ISO C 6.5.3.4) */
    if (depth > 0 && syn_kind_in(k, L->funcs))
        return 1; /* the nested definition: its own scope */
    if (depth > 0 && (syn_flow_is_jump_target(k) || syn_kind_in(k, L->labels))) {
        syn_flow_jump_reset(fl);
        return 1;
    }
    return 0;
}

/* The child descent of one node: the block push/pop for the bodies
 * containers (the block's assignments landed on the outer entries
 * directly -- guaranteed writes; only the declaration shadows pop),
 * the alternative-arm frames for the control constructs (ifs and
 * loops ride nests, the else/catch links ride breaks), and the
 * loop-entry contract for the loop kinds. */
static int syn_flow_descend(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                            oc_syn_node n, const char *k, syn_flow *fl, int depth) {
    int pushed = 0;
    if (depth > 0 && syn_kind_in(k, L->bodies)) {
        fl->depth++;
        pushed = 1;
    }
    int arm_parent =
        syn_kind_in(k, L->nests) || syn_kind_in(k, L->breaks) || syn_kind_in(k, L->ternaries);
    int is_loop = syn_kind_in(k, L->loops);
    int rc = syn_flow_visit_children(ctx, st, L, n, fl, depth, arm_parent, is_loop);
    if (pushed) {
        syn_flow_frame_pop(fl);
        fl->depth--;
    }
    return rc;
}

/* The recursive walk body: the gate, the branch dispatch, the mutator
 * void, the child descent. */
static int syn_flow_visit(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L, oc_syn_node n,
                          syn_flow *fl, int depth) {
    const char *k = oc_syn_kind(n);
    if (syn_flow_gate(L, n, k, fl, depth))
        return 1;
    if (depth > 0 && syn_kind_in(k, L->decls))
        return syn_flow_visit_decl(ctx, st, L, n, fl);
    if (depth > 0 && syn_kind_in(k, L->assigns))
        return syn_flow_visit_assign(ctx, st, L, n, fl);
    if (depth > 0 && syn_kind_in(k, L->members))
        return syn_flow_visit_member(ctx, st, L, n, fl);
    if (depth > 0 && syn_kind_in(k, L->idents))
        return syn_flow_visit_ident(ctx, st, L, n, fl);
    if (syn_flow_is_mutator(k))
        syn_flow_mutator_void(ctx, L, n, fl); /* x++ / x += 1: unknown after */
    return syn_flow_descend(ctx, st, L, n, k, fl, depth);
}

/* The per-function flow callback: the two proven-state rules differ
 * only in their callbacks; the machine, the overflow skip and the
 * function iteration are the shared machinery here. */
typedef struct {
    syn_flow flow;
} syn_flow_ud;

static inline int syn_flow_visit_cb(const oc_pass_ctx *ctx, oc_status *st, const syn_lang *L,
                                    oc_syn_node n, void *ud_) {
    syn_flow_ud *ud = (syn_flow_ud *)ud_;
    if (!syn_kind_in(oc_syn_kind(n), L->funcs))
        return 1;
    /* the machine resets per function, but the callbacks and their
     * user pointer are the RUN's identity -- set once by the owning
     * pass, saved across every reset */
    int (*on_deref)(const oc_pass_ctx *, oc_status *, oc_syn_node, oc_syn_node, void *) =
        ud->flow.on_deref;
    int (*on_dead)(const oc_pass_ctx *, oc_status *, oc_syn_node, void *) = ud->flow.on_dead;
    void *user = ud->flow.ud;
    memset(&ud->flow, 0, sizeof(ud->flow));
    ud->flow.on_deref = on_deref;
    ud->flow.on_dead = on_dead;
    ud->flow.ud = user;
    return syn_flow_visit(ctx, st, L, n, &ud->flow, 0);
}

static inline oc_code syn_flow_run(const oc_pass_ctx *ctx, oc_status *st, syn_flow_ud *ud) {
    return syn_run_shape(ctx, st, ctx->pack ? ctx->pack->grammar : NULL, syn_flow_visit_cb, ud);
}

#endif /* OC_PASSES_SYN_UTIL_H */
