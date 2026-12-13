/*
 * The syntax-fact channel (SPRINT-27 W2): read-only access to the
 * per-file parse tree for the AST-shape passes (OC014-OC017, and the
 * W6 size passes).
 *
 * The scan keeps the tree-sitter tree of every CLEANLY parsed file
 * (a tree with ERROR/MISSING nodes is never kept: bug-shape findings
 * on error-recovered trees would be guesses, and the parse errors are
 * already reported) and hands it to the passes through the opaque
 * `syn` field of oc_pass_ctx. The tree-sitter types stay inside the
 * parser backend; this header exposes the walk in engine terms. A
 * NULL syn (backend without trees, unclean parse, library caller)
 * means the pass produces nothing -- no input, no guess.
 *
 * Offsets are byte offsets into the RAW source bytes (ctx->source),
 * identical for linkage-normalized parses (the SPRINT-26
 * normalization blanks the linkage tokens space-for-char, so the
 * tree's offsets map 1:1 onto the untouched bytes).
 */
#ifndef OC_SYN_H
#define OC_SYN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A tree node by value (ABI-opaque; parser_ts.c static-asserts the
 * size against tree-sitter's TSNode). */
typedef struct oc_syn_node {
    uint64_t raw[4];
} oc_syn_node;

/* The root node of a kept tree (the `syn` handle is the backend's
 * tree; NULL answers with the invalid node). */
oc_syn_node oc_syn_root(const void *syn);

/* Frees a tree the backend handed out through oc_parse_out's
 * keep_tree_out (the caller's ownership contract). NULL is fine. */
void oc_syn_tree_free(void *syn);

/* 1 when the node is the invalid node (a NULL tree root, a missing
 * field, or a child index past the end). */
int oc_syn_is_null(oc_syn_node n);

/* The invalid node (the explicit "not a node" answer of the lookups). */
oc_syn_node oc_syn_node_invalid(void);

/* The node kind string (tree-sitter node type, arena-stable). */
const char *oc_syn_kind(oc_syn_node n);

/* Named-children navigation (anonymous tokens are invisible). */
uint32_t oc_syn_children(oc_syn_node n);
oc_syn_node oc_syn_child(oc_syn_node n, uint32_t i);
/* The field name of named child i ("left", "condition", ...), or NULL
 * when the grammar names no field for that slot. */
const char *oc_syn_field(oc_syn_node parent, uint32_t i);

/* 0-based line/column of the node's first byte (col = byte column). */
uint32_t oc_syn_line(oc_syn_node n);
uint32_t oc_syn_col(oc_syn_node n);
/* 1-based first line (the finding convention). */
uint32_t oc_syn_finding_line(oc_syn_node n);

/* Byte span in the raw source. */
uint32_t oc_syn_start_byte(oc_syn_node n);
uint32_t oc_syn_end_byte(oc_syn_node n);

/* The node's source text (bounded slice, arena-owned copy), or NULL
 * when the span is empty or out of bounds. */
char *oc_syn_text(oc_syn_node n, void *arena, const char *src, size_t len);

#ifdef __cplusplus
}
#endif
#endif /* OC_SYN_H */
