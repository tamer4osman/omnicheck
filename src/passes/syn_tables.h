/* SPRINT-27 W2+W5: the per-grammar node-kind tables of the shape and
 * doc passes (OC014-OC017, OC020, OC021). EVERY entry is verified
 * against the vendored grammar's node-types.json at the pinned refs
 * (the verification script is scripts/verify_syn_tables.py; the live
 * behavior is pinned by test_sprint27's wave fixtures). The grammar
 * pin is the source of truth, never memory: a kind that a grammar
 * cannot express gets a documented table ABSENCE (an empty set), never
 * a guess.
 *
 * Language boundaries of this wave (docs/SPRINT-27.md section 6):
 *   - OC017's condition scan runs on the nine packs that can express
 *     an unparenthesized assignment condition; python (the walrus is
 *     intentional), ruby (idiomatic) and rust/kotlin/swift/scala (the
 *     construct is a compile error) carry empty cond_scan sets.
 *   - kotlin/swift hide their brace blocks (underscore rules), so the
 *     statement sequences live in the visible body nodes
 *     (control_structure_body / switch_entry / catch_block).
 *   - rust's panic!/scala's throw are macro/expression shapes recorded
 *     as their expression kinds; a macro call is not a parse fact (the
 *     Rust macro boundary). */
#ifndef OC_PASSES_SYN_TABLES_H
#define OC_PASSES_SYN_TABLES_H

#include <stddef.h>
#include <string.h>

#define OC_SYN_TABLE_MAX 12

typedef struct syn_lang {
    const char *grammar;
    /* OC014: the statement-sequence containers, the terminator kinds,
     * and the jump-target labels that must NOT count as unreachable
     * statements (a `case X:` after a terminator is reachable). */
    const char *blocks[OC_SYN_TABLE_MAX];
    const char *terms[OC_SYN_TABLE_MAX];
    const char *labels[OC_SYN_TABLE_MAX];
    /* OC015: the plain-assignment kinds and the equality-capable
     * binary kinds (the operator is read from the text BETWEEN the
     * first two named children, which every infix grammar keeps
     * adjacent). */
    const char *assigns[OC_SYN_TABLE_MAX];
    const char *eqs[OC_SYN_TABLE_MAX];
    /* OC016: the if-chain link kinds, the condition field (NULL =
     * positional first child), the own-condition chain kinds (elif /
     * elsif / else_if_clause), and the case-label kinds whose first
     * named child carries the literal value. */
    const char *ifs[OC_SYN_TABLE_MAX];
    const char *cond_field;
    const char *elifs[OC_SYN_TABLE_MAX];
    const char *cases[OC_SYN_TABLE_MAX];
    /* OC017: the if/while kinds whose condition subtree is scanned for
     * an unparenthesized plain assignment. */
    const char *cond_scan[OC_SYN_TABLE_MAX];
    /* SPRINT-27 W5 -- OC020/OC021: the function/method DEFINITION kinds
     * the doc rules pin (OC021 matches the surface export's recorded
     * line against a def node of one of these kinds -- value-bound
     * function literals (js arrow consts, go func literals, rust
     * closure consts) are NOT definition kinds and stay outside the
     * doc contract, the table-purity rule); the parameter-list kind
     * whose text must carry every doc-named parameter (NULL = the
     * grammar is outside the rule's language row, the spec's pack
     * matrix); and the decorator/attribute kinds that may sit between
     * the doc block and the definition without breaking the doc claim
     * (languages whose annotations parse INSIDE the definition node --
     * java, c-sharp, kotlin, swift -- need no entry: the def line
     * already includes them, so the strict line-1 walk is exact). */
    const char *funcs[OC_SYN_TABLE_MAX];
    const char *paramlist;
    const char *decorators[OC_SYN_TABLE_MAX];
    /* SPRINT-27 W6 -- the size passes (OC022/OC023/OC024): the nesting
     * CONTAINERS (the depth ladder of OC022 and OC024's +1+depth
     * increment; case/when ARMS are their container's business, the
     * spec's fixed increment list never counts an arm twice), the flat
     * chain breaks (else/elif/catch: +1, no depth -- the per-grammar
     * spellings are the parse facts: python's elif_clause is one node,
     * C's else-if is an else_clause wrapping an if_statement), the
     * logical-operator containers whose operator text is read between
     * the first and last named child (+1 per &&/||/and/or node), and
     * the parameter shapes: the wrapper kind whose named children are
     * the parameters -- or, for swift (whose grammar wraps nothing,
     * probed), the direct parameter-node kind counted among the
     * definition's own children. */
    const char *nests[OC_SYN_TABLE_MAX];
    const char *breaks[OC_SYN_TABLE_MAX];
    const char *logicals[OC_SYN_TABLE_MAX];
    const char *paramkind;
    /* SPRINT-30 W2 -- the comparison tier (OC025-OC029): the binary
     * comparison/logical CONTAINER kinds (the operator text is read
     * between the first and last named child, or from the named
     * operator child itself -- scala's operator_identifier, ruby's
     * operator), the boolean-literal kinds (OC028), the bare-literal
     * kinds an if-condition may hold (OC027; NOT a while/ternary
     * condition -- the do-while(0) and event-loop idioms), and the
     * float-literal kinds (a kind SHARED with integers -- c/cpp's
     * number_literal, the js family's number -- is classified by the
     * pass from the literal TEXT: '.', exponent, or float suffix). */
    const char *binops[OC_SYN_TABLE_MAX];
    const char *bools[OC_SYN_TABLE_MAX];
    const char *literals[OC_SYN_TABLE_MAX];
    const char *floats[OC_SYN_TABLE_MAX];
    /* SPRINT-30 W2 (revised): the dedicated ternary kinds whose
     * two result branches OC026 reads (syn_tern_branches resolves
     * the per-grammar field ladder: consequence/alternative,
     * if_true/if_false, body/alternative, and the field-less python
     * source order). A NULL row is the documented absence: go, rust,
     * ruby, kotlin and scala express the ternary as an if-expression,
     * which no dedicated ternary node kind can carry. */
    const char *ternaries[OC_SYN_TABLE_MAX];
    /* SPRINT-30 W3 -- the structure tier (OC030-OC032): the control
     * constructs whose direct container-kind children OC030 inspects
     * for emptiness (a container with no named child AND no comment
     * in its span fires; the switch arms are never bodied kinds --
     * the fallthrough idiom stays out), the container kinds OC030 and
     * OC031 read (a SEPARATE column from blocks: OC014's verified
     * semantics must never move, and swift's if/loop bodies are the
     * 'statements' kind that OC014 must not see), and the switch
     * kinds OC032 inspects for a default arm (a NULL row is the
     * documented absence: python's match default is a wildcard arm,
     * rust's match is compiler-exhaustive, kotlin's when default is
     * an else entry, ruby's case default is an else node, swift's
     * switch_entry default and scala's match differ -- deferred, not
     * guessed). */
    const char *bodied[OC_SYN_TABLE_MAX];
    const char *bodies[OC_SYN_TABLE_MAX];
    const char *switches[OC_SYN_TABLE_MAX];
    /* SPRINT-30 W4 -- the scope and file tier (OC033-OC036): the
     * local-DECLARATION kinds whose names OC033/OC034 collect (the
     * name extraction is per-kind in the pass: the `name` field
     * grammars, the c/cpp declarator descent to the bottom
     * identifier, the assignment-left identifier rules -- an
     * attribute target (obj.x = 1) is NOT a declaration), the
     * IDENTIFIER kind whose later occurrences count as uses (php
     * spells variables `name`, kotlin/swift `simple_identifier`),
     * the import/include kinds OC035 dedupes by normalized text
     * (ruby's require is a call, not a named import kind: the NULL
     * row is the documented absence; the c/cpp packs still disable
     * the rule -- the X-macro re-include boundary), and the
     * string-literal kinds OC036 counts (the interpolated template
     * shapes stay out: their text varies by design). */
    const char *decls[OC_SYN_TABLE_MAX];
    const char *idents[OC_SYN_TABLE_MAX];
    const char *importkinds[OC_SYN_TABLE_MAX];
    const char *strings[OC_SYN_TABLE_MAX];
    /* SPRINT-31 W2 -- the proven-state tier (OC037/OC038): the
     * deref-capable MEMBER-ACCESS shapes (the receiver child is
     * resolved per kind by the field ladder in syn_util.h -- each
     * grammar names exactly one of the receiver spellings; the C
     * family's arrow/deref operators and the js optional chain are
     * the per-kind deref gates), and the null-LITERAL kinds. The
     * NULL rows are the documented absences: rust has no null fact
     * (Option/None), kotlin/swift carry the null/nil literal as an
     * UNNAMED token (no named anchor exists). `nullnames` are
     * identifier TEXT spellings accepted as the null fact (ISO C
     * 7.19: NULL is the implementation's null pointer constant) --
     * text facts, not grammar kinds. */
    const char *members[OC_SYN_TABLE_MAX];
    const char *nulls[OC_SYN_TABLE_MAX];
    const char *nullnames[8];
    /* SPRINT-31 W2: the LOOP kinds (the flow machine's loop-entry
     * contract: a loop body runs with the state its own earlier
     * iterations left, so every write target inside voids the outer
     * null proof before the body walks), and the ALTERNATIVE-ARM kinds
     * (the switch/match arms: exactly one runs, so their writes are
     * possible -- the machine frames them wherever they sit, including
     * inside a switch's compound body). */
    const char *loops[OC_SYN_TABLE_MAX];
    const char *arms[OC_SYN_TABLE_MAX];
    /* SPRINT-31 W3 -- the structure facts (OC039/OC040): the switch
     * arms OC039 inspects for fallthrough (a SUBSET of arms: the
     * grammars whose arms actually fall -- python's match wildcard,
     * rust's compiler-exhaustive match, kotlin's when-else, ruby's
     * case-else, swift's switch-entry default, scala's match and go's
     * explicit fallthrough statement are the documented absences);
     * the possible-completion statement kinds (a try shape may exit
     * -- the conservative silence beyond nests); the call kinds and
     * the argument-container kinds OC040 descends with the
     * in-argument flag (python's call arguments are the kwarg shape
     * and the walrus -- the documented absence). */
    const char *fallarms[OC_SYN_TABLE_MAX];
    const char *trycatch[OC_SYN_TABLE_MAX];
    const char *calls[OC_SYN_TABLE_MAX];
    const char *arglists[OC_SYN_TABLE_MAX];
    /* SPRINT-32 W2 -- the naming tier (OC041): the ACCEPTED identifier
     * shapes for function-definition names (the ecosystem norm as a
     * grammar fact; the constructor/export idioms ride the sets -- the
     * go exported symbol, the java/c-sharp constructor, the React
     * function component). The shape names are the classifier's
     * vocabulary: snake/camel/pascal/upper/lower. */
    const char *fncshapes[OC_SYN_TABLE_MAX];
} syn_lang;

/* The three JS-family grammars (javascript / typescript / tsx) share
 * one shape vocabulary; the macro keeps the three table rows
 * identical-by-construction without tripping the OC008 duplication
 * gate on three copies of the same 10-line data block. */
#define SYN_JS_ROW(GRAMMAR)                                                                        \
    {.grammar = GRAMMAR,                                                                           \
     .blocks = {"statement_block", "switch_case"},                                                 \
     .terms = {"return_statement", "break_statement", "continue_statement", "throw_statement"},    \
     .labels = {NULL},                                                                             \
     .assigns = {"assignment_expression"},                                                         \
     .eqs = {"binary_expression"},                                                                 \
     .ifs = {"if_statement"},                                                                      \
     .cond_field = "condition",                                                                    \
     .elifs = {NULL},                                                                              \
     .cases = {"switch_case"},                                                                     \
     .cond_scan = {"if_statement", "while_statement"},                                             \
     .funcs = {"function_declaration", "method_definition"},                                       \
     .paramlist = "formal_parameters",                                                             \
     .decorators = {"decorator"},                                                                  \
     .nests = {"if_statement", "for_statement", "for_in_statement", "while_statement",             \
               "do_statement", "switch_statement", "ternary_expression"},                          \
     .breaks = {"catch_clause", "else_clause"},                                                    \
     .logicals = {"binary_expression"},                                                            \
     .binops = {"binary_expression"},                                                              \
     .bools = {"true", "false"},                                                                   \
     .literals = {"number", "true", "false", "null", "string"},                                    \
     .floats = {"number"},                                                                         \
     .ternaries = {"ternary_expression"},                                                          \
     .bodied = {"if_statement", "else_clause", "while_statement", "do_statement", "for_statement", \
                "for_in_statement", "catch_clause"},                                               \
     .bodies = {"statement_block"},                                                                \
     .switches = {"switch_statement"},                                                             \
     .decls = {"variable_declaration", "lexical_declaration"},                                     \
     .idents = {"identifier", "shorthand_property_identifier",                                     \
                "shorthand_property_identifier_pattern", "property_identifier"},                   \
     .importkinds = {"import_statement"},                                                          \
     .strings = {"string"},                                                                        \
     .members = {"member_expression", "subscript_expression"},                                     \
     .nulls = {"null"},                                                                            \
     .nullnames = {NULL},                                                                          \
     .loops = {"while_statement", "do_statement", "for_statement", "for_in_statement"},            \
     .arms = {"switch_case"},                                                                      \
     .fallarms = {"switch_case"},                                                                  \
     .trycatch = {"try_statement"},                                                                \
     .calls = {"call_expression"},                                                                 \
     .arglists = {"arguments"},                                                                    \
     .fncshapes = {"camel", "lower", "pascal"}}

/* The C family rows (c / cpp) share one shape vocabulary; the two
 * grammars differ only in the terminator kinds (c has no throw and no
 * co_return), so the macro keeps the rows identical-by-construction
 * without tripping the OC008 duplication gate on two copies of the
 * same 15-line data block. */
#define SYN_C_ROW(GRAMMAR, T5, T6, ...)                                                            \
    {.grammar = GRAMMAR,                                                                           \
     .blocks = {"compound_statement", "case_statement"},                                           \
     .terms = {"return_statement", "break_statement", "continue_statement", "goto_statement", T5,  \
               T6},                                                                                \
     .labels = {"labeled_statement"},                                                              \
     .assigns = {"assignment_expression"},                                                         \
     .eqs = {"binary_expression"},                                                                 \
     .ifs = {"if_statement"},                                                                      \
     .cond_field = "condition",                                                                    \
     .elifs = {NULL},                                                                              \
     .cases = {"case_statement"},                                                                  \
     .cond_scan = {"if_statement", "while_statement"},                                             \
     .funcs = {"function_definition"},                                                             \
     .paramlist = "parameter_list",                                                                \
     .decorators = {NULL},                                                                         \
     .nests = {"if_statement", "while_statement", "do_statement", "for_statement",                 \
               "switch_statement", "conditional_expression"},                                      \
     .breaks = {__VA_ARGS__},                                                                      \
     .logicals = {"binary_expression"},                                                            \
     .binops = {"binary_expression"},                                                              \
     .bools = {"true", "false"},                                                                   \
     .literals = {"number_literal", "true", "false", "null", "string_literal", "char_literal"},    \
     .floats = {"number_literal"},                                                                 \
     .ternaries = {"conditional_expression"},                                                      \
     .bodied = {"if_statement", "else_clause", "while_statement", "do_statement",                  \
                "for_statement"},                                                                  \
     .bodies = {"compound_statement"},                                                             \
     .switches = {"switch_statement"},                                                             \
     .decls = {"declaration"},                                                                     \
     .idents = {"identifier"},                                                                     \
     .importkinds = {"preproc_include"},                                                           \
     .strings = {"string_literal"},                                                                \
     .members = {"field_expression", "pointer_expression", "subscript_expression"},                \
     .nulls = {"null"},                                                                            \
     .nullnames = {"NULL", "nullptr"},                                                             \
     .loops = {"while_statement", "do_statement", "for_statement"},                                \
     .arms = {"case_statement"},                                                                   \
     .fallarms = {"case_statement"},                                                               \
     .trycatch = {NULL},                                                                           \
     .calls = {"call_expression"},                                                                 \
     .arglists = {"argument_list"},                                                                \
     .fncshapes = {"snake", "lower"}}

static const syn_lang SYN_TABLES[] = {
    SYN_C_ROW("c", NULL, NULL, "else_clause"),
    SYN_C_ROW("cpp", "throw_statement", "co_return_statement", "catch_clause", "else_clause"),
    SYN_JS_ROW("javascript"),
    SYN_JS_ROW("typescript"),
    SYN_JS_ROW("tsx"),
    {.grammar = "go",
     .blocks = {"block", "expression_case", "type_case", "communication_case", "default_case"},
     .terms = {"return_statement", "break_statement", "continue_statement", "goto_statement"},
     .labels = {NULL},
     .assigns = {"assignment_statement", "short_var_declaration"},
     .eqs = {"binary_expression"},
     .ifs = {"if_statement"},
     .cond_field = "condition",
     .elifs = {NULL},
     .cases = {"expression_case"},
     .cond_scan = {NULL}, /* the go condition grammar cannot carry an assignment */
     .funcs = {"function_declaration", "method_declaration"},
     .paramlist = "parameter_list",
     .decorators = {NULL},
     .nests = {"if_statement", "for_statement", "expression_switch_statement",
               "type_switch_statement", "select_statement"},
     .breaks = {NULL},
     .logicals = {"binary_expression"}, \
     .binops = {"binary_expression"},
     .bools = {"true", "false"},
     .literals = {"int_literal", "float_literal", "true", "false", "nil", "interpreted_string_literal", "raw_string_literal", "rune_literal"},
     .floats = {"float_literal"},
     .ternaries = {NULL},
     .bodied = {"if_statement", "for_statement"},
     .bodies = {"block"},
     .switches = {"expression_switch_statement", "type_switch_statement"},
     .decls = {"short_var_declaration", "var_declaration"},
     .idents = {"identifier"},
     .importkinds = {"import_declaration", "import_spec"},
     .strings = {"interpreted_string_literal", "raw_string_literal"},
     .members = {"selector_expression", "index_expression"},
     .nulls = {"nil"},
     .nullnames = {NULL},
     .loops = {"for_statement"},
     .arms = {"expression_case", "type_case", "communication_case", "default_case"},
     .fallarms = {NULL}, /* the explicit fallthrough statement is the intent */
     .trycatch = {NULL},
     .calls = {"call_expression"},
     .arglists = {"argument_list"},
     .fncshapes = {"camel", "lower", "pascal", "upper"}}, /* the exported symbol is upper-first: pascal and the single-letter upper spellings are the idiom */ /* no else/catch node kinds: no breaks */
    {.grammar = "java",
     .blocks = {"block", "switch_block_statement_group"},
     .terms = {"return_statement", "break_statement", "continue_statement", "throw_statement"},
     .labels = {"switch_label"},
     .assigns = {"assignment_expression"},
     .eqs = {"binary_expression"},
     .ifs = {"if_statement"},
     .cond_field = "condition",
     .elifs = {NULL},
     .cases = {"switch_label", "switch_rule"},
     .cond_scan = {"if_statement", "while_statement", "do_statement", "for_statement"},
     .funcs = {"method_declaration", "constructor_declaration", "compact_constructor_declaration"},
     .paramlist = "formal_parameters",
     .decorators =
         {NULL}, /* annotations parse INSIDE method_declaration: the def line includes them */
     .nests = {"if_statement", "for_statement", "enhanced_for_statement", "while_statement",
               "do_statement", "switch_expression", "ternary_expression"},
     .breaks = {"catch_clause"},
     .logicals = {"binary_expression"}, \
     .binops = {"binary_expression"},
     .bools = {"true", "false"},
     .literals = {"decimal_integer_literal", "hex_integer_literal", "octal_integer_literal", "decimal_floating_point_literal", "hex_floating_point_literal", "true", "false", "null_literal", "string_literal", "character_literal"},
     .floats = {"decimal_floating_point_literal", "hex_floating_point_literal"},
     .ternaries = {"ternary_expression"},
     .bodied = {"if_statement", "while_statement", "do_statement", "for_statement", "enhanced_for_statement", "catch_clause"},
     .bodies = {"block"},
     .switches = {"switch_expression"},
     .decls = {"local_variable_declaration"},
     .idents = {"identifier"},
     .importkinds = {"import_declaration"},
     .strings = {"string_literal"},
     .members = {"field_access", "method_invocation"},
     .nulls = {"null_literal"},
     .nullnames = {NULL},
     .loops = {"while_statement", "do_statement", "for_statement", "enhanced_for_statement"},
     .arms = {"switch_block_statement_group", "switch_rule"},
     .fallarms = {"switch_block_statement_group"},
     .trycatch = {"try_statement", "try_with_resources_statement"},
     .calls = {"method_invocation"},
     .arglists = {"argument_list"},
     .fncshapes = {"camel", "lower", "pascal"}}, /* the constructor rides the class name: pascal accepted */ /* no else_clause kind: the else-if is the nested if */
    {.grammar = "php",
     .blocks = {"compound_statement", "colon_block", "case_statement"},
     .terms = {"return_statement", "break_statement", "continue_statement", "exit_statement",
               "goto_statement", "throw_expression"},
     .labels = {NULL},
     .assigns = {"assignment_expression"},
     .eqs = {"binary_expression"},
     .ifs = {"if_statement"},
     .cond_field = "condition",
     .elifs = {"else_if_clause"},
     .cases = {"case_statement"},
     .cond_scan = {"if_statement", "while_statement"},
     .funcs = {"function_definition", "method_declaration"},
     .paramlist = "formal_parameters",
     .decorators = {NULL},
     .nests = {"if_statement", "while_statement", "do_statement", "for_statement",
               "foreach_statement", "switch_statement", "match_expression",
               "conditional_expression"},
     .breaks = {"else_if_clause", "else_clause", "catch_clause"},
     .logicals = {"binary_expression"}, \
     .binops = {"binary_expression"},
     .bools = {"boolean"},
     .literals = {"integer", "float", "boolean", "null", "string", "nowdoc_string"},
     .floats = {"float"},
     .ternaries = {"conditional_expression"},
     .bodied = {"if_statement", "else_clause", "else_if_clause", "while_statement", "do_statement", "for_statement", "foreach_statement", "catch_clause"},
     .bodies = {"compound_statement", "colon_block"},
     .switches = {"switch_statement"},
     .decls = {"assignment_expression"},
     .idents = {"name"},
     .importkinds = {"include_expression", "include_once_expression", "require_expression", "require_once_expression"},
     .strings = {"string"},
     .members = {"member_access_expression", "member_call_expression"},
     .nulls = {"null"},
     .nullnames = {NULL},
     .loops = {"while_statement", "do_statement", "for_statement", "foreach_statement"},
     .arms = {"case_statement"},
     .fallarms = {"case_statement"},
     .trycatch = {"try_statement"},
     .calls = {"function_call_expression", "member_call_expression", "scoped_call_expression",
               "nullsafe_member_call_expression"},
     .arglists = {"arguments"},
     .fncshapes = {"camel", "lower", "snake", "pascal"}},
    {.grammar = "c-sharp",
     .blocks = {"block", "switch_section"},
     .terms = {"return_statement", "break_statement", "continue_statement", "goto_statement",
               "throw_statement"},
     .labels = {NULL},
     .assigns = {"assignment_expression"},
     .eqs = {"binary_expression"},
     .ifs = {"if_statement"},
     .cond_field = "condition",
     .elifs = {NULL},
     .cases = {"switch_section"},
     .cond_scan = {"if_statement", "while_statement", "do_statement", "for_statement"},
     .funcs = {"method_declaration", "constructor_declaration"},
     .paramlist = "parameter_list",
     .decorators =
         {NULL}, /* attributes parse INSIDE method_declaration: the def line includes them */
     .nests = {"if_statement", "for_statement", "foreach_statement", "while_statement",
               "do_statement", "switch_statement", "switch_expression", "conditional_expression"},
     .breaks = {"catch_clause", "catch_filter_clause"},
     .logicals = {"binary_expression"}, \
     .binops = {"binary_expression"},
     .bools = {"boolean_literal"},
     .literals = {"integer_literal", "real_literal", "boolean_literal", "null_literal", "string_literal", "verbatim_string_literal", "raw_string_literal", "character_literal"},
     .floats = {"real_literal"},
     .ternaries = {"conditional_expression"},
     .bodied = {"if_statement", "while_statement", "do_statement", "for_statement", "foreach_statement", "catch_clause"},
     .bodies = {"block"},
     .switches = {"switch_statement", "switch_expression"},
     .decls = {"local_declaration_statement"},
     .idents = {"identifier"},
     .importkinds = {"using_directive"},
     .strings = {"string_literal", "verbatim_string_literal"},
     .members = {"member_access_expression", "element_access_expression"},
     .nulls = {"null_literal"},
     .nullnames = {NULL},
     .loops = {"while_statement", "do_statement", "for_statement", "foreach_statement"},
     .arms = {"switch_section"},
     .fallarms = {"switch_section"},
     .trycatch = {"try_statement"},
     .calls = {"invocation_expression"},
     .arglists = {"argument_list"},
     .fncshapes = {"camel", "lower", "pascal"}}, /* the constructor rides the class name: pascal accepted */ /* no else_clause kind: the else-if is the nested if */
    {.grammar = "python",
     .blocks = {"block"},
     .terms = {"return_statement", "break_statement", "continue_statement", "raise_statement"},
     .labels = {NULL},
     .assigns = {"assignment"},
     .eqs = {"comparison_operator"},
     .ifs = {"if_statement"},
     .cond_field = "condition",
     .elifs = {"elif_clause"},
     .cases = {"case_clause"},
     .cond_scan = {NULL}, /* the walrus is intentional: never a parenthesization bug */
     .funcs = {"function_definition"},
     .paramlist = "parameters",
     .decorators = {"decorator"},
     .nests = {"if_statement", "for_statement", "while_statement", "match_statement", "if_clause",
               "conditional_expression"},
     .breaks = {"elif_clause", "except_clause", "else_clause"},
     .logicals = {"boolean_operator"}, \
     .binops = {"comparison_operator", "boolean_operator"},
     .bools = {"true", "false"},
     .literals = {"integer", "float", "true", "false", "none", "string"},
     .floats = {"float"},
     .ternaries = {"conditional_expression"},
     .bodied = {"if_statement", "elif_clause", "else_clause", "while_statement", "for_statement", "except_clause"},
     .bodies = {"block"},
     .switches = {NULL},
     .decls = {"assignment"},
     .idents = {"identifier"},
     .importkinds = {"import_statement", "import_from_statement"},
     .strings = {"string"},
     .members = {"attribute", "subscript"},
     .nulls = {"none"},
     .nullnames = {NULL},
     .loops = {"while_statement", "for_statement"},
     .arms = {"case_clause"},
     .fallarms = {NULL}, /* the match wildcard is the documented absence */
     .trycatch = {"try_statement"},
     .calls = {NULL}, /* the kwarg shape and the walrus: the documented absence */
     .arglists = {"argument_list"},
     .fncshapes = {"snake", "lower"}},
    {.grammar = "ruby",
     .blocks = {"program", "then", "else"},
     .terms = {"return", "break", "next", "redo", "retry"},
     .labels = {NULL},
     .assigns = {"assignment"},
     .eqs = {"binary"},
     .ifs = {"conditional"},
     .cond_field = "condition",
     .elifs = {"elsif"},
     .cases = {"when"},
     .cond_scan = {NULL}, /* the if-condition assignment is idiomatic ruby */
     .funcs = {"method", "singleton_method"},
     .paramlist = "method_parameters",
     .decorators = {NULL},
     .nests = {"if", "unless", "while", "until", "for", "case", "case_match", "conditional",
               "if_modifier", "unless_modifier", "while_modifier", "until_modifier"},
     .breaks = {"elsif", "else", "rescue"},
     .logicals = {"binary"}, \
     .binops = {"binary"},
     .bools = {"true", "false"},
     .literals = {"integer", "float", "true", "false", "nil", "string"},
     .floats = {"float"},
     .ternaries = {NULL},
     .bodied = {"conditional"},
     .bodies = {"then", "else"},
     .switches = {NULL},
     .decls = {"assignment"},
     .idents = {"identifier"},
     .importkinds = {NULL},
     .strings = {"string"},
     .members = {"call", "element_reference"},
     .nulls = {"nil"},
     .nullnames = {NULL},
     .loops = {"while", "until", "for", "while_modifier", "until_modifier"},
     .arms = {"when"},
     .fallarms = {NULL}, /* the case-else is the documented absence */
     .trycatch = {NULL},
     .calls = {"call"},
     .arglists = {"argument_list"},
     .fncshapes = {"snake", "lower"}}, /* rescue_modifier is the postfix operator shape: a flat break */
    {.grammar = "rust",
     .blocks = {"block"},
     .terms = {"return_expression", "break_expression", "continue_expression"},
     .labels = {NULL},
     .assigns = {"assignment_expression"},
     .eqs = {"binary_expression"},
     .ifs = {"if_expression"},
     .cond_field = "condition",
     .elifs = {NULL},
     .cases = {"match_arm"},
     .cond_scan = {NULL}, /* the construct is a compile error in rust */
     .funcs = {"function_item", "function_signature_item"},
     .paramlist = "parameters",
     .decorators = {"attribute_item"},
     .nests = {"if_expression", "while_expression", "for_expression", "loop_expression",
               "match_expression", "try_expression"},
     .breaks = {"else_clause"},
     .logicals = {"binary_expression"}, \
     .binops = {"binary_expression"},
     .bools = {"boolean_literal"},
     .literals = {"integer_literal", "float_literal", "char_literal", "string_literal", "raw_string_literal", "boolean_literal"},
     .floats = {"float_literal"},
     .ternaries = {NULL},
     .bodied = {"if_expression", "else_clause", "while_expression", "loop_expression", "for_expression"},
     .bodies = {"block"},
     .switches = {NULL},
     .decls = {"let_declaration"},
     .idents = {"identifier"},
     .importkinds = {"use_declaration"},
     .strings = {"string_literal", "raw_string_literal"},
     .members = {NULL}, /* no null fact (Option/None): the deref surface is the absence */
     .nulls = {NULL},
     .nullnames = {NULL},
     .loops = {"while_expression", "loop_expression", "for_expression"},
     .arms = {"match_arm"},
     .fallarms = {NULL}, /* the match is compiler-exhaustive */
     .trycatch = {NULL},
     .calls = {"call_expression"},
     .arglists = {"arguments"},
     .fncshapes = {"snake", "lower"}},
    {.grammar = "kotlin",
     .blocks = {"control_structure_body", "catch_block", "finally_block"},
     .terms = {"jump_expression"},
     .labels = {NULL},
     .assigns = {"assignment"},
     .eqs = {"equality_expression"},
     .ifs = {"if_expression"},
     .cond_field = NULL, /* the grammar names no fields: the first child answers */
     .elifs = {NULL},
     .cases = {"when_entry"},
     .cond_scan = {NULL},
     .funcs = {"function_declaration"},
     .paramlist = "function_value_parameters",
     .decorators =
         {NULL}, /* annotations parse INSIDE function_declaration: the def line includes them */
     .nests = {"if_expression", "for_statement", "while_statement", "do_while_statement",
               "when_expression", "elvis_expression"},
     .breaks = {"catch_block"},
     .logicals = {"conjunction_expression", "disjunction_expression"}, \
     .binops = {"equality_expression", "comparison_expression", "conjunction_expression", "disjunction_expression"},
     .bools = {"boolean_literal"},
     .literals = {"integer_literal", "real_literal", "boolean_literal", "string_literal", "character_literal"},
     .floats = {"real_literal"},
     .ternaries = {NULL},
     .bodied = {"if_expression"},
     .bodies = {"control_structure_body"},
     .switches = {NULL},
     .decls = {"property_declaration"},
     .idents = {"simple_identifier"},
     .importkinds = {"import_header", "wildcard_import"},
     .strings = {"string_literal"},
     .members = {NULL}, /* the null literal is an UNNAMED token: no anchor exists */
     .nulls = {NULL},
     .nullnames = {NULL},
     .loops = {"for_statement", "while_statement", "do_while_statement"},
     .arms = {"when_entry"},
     .fallarms = {NULL}, /* the when-else is the documented absence */
     .trycatch = {"try_expression"},
     .calls = {"call_expression"},
     .arglists = {"value_arguments"},
     .fncshapes = {"camel", "lower", "pascal"}}, /* no else kind */
    {.grammar = "swift",
     .blocks = {"switch_entry", "catch_block"},
     .terms = {"control_transfer_statement"},
     .labels = {NULL},
     .assigns = {"assignment"},
     .eqs = {"equality_expression"},
     .ifs = {"if_statement"},
     .cond_field = "condition",
     .elifs = {NULL},
     .cases = {"switch_entry"},
     .cond_scan = {NULL}, /* the construct is a compile error in swift */
     .funcs = {"function_declaration", "init_declaration", "deinit_declaration"},
     .paramlist = NULL,
     .paramkind = "parameter", /* the grammar wraps no parameter list: params are direct children */
     .decorators = {NULL},
     .nests = {"if_statement", "guard_statement", "for_statement", "while_statement",
               "repeat_while_statement", "switch_statement", "ternary_expression",
               "nil_coalescing_expression"},
     .breaks = {"catch_block", "else"},
     .logicals = {"conjunction_expression", "disjunction_expression"}, \
     .binops = {"equality_expression", "comparison_expression", "conjunction_expression", "disjunction_expression"},
     .bools = {"boolean_literal"},
     .literals = {"integer_literal", "real_literal", "boolean_literal", "line_string_literal", "multi_line_string_literal"},
     .floats = {"real_literal"},
     .ternaries = {"ternary_expression"},
     .bodied = {"if_statement", "else", "while_statement", "repeat_while_statement", "for_statement", "catch_block"},
     .bodies = {"statements"},
     .switches = {NULL},
     .decls = {"property_declaration"},
     .idents = {"simple_identifier"},
     .importkinds = {"import_declaration"},
     .strings = {"line_string_literal", "multi_line_string_literal"},
     .members = {NULL}, /* the nil literal is an UNNAMED token: no anchor exists */
     .nulls = {NULL},
     .nullnames = {NULL},
     .loops = {"for_statement", "while_statement", "repeat_while_statement"},
     .arms = {"switch_entry"},
     .fallarms = {NULL}, /* the switch-entry default is the documented absence */
     .trycatch = {"try_expression", "do_statement"},
     .calls = {"call_expression"},
     .arglists = {"value_arguments"},
     .fncshapes = {"camel", "lower", "pascal"}},
    {.grammar = "scala",
     .blocks = {"block", "indented_block"},
     .terms = {"return_expression", "throw_expression"},
     .labels = {NULL},
     .assigns = {"assignment_expression"},
     .eqs = {"infix_expression"},
     .ifs = {"if_expression"},
     .cond_field = "condition",
     .elifs = {NULL},
     .cases = {"case_clause"},
     .cond_scan = {NULL}, /* the construct is a compile error in scala */
     .funcs = {"function_definition"},
     .paramlist = "parameters",
     .decorators = {NULL},
     .nests = {"if_expression", "for_expression", "while_expression", "do_while_expression",
               "match_expression"},
     .breaks = {NULL},
     .logicals = {"infix_expression"}, \
     .binops = {"infix_expression"},
     .bools = {"boolean_literal"},
     .literals = {"integer_literal", "floating_point_literal", "boolean_literal", "null_literal", "string"},
     .floats = {"floating_point_literal"},
     .ternaries = {NULL},
     .bodied = {"if_expression"},
     .bodies = {"block", "indented_block"},
     .switches = {NULL},
     .decls = {"val_definition", "var_definition"},
     .idents = {"identifier"},
     .importkinds = {"import_declaration"},
     .strings = {"string"},
     .members = {"field_expression"},
     .nulls = {"null_literal"},
     .nullnames = {NULL},
     .loops = {"for_expression", "while_expression", "do_while_expression"},
     .arms = {"case_clause"},
     .fallarms = {NULL}, /* the match is the documented absence */
     .trycatch = {"try_expression"},
     .calls = {"call_expression"},
     .arglists = {"arguments"},
     .fncshapes = {"camel", "lower", "pascal"}}, /* no else/catch node kinds: no breaks */
};

static const syn_lang *syn_lang_for(const char *grammar) {
    if (!grammar)
        return NULL;
    for (size_t i = 0; i < sizeof(SYN_TABLES) / sizeof(SYN_TABLES[0]); i++)
        if (strcmp(SYN_TABLES[i].grammar, grammar) == 0)
            return &SYN_TABLES[i];
    return NULL;
}

static int syn_kind_in(const char *kind, const char *const *set) {
    for (size_t i = 0; i < OC_SYN_TABLE_MAX && set[i]; i++)
        if (strcmp(kind, set[i]) == 0)
            return 1;
    return 0;
}

#endif /* OC_PASSES_SYN_TABLES_H */
