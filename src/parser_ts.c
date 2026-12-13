#include "parser_internal.h"

#include <stdio.h>

/*
 * tree-sitter backend: parses a file into the unified graph (file node,
 * function symbol nodes with body spans + parse-time cyclomatic
 * complexity, CONTAINS edges), extracts comment docs, and records raw
 * import specifiers for later resolution (imports.c). Queries are
 * compiled once per language at startup.
 *
 * Adding a language = vendor its grammar (scripts/vendor.sh), add a
 * TSLanguage declaration + function/comment/import queries + complexity
 * kind table here, and extend LANGS. Passes never change
 * (register-not-train).
 */

#include "oc/imports.h"
#include "oc/surface.h"
#include "oc/syn.h"

/* SPRINT-30 W4 dogfood: the repeated literals this file's gate named. */
static const char *const KIND_TYPE_IDENTIFIER = "type_identifier";
static const char *const KIND_PARAMETER_DECLARATION = "parameter_declaration";
static const char *const KIND_VARIADIC_PARAMETER = "variadic_parameter";
static const char *const KIND_PARAMETER_MODIFIERS = "parameter_modifiers";
static const char *const KIND_SIMPLE_IDENTIFIER = "simple_identifier";
static const char *const KIND_CALL_EXPRESSION = "call_expression";
static const char *const KIND_NAMESPACE_DECLARATION = "namespace_declaration";
static const char *const KIND_PROPERTY_DECLARATION = "property_declaration";
static const char *const KIND_FILE_SCOPED_NAMESPACE_DECLARATION =
    "file_scoped_namespace_declaration";
static const char *const KIND_COMPILATION_UNIT = "compilation_unit";
static const char *const MSG_OUT_MEMORY_BUILDING_GRAPH = "out of memory building graph";
static const char *const KIND_EXPORT_CLAUSE = "export_clause";

extern const TSLanguage *tree_sitter_javascript(void);
extern const TSLanguage *tree_sitter_python(void);
extern const TSLanguage *tree_sitter_typescript(void);
extern const TSLanguage *tree_sitter_tsx(void);
extern const TSLanguage *tree_sitter_go(void);
extern const TSLanguage *tree_sitter_java(void);
extern const TSLanguage *tree_sitter_c_sharp(void);
extern const TSLanguage *tree_sitter_rust(void);
extern const TSLanguage *tree_sitter_ruby(void);
extern const TSLanguage *tree_sitter_php(void);
extern const TSLanguage *tree_sitter_c(void);
extern const TSLanguage *tree_sitter_cpp(void);
extern const TSLanguage *tree_sitter_kotlin(void);
extern const TSLanguage *tree_sitter_swift(void);
extern const TSLanguage *tree_sitter_scala(void);

static const char Q_JS_FUNCTIONS[] =
    "(function_declaration name: (identifier) @fname"
    "  body: (statement_block) @fbody) @fexpr"
    " (method_definition name: (property_identifier) @fname"
    "  body: (statement_block) @fbody) @fexpr"
    " (variable_declarator name: (identifier) @fname"
    "  value: (arrow_function body: (statement_block) @fbody)) @fexpr";

static const char Q_PY_FUNCTIONS[] = "(function_definition name: (identifier) @fname"
                                     "  body: (block) @fbody) @fexpr";

/* Go (SPRINT-9, Track D wave 1): named function and method declarations.
 * SPRINT-14 (§Go.2): named function-value assignments are ALSO symbols --
 * three promoted shapes, each with the func_literal as the WHOLE right
 * side (a direct child of the right expression_list / the spec's value
 * list): `f := func() {...}` (short_var_declaration), `f = func() {...}`
 * (assignment_statement), `var f = func() {...}` (var_spec, plain or
 * grouped -- the spec is the defining construct). The C side rejects
 * multi-name left sides (which name would carry the function is a guess),
 * the blank `_`, and non-`=` operators for the plain-assignment shape.
 * Anonymous literals (go/defer calls, arguments) stay non-symbols.
 * Contract: docs/LANGUAGES.md §Go.2. */
static const char Q_GO_FUNCTIONS[] = "(function_declaration name: (identifier) @fname"
                                     "  body: (block) @fbody) @fexpr"
                                     " (method_declaration name: (field_identifier) @fname"
                                     "  body: (block) @fbody) @fexpr"
                                     " (short_var_declaration"
                                     "  left: (expression_list (identifier) @fname)"
                                     "  right: (expression_list (func_literal) @fbody)) @fexpr"
                                     " (assignment_statement"
                                     "  left: (expression_list (identifier) @fname)"
                                     "  right: (expression_list (func_literal) @fbody)) @fexpr"
                                     " (var_spec name: (identifier) @fname"
                                     "  value: (expression_list (func_literal) @fbody)) @fexpr";

static const char Q_COMMENTS[] = "(comment) @comment";

/* Module surface (WBS 3.x, OC005/OC006): JS export statements are all
 * handled in C from the statement node (default tokens, export clauses,
 * re-export sources, declarations) so one query compiles for the whole
 * JS family. Python exports are top-level function/class definitions
 * (functions come from the function query above) plus __all__ lists. */
static const char Q_EXPORTS_JS[] = "(export_statement) @es";

/* BUGFIX N-3: the CommonJS export channel. The ESM query above sees only
 * export_statement nodes; CommonJS modules (all of nodejs/node lib/, the
 * whole tools tree, most webpack-era codebases) export through
 * ASSIGNMENTS and Object.assign calls, which were invisible to the
 * surface -- the compat gate reported SAFE across v25.0.0 -> HEAD while
 * functions were disappearing from lib/. Two patterns, verified
 * textually in C (the C side rejects anything that is not exactly a CJS
 * export target):
 *   1. assignment_expression with a member_expression LEFT
 *      (module.exports, exports, or one-level member exports.name);
 *   2. call_expression Object.assign(<target>, {...}, ...).
 * Computed keys, spreads, nested member chains and opaque reassignment
 * shapes are skipped: never guessed (see the C-side classifiers). */
static const char Q_EXPORTS_JS_CJS[] = "(assignment_expression"
                                       "  left: (member_expression) @cjsleft"
                                       "  right: (_) @cjsrhs) @cjasg"
                                       " (call_expression"
                                       "   function: (member_expression"
                                       "     object: (identifier) @oai"
                                       "     property: (property_identifier) @oap)"
                                       "   arguments: (arguments) @oaargs) @oacall";
static const char Q_EXPORTS_PY[] = "(class_definition name: (identifier) @cname) @cdef"
                                   " (assignment left: (identifier) @alname) @asg";

/* Go: package-level declarations with an exported (upper-case first rune,
 * ASCII this sprint -- Unicode case classes are a recorded descope) name.
 * Methods are NOT package surface: they hang off receiver types, and the
 * method name does not decide Go exportedness alone. The query itself
 * constrains every capture to direct source_file children, so no C-side
 * parent check is needed. Contract: docs/LANGUAGES.md §Go.6. */
static const char Q_EXPORTS_GO[] =
    "(source_file (function_declaration name: (identifier) @fname))"
    " (source_file (type_declaration (type_spec name: (type_identifier) @tname)))"
    " (source_file (const_declaration (const_spec name: (identifier) @cname)))"
    " (source_file (var_declaration (var_spec name: (identifier) @vname)))";

/* Raw import specifiers, resolved later by imports.c against the
 * discovered file set. JS: static import/export + require()/import()
 * calls (the callee is filtered in C, not by query predicate).
 * Python: plain dotted imports + from-imports (dotted and relative).
 * @ist/@est/@ifs capture the whole statement so the C side can enumerate
 * imported NAMES for the module-surface bindings. */
static const char Q_IMPORTS_JS[] = "(import_statement source: (string) @isrc) @ist"
                                   " (export_statement source: (string) @isrc) @est"
                                   " (call_expression function: (identifier) @ical"
                                   "  arguments: (arguments (string) @isrc))";

static const char Q_IMPORTS_PY[] =
    "(import_statement (dotted_name) @iname)"
    " (import_statement (aliased_import name: (dotted_name) @iname))"
    " (import_from_statement module_name: (dotted_name) @imod) @ifs"
    " (import_from_statement module_name: (relative_import) @imod) @ifs";

/* Go: one raw specifier per import_spec (aliased / blank / dot imports
 * bind the same package path) plus the import_spec node itself so the C
 * side can record the import BINDING (SPRINT-26): the alias when aliased,
 * NULL otherwise (plain, blank `_`, dot `.`). The binding feeds the
 * module surface; marking stays package-wide fail-open per contract, so
 * the alias is surface data, never a narrowing predicate.
 * The query matches the import_spec at ANY depth under its declaration,
 * covering both `import "x"` and the grouped `import ( ... )` form --
 * SPRINT-9's declaration-anchored pattern silently missed every grouped
 * block (latent bug, invisible while the spike resolver resolved
 * nothing; surfaced by the SPRINT-26 resolver fixtures).
 * Contract: docs/LANGUAGES.md §Go.5/§Go.6. */
static const char Q_IMPORTS_GO[] = "(import_spec path: (interpreted_string_literal) @isrc) @ispec";

/* Go: the one package_clause per file, recorded as a parse-time hint so
 * the surface build can claim `package main` files as entry points
 * (SPRINT-26, docs/LANGUAGES.md §Go.6). Note: grammar v0.25.0 declares
 * NO field name on package_clause -- the package_identifier is a plain
 * named child (verified against the pinned grammar, not assumed). */
static const char Q_GO_PACKAGE[] = "(package_clause (package_identifier) @pkg)";

/* Java (SPRINT-12, Track D wave 1): the three defining constructs are
 * symbols; the canonical span is the whole declaration (definition
 * extent). Abstract and interface methods were promoted to symbols at
 * SPRINT-14 (the bodyless query below); the bodyful query keeps its
 * `block`/`constructor_body` requirement. compact_constructor_declaration
 * (records) is the compact `R { ... }` form. */
static const char Q_JAVA_FUNCTIONS[] =
    "(method_declaration name: (identifier) @fname body: (block) @fbody) @fexpr"
    " (constructor_declaration name: (identifier) @fname"
    "  body: (constructor_body) @fbody) @fexpr"
    " (compact_constructor_declaration name: (identifier) @fname"
    "  body: (block) @fbody) @fexpr";

/* Java (SPRINT-14): abstract and interface methods ARE symbols -- the
 * declaration itself is the definition extent, complexity exactly 1 (no
 * body, no decisions). The negated-field pattern (`!body`) can only
 * match bodyless method declarations, so a bodyful method never matches
 * twice (the functions query above keeps its body requirement).
 * Contract: docs/LANGUAGES.md Java section 2. */
static const char Q_JAVA_BODYLESS[] = "(method_declaration name: (identifier) @fname !body) @fexpr";

/* Java splits line and block comments (OC002 consumes both verbatim;
 * Javadoc is plain comments -- no Javadoc model). */
static const char Q_JAVA_COMMENTS[] = "(line_comment) @comment (block_comment) @comment";

/* Java import declarations: the C side decides single-type / static /
 * wildcard shape from the declaration's children (the path child's
 * text IS the dotted path as written; `static` is an anonymous token;
 * the wildcard is an `asterisk` node). */
static const char Q_JAVA_IMPORTS[] = "(import_declaration) @ist";

/* Java module surface: top-level type declarations are export
 * candidates; the `public` modifier decides exportedness (the query
 * constrains every capture to direct `program` children, so nested
 * types are never candidates). Members are not module surface v1 --
 * methods are reachable through their type. Contract: docs/LANGUAGES.md
 * Java section. */
static const char Q_JAVA_EXPORTS[] =
    "(program (class_declaration (modifiers) @jmods name: (identifier) @tname)) @tdecl"
    " (program (interface_declaration (modifiers) @jmods name: (identifier) @tname)) @tdecl"
    " (program (enum_declaration (modifiers) @jmods name: (identifier) @tname)) @tdecl"
    " (program (record_declaration (modifiers) @jmods name: (identifier) @tname)) @tdecl";

/* Java: classic decision kinds + the ternary node (named
 * `ternary_expression` in the pinned grammar -- verified against the
 * symbol table at adoption) + && / || inside binary_expression. The
 * `switch_block_statement_group` case-label check (a default-only
 * group is not a decision) is applied in C by the family hook below.
 * Contract: docs/LANGUAGES.md Java section. */
static const char *const CX_KINDS_JAVA[] = {"if_statement",
                                            "for_statement",
                                            "enhanced_for_statement",
                                            "while_statement",
                                            "do_statement",
                                            "switch_rule",
                                            "switch_block_statement_group",
                                            "catch_clause",
                                            "ternary_expression",
                                            NULL};
static const char *const CX_OPS_JAVA[] = {"&&", "||", NULL};

/* Cyclomatic-complexity decision kinds per language (register-not-train:
 * the table ships with the language descriptor, not with the pass).
 * JS family: branch/loop/case/catch/ternary nodes, plus the && / || / ??
 * operators inside binary_expression. Python: branch/loop/except nodes,
 * boolean operators, ternaries and comprehension ifs. */
static const char *const CX_KINDS_JS[] = {
    "if_statement",    "for_statement",          "for_in_statement",
    "while_statement", "do_statement",           "switch_case",
    "catch_clause",    "conditional_expression", NULL};
static const char *const CX_OPS_JS[] = {"&&", "||", "??", NULL};

static const char *const CX_KINDS_PY[] = {
    "if_statement",           "elif_clause",   "for_statement",
    "while_statement",        "except_clause", "boolean_operator",
    "conditional_expression", "if_clause",     NULL};

/* Go: gocyclo-aligned decision kinds (if/for/case clauses of the three
 * switch forms; Go has no ternary; else-if is a nested if_statement so
 * each branch increments by itself) plus && and || inside
 * binary_expression. Contract: docs/LANGUAGES.md §Go.4. */
static const char *const CX_KINDS_GO[] = {"if_statement", "for_statement",      "expression_case",
                                          "type_case",    "communication_case", NULL};
static const char *const CX_OPS_GO[] = {"&&", "||", NULL};

/* C# (SPRINT-13, Track D wave 1): the five named defining constructs
 * with a real body are symbols; the canonical span is the whole
 * declaration (definition extent). Bodies are `block` or, for
 * expression-bodied members, the grammar's `arrow_expression_clause`
 * -- both clauses per kind. Interface/abstract methods (no body) are
 * honestly NOT symbols; property/event accessors are a recorded
 * descope (docs/LANGUAGES.md C# section 2). */
static const char Q_CSHARP_FUNCTIONS[] =
    "(method_declaration name: (identifier) @fname body: (block) @fbody) @fexpr"
    " (method_declaration name: (identifier) @fname"
    "  body: (arrow_expression_clause) @fbody) @fexpr"
    " (constructor_declaration name: (identifier) @fname"
    "  body: (block) @fbody) @fexpr"
    " (constructor_declaration name: (identifier) @fname"
    "  body: (arrow_expression_clause) @fbody) @fexpr"
    " (local_function_statement name: (identifier) @fname"
    "  body: (block) @fbody) @fexpr"
    " (local_function_statement name: (identifier) @fname"
    "  body: (arrow_expression_clause) @fbody) @fexpr"
    " (operator_declaration operator: _ @fname"
    "  body: (block) @fbody) @fexpr"
    " (operator_declaration operator: _ @fname"
    "  body: (arrow_expression_clause) @fbody) @fexpr"
    " (destructor_declaration name: (identifier) @fname"
    "  body: (block) @fbody) @fexpr";

/* C# (SPRINT-14): property/event accessors with a real body are symbols.
 * The accessor_declaration's `name` field IS the keyword token (verified
 * against the pinned grammar: `get`/`set`/`add`/`remove`); the C side
 * synthesizes the honest qualified name `Declaring.get` from the
 * accessor_list's owner (`property_declaration` / `event_declaration`
 * `name` field). Auto-property accessors (`get;`) have no body and never
 * match. This closes a real accounting hole: accessor decisions were
 * previously counted toward NOTHING (properties are not symbols, and
 * class members have no enclosing function). Contract:
 * docs/LANGUAGES.md C# section 2. */
static const char Q_CSHARP_ACCESSORS[] =
    "(accessor_declaration body: (block) @fbody) @fexpr"
    " (accessor_declaration body: (arrow_expression_clause) @fbody) @fexpr";

/* C# import directives: the C side decides plain / static / alias
 * shape from the directive's children (the path child's text is the
 * dotted path as written; `static` is an anonymous token; the alias
 * form carries the field `name` identifier and an anonymous `equals`).
 * docs/LANGUAGES.md C# section 5. */
static const char Q_CSHARP_IMPORTS[] = "(using_directive) @ist";

/* C# main fact (SPRINT-13): a method_declaration named Main whose
 * modifier set carries `static` (accessibility NOT required -- C#
 * accepts non-public entry points; the fact fires on the declaration
 * as parsed). The C side walks the declaration's named `modifier`
 * children (verified: individual modifier nodes, no wrapper). */
static const char Q_CSHARP_MAIN[] = "(method_declaration name: (identifier) @jname) @jdecl";

/* C# top-level-statements fact (SPRINT-13): a compilation_unit with a
 * `global_statement` direct child IS the program entry point (C# 9
 * semantics -- a cheap parse fact, the same class as the Go
 * package_clause and the Java main fact). */
static const char Q_CSHARP_TOP[] = "(compilation_unit (global_statement)) @gs";

/* C# module surface: top-level type declarations are export
 * candidates; the `public` modifier decides exportedness. The C side
 * checks (a) the declaration's modifier children for `public` and
 * (b) the top-level parent walk (namespace nesting and preprocessor
 * wrappers are climbed; type nesting is not -- the verified node
 * walk). Multiple public types per file are all candidates (C# has no
 * one-public-type-per-file rule). Members are not module surface v1.
 * docs/LANGUAGES.md C# section 6. */
static const char Q_CSHARP_EXPORTS[] = "(class_declaration name: (identifier) @tname) @tdecl"
                                       " (interface_declaration name: (identifier) @tname) @tdecl"
                                       " (struct_declaration name: (identifier) @tname) @tdecl"
                                       " (enum_declaration name: (identifier) @tname) @tdecl"
                                       " (record_declaration name: (identifier) @tname) @tdecl";

/* C# decision kinds (verified against the pinned grammar's symbol
 * table, docs/LANGUAGES.md C# section 4): classic loops + the
 * switch_section case-label check (a default-only section is not a
 * decision -- applied in C by the family hook below, the anonymous
 * `case` token) + switch expression arms + catch clauses and their
 * `when` filters + the ternary (named `conditional_expression` -- the
 * verified name; the pre-adoption `ternary_expression` guess would not
 * have compiled) + && / || / ?? inside binary_expression. */
static const char *const CX_KINDS_CSHARP[] = {"if_statement",
                                              "for_statement",
                                              "foreach_statement",
                                              "while_statement",
                                              "do_statement",
                                              "switch_section",
                                              "switch_expression_arm",
                                              "catch_clause",
                                              "catch_filter_clause",
                                              "conditional_expression",
                                              NULL};
static const char *const CX_OPS_CSHARP[] = {"&&", "||", "??", NULL};

/* Rust (SPRINT-15, Track D wave 1): the named defining constructs with a
 * real body are symbols -- free functions, impl methods, trait default
 * methods (all `function_item`), plus the ITEM-LEVEL named closures: a
 * const_item / static_item whose value IS a closure_expression (the
 * const/static promotion, docs/LANGUAGES.md Rust section 2 -- a named
 * function-value binding at module scope; a const/static whose value is
 * not a closure is a named constant, not a symbol). Local `let`-bound
 * closures are NEVER symbols (the deliberate divergence from Go's
 * promoted locals: the binding lives inside the enclosing function's
 * span already -- inclusive counting, nothing hidden). The canonical
 * span is the whole defining construct (definition extent, OBS-2). */
static const char Q_RUST_FUNCTIONS[] =
    "(function_item name: (identifier) @fname body: (block) @fbody) @fexpr"
    " (const_item name: (identifier) @fname"
    "  value: (closure_expression) @fbody) @fexpr"
    " (static_item name: (identifier) @fname"
    "  value: (closure_expression) @fbody) @fexpr";

/* Rust (SPRINT-15): trait method signatures and extern-block function
 * declarations ARE symbols (the Java SPRINT-14 discipline through the
 * same q_bodyless slot) -- the uniform bodyless node of the pinned
 * grammar is `function_signature_item` (trait declaration_list items
 * AND foreign_mod_item items, verified at adoption); the declaration
 * itself is the definition extent, complexity exactly 1.
 * `macro_rules!` definitions are ALSO symbols here (docs/LANGUAGES.md
 * Rust section 2): a named defining construct whose complexity is
 * exactly 1 BY CONSTRUCTION -- macro bodies are token trees, no
 * decision node parses inside them (verified at adoption). */
static const char Q_RUST_BODYLESS[] = "(function_signature_item name: (identifier) @fname) @fexpr"
                                      " (macro_definition name: (identifier) @fname) @fexpr";

/* Rust comments: line_comment covers // and doc comments (the doc
 * markers are children INSIDE the comment span -- consumed verbatim, no
 * doc-tree model). BUGFIX OC002-R: block_comment joins the same comment
 * channel -- the nodejs/node audit caught OC002 missing every block
 * comment marker in vendored crates (astronomy.rs:430, hex_float.rs:318,
 * float_traits.rs:359) because only line_comment was queried. */
static const char Q_RUST_COMMENTS[] = "(line_comment) @comment (block_comment) @comment";

/* Rust import channels (SPRINT-15): (a) `use_declaration` nodes -- the
 * C side expands the argument use-tree into leaf specifiers (the head
 * keywords crate/self/super are NAMED nodes whose text is the keyword;
 * brace groups expand prefix::leaf per child; use_as_clause records the
 * pre-alias path); (b) the bodyless `mod_item` (`mod name;`) -- the
 * mod-tree channel records `mod <name>` (a real reference: Rust
 * compiles the file; it pushes NO import binding -- declaring a module
 * is not using any of its items). The negated-field pattern (`!body`)
 * matches only file-module declarations, never inline mods.
 * Path-attributed mods (`#[path = ...]`) are dropped in C by the
 * previous-sibling attribute walk (the attribute moves the file;
 * probing the conventional name would fabricate a WRONG edge).
 * docs/LANGUAGES.md Rust section 5. */
static const char Q_RUST_IMPORTS[] = "(use_declaration) @ist"
                                     " (mod_item name: (identifier) @imodname !body) @imod";

/* Rust module surface (SPRINT-15): top-level source_file items with
 * PLAIN pub visibility -- the modifier node's exact text `pub` decides
 * in C (pub(crate)/pub(super)/pub(in path) carry extra tokens and are
 * NOT module surface: restricted visibility does not cross the crate
 * boundary, Rust's own rule). Methods are not surface (the Go method
 * rule); macros are not surface (#[macro_export] is a recorded
 * boundary); a pub use re-export is import-channel data, not an export
 * candidate. The query constrains every capture to direct source_file
 * children, so nested items never become candidates.
 * docs/LANGUAGES.md Rust section 6. */
static const char Q_RUST_EXPORTS[] =
    "(source_file (function_item (visibility_modifier) @rvis name: (identifier) @rname))"
    " (source_file (struct_item (visibility_modifier) @rvis name: (type_identifier) @rname))"
    " (source_file (enum_item (visibility_modifier) @rvis name: (type_identifier) @rname))"
    " (source_file (type_item (visibility_modifier) @rvis name: (type_identifier) @rname))"
    " (source_file (const_item (visibility_modifier) @rvis name: (identifier) @rname))"
    " (source_file (static_item (visibility_modifier) @rvis name: (identifier) @rname))"
    " (source_file (trait_item (visibility_modifier) @rvis name: (type_identifier) @rname))"
    " (source_file (mod_item (visibility_modifier) @rvis name: (identifier) @rname))";

/* Rust main fact (SPRINT-15): a `function_item` named `main` that is a
 * DIRECT child of source_file claims the file (the Go package_clause
 * class of cheap parse facts -- this claims src/bin/<name>.rs binaries,
 * which the pack glob cannot reach: they are not named main.rs). The
 * C side checks the name; the source_file anchor keeps nested/impl
 * methods out. */
static const char Q_RUST_MAIN[] = "(source_file (function_item name: (identifier) @jname) @jdecl)";

/* Rust decision kinds (verified against the pinned grammar's
 * node-types, docs/LANGUAGES.md Rust section 4): the four loop/branch
 * expression kinds (`if let` is an if_expression with a let_condition
 * and `while let` a while_expression -- there are NO separate if-let/
 * while-let node kinds in the pinned grammar; `else if` is a nested
 * if_expression, so each branch increments by itself, the Go
 * discipline) + ONE decision per match ARM (an arm with alternative
 * patterns `a | b` is still one arm -- one exhaustive split of the
 * same value space, gocyclo's case-clause discipline; pinned by
 * fixture) + the `?` propagation (try_expression) + && / || inside
 * binary_expression. */
static const char *const CX_KINDS_RUST[] = {"if_expression",
                                            "while_expression",
                                            "for_expression",
                                            "loop_expression",
                                            "match_arm",
                                            "try_expression",
                                            NULL};
static const char *const CX_OPS_RUST[] = {"&&", "||", NULL};

/* Ruby (SPRINT-16, Track D wave 1): the two defining constructs with a
 * real body are symbols -- `method` (plain def, endless defs are the
 * SAME node) and `singleton_method` (def self.x / def Const.x). The
 * name field is one of THREE verified node kinds (identifier / setter /
 * operator) -- the wildcard capture takes whatever node it is and the
 * symbol name is the name node's text as written. The canonical span is
 * the whole defining construct (definition extent, OBS-2).
 * Contract: docs/LANGUAGES.md Ruby section 2. */
static const char Q_RUBY_FUNCTIONS[] = "(method name: _ @fname body: _ @fbody) @fexpr"
                                       " (singleton_method name: _ @fname body: _ @fbody) @fexpr";

/* Ruby (SPRINT-16): EMPTY methods (`def foo; end`) have NO body field
 * (verified at adoption) -- they ARE symbols, the Java SPRINT-14
 * discipline through the same q_bodyless slot: the whole definition is
 * the span, complexity exactly 1. The negated-field pattern cannot
 * match a bodyful method twice (the functions query above keeps its
 * body requirement). Contract: docs/LANGUAGES.md Ruby section 2. */
static const char Q_RUBY_BODYLESS[] = "(method name: _ @fname !body) @fexpr"
                                      " (singleton_method name: _ @fname !body) @fexpr";

/* Ruby comments: one kind covers `#` line comments AND `=begin`/=end`
 * blocks (verified at adoption; consumed verbatim, no doc model). */
static const char Q_RUBY_COMMENTS[] = "(comment) @comment";

/* Ruby import channel (SPRINT-16): require/require_relative CALLS --
 * the query captures every call's method field + argument list and the
 * C side filters the two names (receiver forms like `Kernel.require
 * 'x'` keep the same method field shape). The argument guard (exactly
 * ONE static string argument) is applied in C. The recorded specifier
 * carries its own channel tag (`require_relative p` / `require p` --
 * the Rust `mod ` precedent). docs/LANGUAGES.md Ruby section 5. */
static const char Q_RUBY_IMPORTS[] =
    "(call method: (identifier) @imeth arguments: (argument_list) @ial) @ist";

/* Ruby module surface (SPRINT-16): top-level `class` and `module`
 * declarations (the name node's text AS WRITTEN: constant or
 * scope_resolution -- `class Foo::Bar` records `Foo::Bar`) plus
 * top-level constant assignments (the left side must be a plain
 * `constant`). Ruby has no file-scope visibility modifier (everything a
 * loaded file defines is globally visible), so there is NO
 * exportedness filter. The query constrains every capture to direct
 * `program` children, so nested classes/modules and member constants
 * never become candidates. `class << self` (singleton_class) has no
 * name and is never surface. docs/LANGUAGES.md Ruby section 6. */
static const char Q_RUBY_EXPORTS[] = "(program (class name: (_) @cname) @cdef)"
                                     " (program (module name: (_) @cname) @cdef)"
                                     " (program (assignment left: (constant) @cname) @cdef)";

/* Ruby decision kinds (verified against the pinned grammar's node-types
 * AND a live parse, docs/LANGUAGES.md Ruby section 4): the block forms
 * if/unless/while/until/for (else is never a decision; elsif is its own
 * node, so each branch increments by itself, the Go discipline) + ONE
 * decision per when clause of a case (comma-separated multiple patterns
 * are ONE clause -- gocyclo's case-clause discipline) + ONE decision per
 * in_clause of a case_match (an if_guard does NOT count separately: a
 * failing guard falls through to the NEXT clause, part of the same
 * split) + rescue clauses (ensure is not a decision) + the five postfix
 * modifier forms (each its own named node) + the ternary (conditional).
 * NOTE: the ANONYMOUS keyword tokens SHARE these type strings in the
 * pinned grammar (`if`, `when`, `rescue`, ...) -- the shared complexity
 * walker matches kinds on NAMED nodes only (the SPRINT-16 hardening)
 * or every Ruby count would be roughly double. */
static const char *const CX_KINDS_RUBY[] = {"if",
                                            "elsif",
                                            "unless",
                                            "while",
                                            "until",
                                            "for",
                                            "when",
                                            "in_clause",
                                            "rescue",
                                            "rescue_modifier",
                                            "if_modifier",
                                            "unless_modifier",
                                            "while_modifier",
                                            "until_modifier",
                                            "conditional",
                                            NULL};
/* Ruby ops: && / || / and / or -- the low-precedence keyword forms
 * branch exactly like their symbol forms. The container node is
 * `binary` (the verified name; every other language keeps the shared
 * `binary_expression` default through the cx_ops_node descriptor
 * slot). */
static const char *const CX_OPS_RUBY[] = {"&&", "||", "and", "or", NULL};

/* PHP (SPRINT-19, Track E wave-2 completion): the two defining
 * constructs with a real body are symbols -- `function_definition`
 * (top-level and nested) and `method_declaration`. The name field is a
 * `name` node; the canonical span is the whole defining construct
 * (definition extent, OBS-2). Anonymous constructs (anonymous_function
 * closures, arrow_function, anonymous_class) are NOT symbols -- the
 * Ruby blocks precedent: their decisions count inward, inclusive
 * (they sit INSIDE the enclosing body's subtree, so the shared walker
 * reaches them with no extra rule). Contract: docs/LANGUAGES.md PHP
 * section 2. */
static const char Q_PHP_FUNCTIONS[] =
    "(function_definition name: _ @fname body: (compound_statement) @fbody) @fexpr"
    " (method_declaration name: _ @fname body: (compound_statement) @fbody) @fexpr";

/* PHP (SPRINT-19): EMPTY methods -- interface signatures and `abstract`
 * declarations -- carry NO body field (verified at adoption); they ARE
 * symbols, the Java SPRINT-14 discipline through the same q_bodyless
 * slot: the whole declaration is the span, complexity exactly 1. Only
 * method_declaration can be bodyless (a function_definition always has
 * a body). The negated-field pattern cannot match a bodyful method
 * twice (the functions query above keeps its body requirement).
 * Contract: docs/LANGUAGES.md PHP section 2. */
static const char Q_PHP_BODYLESS[] = "(method_declaration name: _ @fname !body) @fexpr";

/* PHP comments: line, block and doc comments are ONE `comment` node
 * kind (verified at adoption; consumed verbatim, no doc model) -- the
 * shared Q_COMMENTS already matches it, so q_comments stays NULL.
 * PHP 8 attributes are `attribute` nodes, not comments. */

/* PHP import channel (SPRINT-19): the two contracted channels in one
 * query, each match carrying @ist:
 *   - a `namespace_use_declaration` (the use surface: plain, aliased,
 *     function/const and grouped forms; the C side expands the clauses
 *     -- one import + one bind per clause, the Rust use-tree
 *     precedent);
 *   - a require/include EXPRESSION with a static string argument
 *     (@iarg): the query-level half of the argument guard -- a dynamic
 *     argument (a variable, a concatenation like the probe's
 *     `__DIR__ . '/x.php'` binary_expression, an interpolated string)
 *     simply does not match, so it records NOTHING; the C side still
 *     re-checks the exact-one-static-string shape (never guessed).
 * Channel tags travel in the specifier (`require p` etc., the Rust
 * `mod ` precedent). docs/LANGUAGES.md PHP section 5. */
static const char Q_PHP_IMPORTS[] = "(namespace_use_declaration) @ist"
                                    " (require_expression (string) @iarg) @ist"
                                    " (require_once_expression (string) @iarg) @ist"
                                    " (include_expression (string) @iarg) @ist"
                                    " (include_once_expression (string) @iarg) @ist";

/* PHP module surface (SPRINT-19): top-level class / interface / trait /
 * enum declarations and top-level function_definition names, AS
 * WRITTEN, plus the enum's `enum_case` members and top-level
 * const_declaration const_element names. PHP has no file-scope
 * visibility filter on namespace members (all of them are public
 * surface -- the Ruby precedent), so there is NO exportedness filter.
 * Top-level means a DIRECT child of `program` (statement-form
 * namespaces leave declarations there -- verified) or of a braced
 * namespace's body (a compound_statement). Nested classes and class
 * members never become candidates. docs/LANGUAGES.md PHP section 6. */
static const char Q_PHP_EXPORTS[] =
    "(program (class_declaration name: (name) @cname))"
    " (program (interface_declaration name: (name) @cname))"
    " (program (trait_declaration name: (name) @cname))"
    " (program (enum_declaration name: (name) @cname))"
    " (program (function_definition name: (name) @cname))"
    " (program (const_declaration (const_element (name) @cname)))"
    " (namespace_definition body: (compound_statement (class_declaration name: (name) @cname)))"
    " (namespace_definition body: (compound_statement (interface_declaration name: (name) @cname)))"
    " (namespace_definition body: (compound_statement (trait_declaration name: (name) @cname)))"
    " (namespace_definition body: (compound_statement (enum_declaration name: (name) @cname)))"
    " (namespace_definition body: (compound_statement (function_definition name: (name) @cname)))"
    " (namespace_definition body: (compound_statement"
    "   (const_declaration (const_element (name) @cname))))"
    " (enum_case name: (name) @cname)";

/* PHP decision kinds (verified against the pinned grammar AND a live
 * parse, docs/LANGUAGES.md PHP section 4): if_statement (elseif is its
 * own else_if_clause node, so each branch increments by itself, the Go
 * discipline; else is a bare else_clause, not a decision) + while/do/
 * for/foreach + ONE decision per case_statement (a default arm is the
 * DISTINCT default_statement node and counts 0 -- the gocyclo
 * discipline) + ONE decision per match arm (a comma condition list is
 * ONE match_conditional_expression arm -- the Ruby when-clause
 * discipline; the match_default_expression arm IS an arm) + catch
 * clauses (try and finally are not decisions) + the ternary
 * conditional_expression (the full `?:` and the short `?:` form are
 * the SAME node). `??` is a binary_expression and NOT a decision.
 * All kind strings are named node types: no anonymous collision (the
 * SPRINT-16 named-only match stays). */
static const char *const CX_KINDS_PHP[] = {"if_statement",
                                           "else_if_clause",
                                           "while_statement",
                                           "do_statement",
                                           "for_statement",
                                           "foreach_statement",
                                           "case_statement",
                                           "match_conditional_expression",
                                           "match_default_expression",
                                           "catch_clause",
                                           "conditional_expression",
                                           NULL};
/* PHP ops: && / || / and / or -- the low-precedence keyword forms
 * branch exactly like their symbol forms. The container node is the
 * shared `binary_expression` default (cx_ops_node stays NULL). */
static const char *const CX_OPS_PHP[] = {"&&", "||", "and", "or", NULL};

/* C (SPRINT-20, wave-2): the defining construct is `function_definition`
 * -- C functions cannot nest, so every definition is a translation-unit
 * (or preprocessor-guarded) one. The grammar has NO name field: the
 * symbol name is the identifier at the BOTTOM of the declarator chain
 * (plain `void f(void)`, pointer returns `char *dup(const char *)`,
 * parenthesized and function-pointer-return shapes all wrap it --
 * verified by the adoption probe, scripts/probe_c.c). The capture
 * carries the whole function_declarator and the C branch at the match
 * site resolves the identifier by descending `declarator` fields, never
 * guessed. Prototypes (declarations with a function_declarator) are NOT
 * symbols: unlike the Java abstract-method case the definition normally
 * exists in the same analysis root, and counting both would double every
 * function and give OC007 two anchors per name (one uncovered from the
 * header). The header's API surface is the exports query's job instead.
 * Contract: docs/LANGUAGES.md C section 2. */
static const char Q_C_FUNCTIONS[] = "(function_definition"
                                    "  declarator: (_) @fname"
                                    "  body: (compound_statement) @fbody) @fexpr";

/* C main fact (SPRINT-20): the entry-point parse fact is a function
 * DEFINITION (a prototype names nothing that runs) whose plain-identifier
 * name is `main` -- the same cheap-parse-fact class as the Go
 * `package main` clause and the Rust main fn. The C branch compares the
 * captured name text; a main behind an #ifdef wrapper still matches
 * (C functions cannot nest, so any function_definition named main is a
 * candidate -- the honest over-claim direction, OC006 severity is INFO). */
static const char Q_C_MAIN[] = "(function_definition"
                               "  declarator: (function_declarator declarator: (identifier) @jname)"
                               "  body: (compound_statement) @jdecl)";

/* C import channel (SPRINT-20): the ONE directive kind, one match per
 * include with the path child captured -- the C side classifies the two
 * honest static shapes (string_literal = the quoted form -> `include p`;
 * system_lib_string = the angle form -> `system p`) and records NOTHING
 * for a macro path (identifier/call_expression: the payload is not
 * static text, never guessed). Channel tags travel in the specifier
 * (the Rust `mod ` precedent). docs/LANGUAGES.md C section 5. */
static const char Q_C_IMPORTS[] = "(preproc_include path: (_) @ipath) @ist";

/* C module surface (SPRINT-20): top-level declarations AS PARSED, the
 * exportedness filter being C's own internal-linkage rule -- a top-level
 * declaration carrying a `static` storage-class specifier is NOT module
 * surface (the C# public-modifier precedent, inverted: C's default is
 * external, `static` narrows). The query matches candidate kinds ANYWHERE
 * and the C side climbs preprocessor wrappers (#ifndef include guards
 * wrap every conventional header) and `extern "C"` blocks through the
 * parent chain; the immediate non-wrapper parent must be translation_unit.
 * Captured: function definitions, declarations (prototypes, objects,
 * arrays, multi-declarator lines -- each declarator separately), type
 * definitions, struct/union/enum specifiers with BOTH a name and a body
 * (a bare `struct point p;` merely uses the tag), and object-like /
 * function-like macros. Enum constant names (enumerator) are file-scope
 * in C but NOT module surface v1 -- a documented boundary, honest and
 * pinned by fixture. docs/LANGUAGES.md C section 6. */
static const char Q_C_EXPORTS[] = "(function_definition) @fdef"
                                  " (declaration) @decl"
                                  " (type_definition) @tdef"
                                  " (struct_specifier) @sspec"
                                  " (union_specifier) @uspec"
                                  " (enum_specifier) @espec"
                                  " (preproc_def) @pdef"
                                  " (preproc_function_def) @pfdef";

/* C decision kinds (verified against the pinned grammar AND a live parse,
 * docs/LANGUAGES.md C section 4): if_statement (`else if` is a NESTED
 * if_statement inside an else_clause, so each branch increments by
 * itself, the Go discipline; a bare else_clause is not a decision) +
 * while/do/for + ONE decision per case_statement that carries a `value`
 * field (a `default:` arm is the SAME node type WITHOUT the value -- the
 * family guard in the walker counts it 0, the gocyclo discipline;
 * fall-through `case 2: case 3:` is two nodes, two decisions) + the
 * ternary conditional_expression. && and || are anonymous tokens inside
 * the shared binary_expression container (cx_ops_node stays NULL).
 * Preprocessor conditionals (#if/#ifdef/#elif) are NOT decisions:
 * they select code at COMPILE time, the analysis runs on raw source,
 * and no preprocessed configuration exists to tie a count to. */
static const char *const CX_KINDS_C[] = {"if_statement",
                                         "while_statement",
                                         "do_statement",
                                         "for_statement",
                                         "case_statement",
                                         "conditional_expression",
                                         NULL};
/* C ops: && / || only -- standard C has no keyword operator spellings
 * (iso646.h is a header the analysis never preprocesses). */
static const char *const CX_OPS_C[] = {"&&", "||", NULL};

/* C++ (SPRINT-21, wave-2 close-out): the defining construct is the SAME
 * `function_definition` node as C (the C grammar is inlined at generation
 * time), so the query text is identical -- but the shape universe is
 * wider: free functions, inline methods (inside a class body),
 * out-of-class definitions (`void S::f()`), constructors (no type
 * field), destructors (`~S`), operator overloads and TEMPLATED
 * functions (template_declaration wraps the definition) all match, and
 * the symbol name is resolved by the declarator-chain walk extended for
 * the cpp node kinds (field_identifier, qualified_identifier's name
 * field, destructor_name and operator_name carried AS WRITTEN). Member
 * declarations without a body are `declaration`/`field_declaration`
 * nodes, not function_definitions -- never symbols (the C prototype
 * discipline). Lambdas are anonymous constructs (the Ruby blocks
 * precedent): NOT symbols, their decisions count inward. Contract:
 * docs/LANGUAGES.md C++ section 2. */
static const char Q_CPP_FUNCTIONS[] = "(function_definition"
                                      "  declarator: (_) @fname"
                                      "  body: (compound_statement) @fbody) @fexpr";

/* C++ main fact (SPRINT-21): the same parse-fact class as C -- a
 * free-standing function DEFINITION whose declarator chain bottoms at a
 * plain identifier named `main`. The query text is Q_C_MAIN verbatim
 * (verified against the pinned cpp grammar by the adoption probe): the
 * identifier-only inner declarator keeps member functions (field
 * identifiers), out-of-class definitions (qualified identifiers) and
 * destructors out, so a class with a method `main` claims nothing --
 * the honest reading of the C++ entry model, OC006 severity INFO. */
static const char Q_CPP_MAIN[] =
    "(function_definition"
    "  declarator: (function_declarator declarator: (identifier) @jname)"
    "  body: (compound_statement) @jdecl)";

/* C++ import channel (SPRINT-21): the SAME directive kind as C -- C++
 * uses the preprocessor's include model unchanged (verified by the
 * probe: string_literal / system_lib_string / identifier path children).
 * The `using` family (using_declaration, alias_declaration,
 * using-directive, namespace aliases) records NOTHING in v1: no honest
 * file mapping exists without a manifest, and none is invented. Channel
 * tags travel in the specifier (the Rust `mod ` precedent). Contract:
 * docs/LANGUAGES.md C++ section 5. */
static const char Q_CPP_IMPORTS[] = "(preproc_include path: (_) @ipath) @ist";

/* C++ module surface (SPRINT-21): top-level declarations AS PARSED with
 * C++'s own internal-linkage filter. The toplevel climb is C's extended
 * with the two C++ wrapper kinds -- named namespace_definition bodies
 * (the PHP namespace precedent: the members are the file's surface) and
 * template_declaration (a wrapper around class/struct/function
 * templates); an ANONYMOUS namespace is internal linkage and every
 * candidate inside it is excluded (the C `static` rule generalized).
 * Captured: function definitions, declarations (every declarator-field
 * child separately), type definitions, the alias_declaration (`using X
 * = Y;` -- C++'s typedef spelling), struct/union/enum/class specifiers
 * with BOTH a name and a body, and macros. Class members are NOT module
 * surface (the class is the surface unit -- the C# type-nesting
 * precedent); enumerator constants stay the documented C boundary.
 * Contract: docs/LANGUAGES.md C++ section 6. */
static const char Q_CPP_EXPORTS[] = "(function_definition) @fdef"
                                    " (declaration) @decl"
                                    " (type_definition) @tdef"
                                    " (struct_specifier) @sspec"
                                    " (union_specifier) @uspec"
                                    " (enum_specifier) @espec"
                                    " (class_specifier) @cspec"
                                    " (alias_declaration) @adef"
                                    " (preproc_def) @pdef"
                                    " (preproc_function_def) @pfdef";

/* C++ decision kinds (verified against the pinned grammar AND a live
 * parse, docs/LANGUAGES.md C++ section 4): C's table verbatim (the C
 * statement nodes are inlined into the cpp grammar -- else-if is a
 * NESTED if_statement, the case_statement carries the `value` field
 * family guard) PLUS the two C++ statement kinds: for_range_loop (the
 * C++11 range-for is its OWN node type, not a for_statement) and
 * catch_clause (each handler is a branch into the handler -- the PHP
 * catch discipline; try/finally-like shapes are not decisions).
 * Preprocessor conditionals are not decisions (the C boundary). */
static const char *const CX_KINDS_CPP[] = {
    "if_statement",           "while_statement", "do_statement",
    "for_statement",          "for_range_loop",  "case_statement",
    "conditional_expression", "catch_clause",    NULL};
/* C++ ops: && / || (the keyword spellings need iso646.h, which the
 * analysis never preprocesses -- the C boundary). */
static const char *const CX_OPS_CPP[] = {"&&", "||", NULL};

/* Kotlin symbols (SPRINT-22, docs/LANGUAGES.md Kotlin section 2): a
 * function_declaration WITH a function_body -- free functions, methods,
 * extension functions (the receiver lives inside the `user_type`, so the
 * declaration's ONLY direct `simple_identifier` child is the name;
 * probed), generic/suspend/inline functions (modifiers and type
 * parameters are separate children; the wrapper adds no extent, the C++
 * template precedent). A body-less declaration (abstract/interface
 * members) is NOT a symbol -- the C prototype discipline: Kotlin has no
 * prototypes, so every real definition carries a body (block or `=`
 * expression, the SAME function_body node). Anonymous functions and
 * lambdas are anonymous_function/lambda_literal nodes: anonymous
 * constructs (the Ruby blocks precedent), decisions count inward. */
static const char Q_KT_FUNCTIONS[] = "(function_declaration"
                                     "  (simple_identifier) @fname"
                                     "  (function_body) @fbody) @fexpr";

/* Kotlin main fact (SPRINT-22): a top-level function DEFINITION named
 * `main` -- the source_file-anchored query (the Rust precedent) keeps
 * class/object members out, so `class App { fun main() }` claims
 * nothing (probed); the body requirement keeps nothing out at top level
 * (top-level functions cannot be abstract). The name text check happens
 * in C (the Rust branch shape). The entry model is honest: `fun main()`
 * and `fun main(args: Array<String>)` both match (the parameters are
 * not part of the shape); OC006 severity INFO. */
static const char Q_KT_MAIN[] = "(source_file (function_declaration"
                                "  (simple_identifier) @jname"
                                "  (function_body)))";

/* Kotlin import channel (SPRINT-22): every import_header of the file
 * (the import_list wrapper is never matched -- the header is the fact).
 * The C side classifies the three shapes from the header's children:
 * the dotted `identifier` text is the path AS WRITTEN; a
 * wildcard_import child makes it a package claim (the Java `.*`
 * asterisk-marker record); an import_alias child leaves the bind name
 * as the ORIGINAL last segment (the alias is local surface detail; the
 * reference still proves the original declaration is used -- the
 * over-mark direction for OC005, never a narrowing predicate). A member
 * import `a.b.C.f` (the object-member shape) is the AMBIGUOUS member
 * record: the path stays AS WRITTEN with a NULL bind (whole-file claim,
 * the C++ include discipline) and the resolver matches BOTH declared
 * readings. docs/LANGUAGES.md Kotlin section 5. */
static const char Q_KT_IMPORTS[] = "(import_header (identifier) @ipath) @ist";

/* Kotlin module surface (SPRINT-22): the named top-level declarations.
 * Kotlin has NO internal-linkage filter beyond `private`: a private
 * top-level declaration is file-visible only and never surface (the C
 * `static` rule's Kotlin spelling); public (the default) and internal
 * (module-visible) surface. The C side checks the parent chain is the
 * source_file (Kotlin has no wrapper nodes: no climb needed) and the
 * declaration's modifiers for `private`. Captured: function
 * definitions (a top-level function always has a body), class /
 * interface / enum declarations (ALL are class_declaration nodes in
 * the pinned grammar -- probed: `interface` and `enum class` are the
 * anonymous `interface`/`enum` tokens), object declarations,
 * property declarations (the val/var member shape; property accessors
 * are the property's parts, never surface), type aliases. Enum entries
 * and class members are not module surface (the type-nesting
 * precedent). docs/LANGUAGES.md Kotlin section 6. */
static const char Q_KT_EXPORTS[] = "(function_declaration) @fdef"
                                   " (class_declaration) @cdecl"
                                   " (object_declaration) @odecl"
                                   " (property_declaration) @pdecl"
                                   " (type_alias) @talias";

/* Kotlin package fact (SPRINT-22): the one package_header's dotted
 * identifier text, recorded as a parse hint (the Go package_clause
 * channel). The resolver v1-kotlin keys on it (the declared-fact
 * channel; docs/LANGUAGES.md Kotlin section 5). */
static const char Q_KT_PACKAGE[] = "(package_header (identifier) @pkg)";

/* Kotlin comments (SPRINT-22): the pinned grammar's two comment node
 * kinds (the Java pair with Kotlin's multiline spelling). The
 * shebang_line node is the shebang hint's source -- the shared
 * line-based shebang scan already covers it. */
static const char Q_KT_COMMENTS[] = "(line_comment) @comment (multiline_comment) @comment";

/* Kotlin accessors (SPRINT-22, the C# precedent): property accessors
 * with a real body are symbols -- a getter/setter body carries real
 * decisions that would otherwise count toward NOTHING (properties are
 * not symbols and class members have no enclosing function; the C#
 * accounting-hole note applies verbatim). The C side synthesizes the
 * honest qualified name `Prop.get` / `Prop.set` from the
 * property_declaration owner's variable_declaration identifier. A
 * body-less accessor (`get` = delegate to the backing field) never
 * matches. docs/LANGUAGES.md Kotlin section 2. */
static const char Q_KT_ACCESSORS[] = "(getter (function_body) @fbody) @fexpr"
                                     " (setter (function_body) @fbody) @fexpr";

/* Kotlin decision kinds (SPRINT-22, verified against the pinned grammar
 * AND a live parse, docs/LANGUAGES.md Kotlin section 4): if_expression
 * (else-if is a NESTED if_expression, the Java discipline),
 * when_entry (EVERY entry counts including the else arm -- the Rust
 * match_arm precedent: each arm is an explicit branch), for_statement,
 * while_statement, do_while_statement, catch_block (each handler is a
 * branch -- the Java catch discipline; finally is not a decision),
 * elvis_expression (Kotlin's conditional-expression spelling, the C#
 * `??` op precedent -- but the pinned grammar gives it its OWN node
 * type, so it is a KIND here), and the two boolean-operator containers
 * conjunction_expression / disjunction_expression (Kotlin has NO shared
 * binary_expression: `&&` and `||` are distinct node types, so the
 * ops mechanism -- which counts anonymous tokens inside ONE container
 * type -- cannot express them; as kinds each named node counts exactly
 * once per occurrence, the identical semantics, verified by the
 * hand-counted test). Preprocessor-free language: no more kinds. */
static const char *const CX_KINDS_KT[] = {
    "if_expression",          "when_entry",  "for_statement",    "while_statement",
    "do_while_statement",     "catch_block", "elvis_expression", "conjunction_expression",
    "disjunction_expression", NULL};

/* Kotlin symbol parameter lists: function_value_parameters carries the
 * named `parameter` nodes (lambda_parameters are the anonymous-function
 * shape and are not symbol parameters). */
static const char *const PL_KT[] = {"function_value_parameters", NULL};

/* Swift symbols (SPRINT-23, docs/LANGUAGES.md Swift section 2): the
 * WITH-BODY rule, the Kotlin discipline. A `function_declaration` with
 * its `function_body` field -- free functions, methods, extension
 * methods (the receiver is the EXTENSION declaration, not part of the
 * function: the declaration's own name field is the name -- probed),
 * static/class methods (the modifiers carry the keyword; the wrapper
 * adds no extent, the C++ template precedent), nested functions,
 * generic functions (type_parameters are separate children). Swift has
 * no prototypes, so every real definition carries a body; a body-less
 * declaration (protocol REQUIREMENTS) is NOT a symbol -- EXCEPT the
 * protocol default body: the pinned grammar parses a requirement's
 * default body as a SIBLING wrapper (a second protocol_function_declaration
 * node carrying `{ statements }`, a DIRECT protocol_body child with the
 * `body` FIELD -- probed twice: the wrapper is NOT nested inside its
 * requirement), so the fourth alternative pairs the requirement with
 * its ADJACENT body wrapper (the `.` anchor) and promotes the default
 * implementation to a symbol the same way Kotlin promoted interface
 * default bodies (the C# interface-default precedent: a body carries
 * decisions that would otherwise count toward nothing; the span is the
 * requirement's own extent -- the wrapper adds none).
 * `init_declaration` / `deinit_declaration` with a body ARE symbols --
 * the C# constructor_declaration precedent (SPRINT-13); the pinned
 * grammar gives `init` no readable name node (the name FIELD is the
 * anonymous `init` token), so the C side synthesizes the honest
 * `init` / `deinit` spellings. Lambdas (lambda_literal) are anonymous
 * constructs (the Ruby blocks precedent): NOT symbols, decisions count
 * inward. */
static const char Q_SW_FUNCTIONS[] =
    "(function_declaration (simple_identifier) @fname (function_body) @fbody) @fexpr"
    " (init_declaration (function_body) @fbody) @fexpr"
    " (deinit_declaration (function_body) @fbody) @fexpr"
    " (protocol_body (protocol_function_declaration (simple_identifier) @fname)"
    "   . (protocol_function_declaration (statements) @fbody)) @fexpr";

/* Swift top-level-statement fact (SPRINT-23, the C# 9 SPRINT-13
 * precedent): the program entry point of an executable module is the
 * file with TOP-LEVEL CODE -- Swift's spec lets exactly one file per
 * module carry top-level statements (main.swift for executables). The
 * pinned grammar has no global_statement wrapper: the statements sit
 * as DIRECT source_file children (probed: `print("run")` is a
 * call_expression child of source_file; a top-level `let` is a
 * property_declaration child and is a DECLARATION, not code). Each
 * alternative is one statement shape; the fact records the file as an
 * entry parse fact (the Q_CS_TOP shape, Swift spelling). THE
 * DIRECTIVE-CONDITION EXCLUSION: the pinned grammar flattens `#if`
 * compilation directives -- the condition call (`#if compiler(>=5.9)`
 * on every SPM manifest) is a DIRECT source_file call_expression
 * SIBLING of the directive node (probed), so the @stmt capture plus
 * the C-side directive-builtin callee set (canImport/compiler/swift/
 * os/arch/targetEnvironment/sourceLocation/module) keeps the version
 * check out: a condition is not code. A conditionally-compiled
 * STATEMENT still claims (it IS executable top-level code). */
static const char Q_SW_TOP[] = "(source_file (call_expression) @stmt)"
                               " (source_file (assignment) @stmt)"
                               " (source_file (for_statement) @stmt)"
                               " (source_file (while_statement) @stmt)"
                               " (source_file (repeat_while_statement) @stmt)"
                               " (source_file (if_statement) @stmt)"
                               " (source_file (guard_statement) @stmt)"
                               " (source_file (do_statement) @stmt)"
                               " (source_file (switch_statement) @stmt)"
                               " (source_file (control_transfer_statement) @stmt)";

/* Swift import channel (SPRINT-23): every import_declaration of the
 * file. The dotted module path lives in ONE `identifier` node whose
 * children are the `simple_identifier` SEGMENTS joined by anonymous
 * `.` tokens (probed -- unlike Kotlin's single-text identifier, the C
 * side joins the segment texts). The optional import KIND is an
 * ANONYMOUS child token (`class`/`func`/`struct`/`enum`/`protocol`/
 * `typealias`/`var`/`let` -- probed); `@testable` / `@_exported` ride
 * in modifiers > attribute and never change the module. The C side
 * classifies the shapes (swift_import_shape): the module is the FIRST
 * segment (the compilation target, the declared-fact key); a kind-
 * scoped import with 2+ segments names a MEMBER (the last segment --
 * the over-mark direction, bounded by the declared facts). The pinned
 * grammar has NO import-alias shape (probed boundary:
 * `import struct Kit.Tag as T` does not parse -- recorded, never
 * guessed). docs/LANGUAGES.md Swift section 5. */
static const char Q_SW_IMPORTS[] = "(import_declaration (identifier) @ipath) @ist";

/* Swift module surface (SPRINT-23): the named top-level declarations.
 * Swift has NO internal-linkage filter below `private`/`fileprivate`:
 * a private or fileprivate top-level declaration is file-visible only
 * and never surface (the C `static` rule's Swift spelling; both
 * keywords ride modifiers > visibility_modifier > ANONYMOUS tokens --
 * the Kotlin shape verbatim, probed). public/open/internal (the
 * default) surface. The C side checks the parent chain is the
 * source_file (top-level code files keep every declaration flat --
 * probed) and the declaration's modifiers. Captured: function
 * definitions (a top-level function always has a body), type
 * declarations (class/struct/enum/extension/actor are ALL
 * class_declaration nodes -- the anonymous declaration_kind token
 * carries the keyword, probed; extensions surface under their extended
 * type name, the Kotlin extension-function discipline), protocol
 * declarations, property declarations (the stored let/var globals AND
 * top-level code bindings; property accessors are the property's
 * parts, never surface), type aliases. Enum entries and type members
 * are not module surface (the type-nesting precedent).
 * docs/LANGUAGES.md Swift section 6. */
static const char Q_SW_EXPORTS[] = "(function_declaration) @fdef"
                                   " (class_declaration) @cdecl"
                                   " (protocol_declaration) @pdecl"
                                   " (property_declaration) @prop"
                                   " (typealias_declaration) @talias";

/* Swift comments (SPRINT-23): the pinned grammar's two comment node
 * kinds (the Java pair; block comments are `multiline_comment` -- the
 * external scanner token -- and they NEST in Swift, probed). The
 * shebang_line node is the shebang hint's source -- the shared
 * line-based shebang scan already covers it. */
static const char Q_SW_COMMENTS[] = "(comment) @comment (multiline_comment) @comment";

/* Swift accessors (SPRINT-23, the C# SPRINT-14 precedent): property
 * accessor bodies ARE symbols -- the accounting-hole note applies
 * verbatim (properties are not symbols and type members have no
 * enclosing function). The pinned grammar nests them INSIDE the
 * property_declaration (probed: computed_getter/computed_setter sit in
 * a computed_property wrapper under the property's `computed_value`
 * FIELD; willset_clause/didset_clause sit in a willset_didset_block --
 * a PARENT CLIMB, not Kotlin's sibling walk). The implicit getter
 * (`var x: Int { return 2 }`, no `get` keyword) puts its statements
 * DIRECTLY in the computed_property -- the third alternative promotes
 * it to the same `Prop.get` symbol. An accessor with no statements
 * (an empty `didSet { }`) never matches -- the body-less accessor
 * rule. The C side synthesizes `Prop.get` / `Prop.set` /
 * `Prop.willSet` / `Prop.didSet` from the owner property's name.
 * docs/LANGUAGES.md Swift section 2. */
static const char Q_SW_ACCESSORS[] = "(computed_getter (statements) @fbody) @fexpr"
                                     " (computed_setter (statements) @fbody) @fexpr"
                                     " (computed_property (statements) @fbody) @fexpr"
                                     " (willset_clause (statements) @fbody) @fexpr"
                                     " (didset_clause (statements) @fbody) @fexpr";

/* Swift decision kinds (SPRINT-23, verified against the pinned grammar
 * AND a live parse, docs/LANGUAGES.md Swift section 4): if_statement
 * (else-if is a NESTED if_statement -- probed, the Java discipline),
 * guard_statement (the early-exit branch is an explicit branch), the
 * ternary_expression (the C# conditional_expression precedent),
 * switch_entry (EVERY arm counts including the default arm -- the Rust
 * match_arm precedent), for_statement, while_statement,
 * repeat_while_statement (Swift's do-while), catch_block (each handler
 * is a branch -- the Java catch discipline), nil_coalescing_expression
 * (the C# `??` op precedent -- but the pinned grammar gives it its OWN
 * node type, so it is a KIND here, the Kotlin elvis_expression
 * precedent), and the two boolean-operator containers
 * conjunction_expression / disjunction_expression (Swift has NO shared
 * binary_expression: `&&` and `||` are distinct node types, so the ops
 * mechanism -- which counts anonymous tokens inside ONE container type
 * -- cannot express them; as kinds each named node counts exactly once
 * per occurrence, the identical semantics, verified by the
 * hand-counted test). `#if` compilation directives are NOT a decision
 * kind -- the C/C++/C# packs count no preprocessor conditional (the
 * recorded boundary). */
static const char *const CX_KINDS_SW[] = {"if_statement",
                                          "guard_statement",
                                          "ternary_expression",
                                          "switch_entry",
                                          "for_statement",
                                          "while_statement",
                                          "repeat_while_statement",
                                          "catch_block",
                                          "nil_coalescing_expression",
                                          "conjunction_expression",
                                          "disjunction_expression",
                                          NULL};

/* Swift symbol parameter lists: the `parameter` nodes are DIRECT
 * children of the declaration (there is NO parameter-list wrapper in
 * the pinned grammar -- probed), so the list IS the declaration
 * (find_param_list checks the root first). init_declaration carries
 * parameters the same way. */
static const char *const PL_SW[] = {"function_declaration", "init_declaration", NULL};

/* Scala symbols (SPRINT-24, docs/LANGUAGES.md Scala section 2): the
 * WITH-BODY rule, the Kotlin discipline -- `function_definition` is by
 * construction a `def` with a body (free functions, methods, extension
 * and given-body methods, nested and generic defs); the bodyless
 * `function_declaration` (trait/abstract members) is NOT a symbol (the
 * C prototype discipline; Kotlin took the same boundary). Lambdas
 * (lambda_expression) are anonymous constructs: NOT symbols, decisions
 * count inward. The body field is a wildcard capture -- the probed
 * body shapes are `block`, an expression, and the Scala 3
 * `indented_block`; a field-qualified `_` matches all three (the
 * query compiles against the pinned grammar, verified by the live
 * parse). */
static const char Q_SC_FUNCTIONS[] =
    "(function_definition name: (identifier) @fname body: (_) @fbody) @fexpr";

/* Scala import channel (SPRINT-24): the WHOLE import_declaration is the
 * fact -- the C side joins the dotted `path` field segments (the path
 * AS WRITTEN) and classifies the trailing child:
 *   namespace_wildcard        -> `a.b.*` (BOTH the Scala 2 `_` and the
 *                                Scala 3 `*` spellings parse to the same
 *                                node -- probed; the Java asterisk-marker
 *                                record, whole-package fan-out);
 *   namespace_selectors       -> ONE record per selector (the Rust
 *                                use-tree expansion precedent): an
 *                                `identifier` selector claims
 *                                `a.b.C` and binds `C`; a rename
 *                                (as_renamed_identifier /
 *                                arrow_renamed_identifier) binds the
 *                                ORIGINAL name -- the alias is local
 *                                surface detail, never a narrowing
 *                                predicate (the Kotlin alias note);
 *   as_renamed_identifier     -> the Scala 3 tail rename `a.b.C as C2`
 *                                claims `a.b.C` and binds `C`;
 *   plain path                -> `a.b.C`: the bind follows the Kotlin
 *                                rule -- ONE segment or TWO segments
 *                                bind the LAST segment (the unambiguous
 *                                single-type record; in Scala packages
 *                                are routinely two segments deep, e.g.
 *                                `import a.b.C` IS the canonical class
 *                                import); THREE or more segments keep a
 *                                NULL bind -- the AMBIGUOUS MEMBER
 *                                shape (`a.b.C.f` is the object-member
 *                                import: binding `f` would under-mark
 *                                the object `C` that the member reading
 *                                actually uses, so the claim stays a
 *                                whole-file claim, the C++ include
 *                                discipline; the resolver matches BOTH
 *                                declared readings).
 * docs/LANGUAGES.md Scala section 5. */
static const char Q_SC_IMPORTS[] = "(import_declaration) @ist";

/* Scala module surface (SPRINT-24): the named top-level declarations.
 * The C side checks the parent chain is the compilation_unit (Scala has
 * no wrapper node for a top-level declaration; class members and
 * nested declarations fail it -- the type-nesting precedent) and the
 * declaration's modifiers for `private` (the Kotlin `private` filter;
 * `protected` is package/superclass-visible and stays surface -- the
 * Kotlin treatment of `internal`). Captured: function definitions (a
 * top-level `def` always has a body), class / object / trait / enum
 * definitions (case/sealed/abstract are anonymous modifier tokens on
 * the SAME class_definition node -- probed), type aliases (`type X =
 * ...`; `typealias` is NOT Scala syntax -- the probe caught exactly
 * that contract mistake), top-level val/var definitions (the pattern
 * field's simple `identifier` shape; a tuple pattern like
 * `val (a, b) = ...` records NOTHING -- the extraction is the honest
 * simple-name shape, never guessed). given/extension definitions are
 * NOT surface (unnamed by construction or container nodes whose member
 * defs are the surface -- the Swift extension precedent).
 * docs/LANGUAGES.md Scala section 6. */
static const char Q_SC_EXPORTS[] = "(function_definition) @fdef"
                                   " (class_definition) @cdecl"
                                   " (object_definition) @odecl"
                                   " (trait_definition) @tdef"
                                   " (enum_definition) @edef"
                                   " (type_definition) @talias"
                                   " (val_definition) @pdecl"
                                   " (var_definition) @pdecl";

/* Scala package fact (SPRINT-24): the FIRST package_clause's
 * package_identifier text (segments joined by anonymous `.` tokens, the
 * path AS WRITTEN -- the consumer reads only the first match, the Go
 * package_clause channel). Chained packages (`package a { package b {
 * ... } }`) record the OUTER clause -- a recorded v1 boundary, never
 * guessed. The resolver v1-scala keys on it (the declared-fact
 * channel). docs/LANGUAGES.md Scala section 5. */
static const char Q_SC_PACKAGE[] = "(package_clause (package_identifier) @pkg)";

/* Scala comments (SPRINT-24): the pinned grammar's two comment node
 * kinds (the Java pair with Scala's spelling; block comments NEST --
 * the external scanner's tokens, probed). */
static const char Q_SC_COMMENTS[] = "(comment) @comment (block_comment) @comment";

/* Scala main fact (SPRINT-24): the TWO entry spellings, both
 * name-checked in C (the Rust/Kotlin branch shape):
 *   - a `function_definition` NAMED `main` carrying a parameters list
 *     inside an `object_definition` (the JVM entry shape; the object
 *     need not be top-level -- the honest over-claim direction, the
 *     C #ifdef note, OC006 severity INFO);
 *   - a `function_definition` carrying an `@main` annotation (the
 *     Scala 3 spelling; the annotation's name field is checked).
 * docs/LANGUAGES.md Scala section 6. */
static const char Q_SC_MAIN[] =
    "(object_definition (template_body (function_definition name: (identifier) @jname"
    " (parameters)))) @jdecl"
    " (function_definition (annotation name: (type_identifier) @jname)) @jdecl";

/* Scala decision kinds (SPRINT-24, verified against the pinned grammar
 * AND a live parse, docs/LANGUAGES.md Scala section 4): if_expression
 * (else-if is a NESTED if_expression, the Java discipline; Scala's `if`
 * is an expression AND the ternary -- one kind), case_clause (EVERY
 * match/catch arm counts including the wildcard arm -- the Rust
 * match_arm precedent; the catch's case_block arms cover the catch
 * decision so there is NO separate catch kind: counting both would
 * double-count every caught arm), for_expression, while_expression,
 * do_while_expression, and infix_expression -- which counts ONLY for
 * the boolean operators `&&` / `||` (the operator is a NAMED
 * operator_identifier child, so the shared ops mechanism -- which
 * counts ANONYMOUS tokens inside one container type -- cannot express
 * it; the Java switch-group family special case pattern applies: the
 * C side gates the kind on the operator field's text). `match`
 * itself is not a kind (its arms are); Scala 3 indented match arms
 * still parse as case_clause nodes (the same kind); enum cases
 * (simple_enum_case) are NOT decisions. */
static const char *const CX_KINDS_SC[] = {
    "if_expression",    "case_clause", "for_expression", "while_expression", "do_while_expression",
    "infix_expression", NULL};

/* Scala symbol parameter lists: the `parameters` wrapper node (the
 * find_param_list preorder is safe: a function-type parameter's type is
 * a `function_type` whose arguments are type nodes, never a `parameters`
 * node, so the first hit is the declaration's own). */
static const char *const PL_SC[] = {"parameters", NULL};

typedef struct oc_lang_desc {
    const char *grammar;
    oc_lang_family family;
    const TSLanguage *(*lang_fn)(void);
    const char *q_functions;
    const char *q_imports;
    const char *q_exports;
    const char *const *cx_kinds;
    const char *const *cx_ops; /* anonymous operator tokens, NULL-terminated */
    const char *q_package;     /* per-file package-clause fact, or NULL */
    const char *q_comments;    /* NULL -> the shared Q_COMMENTS */
    const char *q_main;        /* per-file main-method fact, or NULL */
    const char *q_top;         /* per-file top-level-statements fact, or NULL */
    const char *q_bodyless;    /* SPRINT-14: bodyless-symbol query, or NULL (Java) */
    const char *q_accessors;   /* SPRINT-14: accessor query, or NULL (C#) */
    const char *cx_ops_node;   /* SPRINT-16: the binary-operator container node
                                * type, NULL -> the shared binary_expression
                                * default (Ruby: `binary`) */
} oc_lang_desc;

static const oc_lang_desc LANG_DESCRIPTORS[] = {
    {"javascript", OC_LANG_JS, tree_sitter_javascript, Q_JS_FUNCTIONS, Q_IMPORTS_JS, Q_EXPORTS_JS,
     CX_KINDS_JS, CX_OPS_JS, NULL, NULL, NULL, NULL, NULL, NULL, NULL},
    {"typescript", OC_LANG_JS, tree_sitter_typescript, Q_JS_FUNCTIONS, Q_IMPORTS_JS, Q_EXPORTS_JS,
     CX_KINDS_JS, CX_OPS_JS, NULL, NULL, NULL, NULL, NULL, NULL, NULL},
    {"tsx", OC_LANG_JS, tree_sitter_tsx, Q_JS_FUNCTIONS, Q_IMPORTS_JS, Q_EXPORTS_JS, CX_KINDS_JS,
     CX_OPS_JS, NULL, NULL, NULL, NULL, NULL, NULL, NULL},
    {"python", OC_LANG_PY, tree_sitter_python, Q_PY_FUNCTIONS, Q_IMPORTS_PY, Q_EXPORTS_PY,
     CX_KINDS_PY, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL},
    {"go", OC_LANG_GO, tree_sitter_go, Q_GO_FUNCTIONS, Q_IMPORTS_GO, Q_EXPORTS_GO, CX_KINDS_GO,
     CX_OPS_GO, Q_GO_PACKAGE, NULL, NULL, NULL, NULL, NULL, NULL},
    {"java", OC_LANG_JAVA, tree_sitter_java, Q_JAVA_FUNCTIONS, Q_JAVA_IMPORTS, Q_JAVA_EXPORTS,
     CX_KINDS_JAVA, CX_OPS_JAVA, NULL, Q_JAVA_COMMENTS, NULL, NULL, Q_JAVA_BODYLESS, NULL, NULL},
    {"csharp", OC_LANG_CSHARP, tree_sitter_c_sharp, Q_CSHARP_FUNCTIONS, Q_CSHARP_IMPORTS,
     Q_CSHARP_EXPORTS, CX_KINDS_CSHARP, CX_OPS_CSHARP, NULL, NULL, Q_CSHARP_MAIN, Q_CSHARP_TOP,
     NULL, Q_CSHARP_ACCESSORS, NULL},
    {"rust", OC_LANG_RUST, tree_sitter_rust, Q_RUST_FUNCTIONS, Q_RUST_IMPORTS, Q_RUST_EXPORTS,
     CX_KINDS_RUST, CX_OPS_RUST, NULL, Q_RUST_COMMENTS, Q_RUST_MAIN, NULL, Q_RUST_BODYLESS, NULL,
     NULL},
    {"ruby", OC_LANG_RUBY, tree_sitter_ruby, Q_RUBY_FUNCTIONS, Q_RUBY_IMPORTS, Q_RUBY_EXPORTS,
     CX_KINDS_RUBY, CX_OPS_RUBY, NULL, Q_RUBY_COMMENTS, NULL, NULL, Q_RUBY_BODYLESS, NULL,
     "binary"},
    {"php", OC_LANG_PHP, tree_sitter_php, Q_PHP_FUNCTIONS, Q_PHP_IMPORTS, Q_PHP_EXPORTS,
     CX_KINDS_PHP, CX_OPS_PHP, NULL, NULL, NULL, NULL, Q_PHP_BODYLESS, NULL, NULL},
    {"c", OC_LANG_C, tree_sitter_c, Q_C_FUNCTIONS, Q_C_IMPORTS, Q_C_EXPORTS, CX_KINDS_C, CX_OPS_C,
     NULL, NULL, Q_C_MAIN, NULL, NULL, NULL, NULL},
    {"cpp", OC_LANG_CPP, tree_sitter_cpp, Q_CPP_FUNCTIONS, Q_CPP_IMPORTS, Q_CPP_EXPORTS,
     CX_KINDS_CPP, CX_OPS_CPP, NULL, NULL, Q_CPP_MAIN, NULL, NULL, NULL, NULL},
    {"kotlin", OC_LANG_KOTLIN, tree_sitter_kotlin, Q_KT_FUNCTIONS, Q_KT_IMPORTS, Q_KT_EXPORTS,
     CX_KINDS_KT, NULL, Q_KT_PACKAGE, Q_KT_COMMENTS, Q_KT_MAIN, NULL, NULL, Q_KT_ACCESSORS, NULL},
    {"swift", OC_LANG_SWIFT, tree_sitter_swift, Q_SW_FUNCTIONS, Q_SW_IMPORTS, Q_SW_EXPORTS,
     CX_KINDS_SW, NULL, NULL, Q_SW_COMMENTS, NULL, Q_SW_TOP, NULL, Q_SW_ACCESSORS, NULL},
    {"scala", OC_LANG_SCALA, tree_sitter_scala, Q_SC_FUNCTIONS, Q_SC_IMPORTS, Q_SC_EXPORTS,
     CX_KINDS_SC, NULL, Q_SC_PACKAGE, Q_SC_COMMENTS, Q_SC_MAIN, NULL, NULL, NULL, NULL},
};
static TSNode match_capture(TSQuery *q, const TSQueryMatch *m, const char *cap_name) {
    for (uint32_t i = 0; i < m->capture_count; i++) {
        uint32_t name_len = 0;
        const char *name = ts_query_capture_name_for_id(q, m->captures[i].index, &name_len);
        if (strlen(cap_name) == name_len && memcmp(name, cap_name, name_len) == 0)
            return m->captures[i].node;
    }
    TSNode null_node;
    memset(&null_node, 0, sizeof(null_node));
    return null_node;
}

static char *node_text(oc_arena *a, TSNode n, const char *src) {
    uint32_t start = ts_node_start_byte(n);
    uint32_t end = ts_node_end_byte(n);
    if (end < start)
        return NULL;
    return oc_arena_strndup(a, src + start, (size_t)(end - start));
}

/* ---- SPRINT-17 (B3): parameter signature extraction ----------------
 * Contract: docs/SPRINT-17.md section 2. Ordered (name, type, default)
 * per parameter; raw type text, NULL when undeclared; splat/rest/
 * variadic/unnamed/destructuring collapse to the "..." marker so arity
 * stays caller-visible while markers stay out of type/rename diffs. */

typedef struct param_vec {
    oc_param *items;
    size_t n, cap;
    int oom;
    oc_arena *a;
} param_vec;

static void pv_push(param_vec *v, const char *name, const char *type, int has_default) {
    if (v->oom)
        return;
    if (v->n == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 4;
        oc_param *ni = (oc_param *)oc_arena_alloc(v->a, cap * sizeof(oc_param));
        if (!ni) {
            v->oom = 1;
            return;
        }
        if (v->n)
            memcpy(ni, v->items, v->n * sizeof(oc_param));
        v->items = ni;
        v->cap = cap;
    }
    oc_param *p = &v->items[v->n++];
    p->name = name;
    p->type = type;
    p->has_default = has_default;
}

static const char *field_text(oc_arena *a, TSNode n, const char *field, const char *src) {
    TSNode f = ts_node_child_by_field_name(n, field, (uint32_t)strlen(field));
    return ts_node_is_null(f) ? NULL : node_text(a, f, src);
}

/* First identifier-text descendant of `n` (used where a grammar wraps
 * the parameter name one level down, e.g. Java variable_declarator). */
static const char *first_identifier_text(oc_arena *a, TSNode n, const char *src) {
    if (ts_node_is_null(n))
        return NULL;
    uint32_t k = ts_node_child_count(n);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(n, i);
        if (strcmp(ts_node_type(c), "identifier") == 0)
            return node_text(a, c, src);
        const char *deep = first_identifier_text(a, c, src);
        if (deep)
            return deep;
    }
    return NULL;
}

static int node_is(TSNode n, const char *t) {
    return strcmp(ts_node_type(n), t) == 0;
}

/* The null TSNode value (all-zero), for "no node" results. (SPRINT-26) */
static TSNode null_tsnode(void) {
    TSNode n;
    memset(&n, 0, sizeof(n));
    return n;
}

/* Anonymous child token == text (byte compare against the source). */
static int node_has_anon_child_text(TSNode n, const char *src, const char *text) {
    uint32_t nc = ts_node_child_count(n);
    size_t tl = strlen(text);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(n, i);
        if (ts_node_is_named(c))
            continue;
        uint32_t s = ts_node_start_byte(c), e = ts_node_end_byte(c);
        if ((size_t)(e - s) == tl && memcmp(src + s, text, tl) == 0)
            return 1;
    }
    return 0;
}

/* Node-type membership in a NULL-terminated kind list (the complexity
 * kind tables and the per-language shape lists). (SPRINT-26) */
static int kind_in_list(const char *type, const char *const *list) {
    for (size_t i = 0; list[i]; i++) {
        if (strcmp(type, list[i]) == 0)
            return 1;
    }
    return 0;
}

/* TS type annotations arrive as `type_annotation` nodes whose text
 * starts with ":" -- trim it (and surrounding blanks) so type text is
 * comparable across languages that do not carry the colon. */
static const char *trim_type_colon(const char *t) {
    if (!t)
        return NULL;
    while (*t == ':' || *t == ' ' || *t == '\t')
        t++;
    return t;
}

/* First pre-order descendant of `root` whose type is one of `types`.
 * The function's own parameter list precedes any nested lambda's in
 * pre-order, so the first match is always the right one. */
static TSNode find_param_list(TSNode root, const char *const *types) {
    TSNode null_node;
    memset(&null_node, 0, sizeof(null_node));
    if (ts_node_is_null(root))
        return null_node;
    for (size_t i = 0; types[i]; i++)
        if (node_is(root, types[i]))
            return root;
    uint32_t k = ts_node_child_count(root);
    for (uint32_t i = 0; i < k; i++) {
        TSNode hit = find_param_list(ts_node_child(root, i), types);
        if (!ts_node_is_null(hit))
            return hit;
    }
    return null_node;
}

/* True when the parameter node carries a default: an assignment_pattern
 * child (JS), or an anonymous "=" child (the TS shapes where the value
 * sits directly on required_parameter). */
static int js_param_has_default(TSNode n) {
    uint32_t k = ts_node_child_count(n);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(n, i);
        if (node_is(c, "assignment_pattern"))
            return 1;
        if (!ts_node_is_named(c) && strcmp(ts_node_type(c), "=") == 0)
            return 1;
    }
    return 0;
}

static void extract_params_js(param_vec *v, TSNode list, oc_arena *a, const char *src) {
    uint32_t k = ts_node_child_count(list);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(list, i);
        if (!ts_node_is_named(c))
            continue;
        if (node_is(c, "identifier")) {
            pv_push(v, node_text(a, c, src), NULL, 0);
        } else if (node_is(c, "assignment_pattern")) {
            const char *nm = field_text(a, c, "left", src);
            pv_push(v, nm ? nm : "...", NULL, 1);
        } else if (node_is(c, "required_parameter")) {
            const char *nm = field_text(a, c, "pattern", src);
            const char *ty = trim_type_colon(field_text(a, c, "type", src));
            pv_push(v, nm ? nm : "...", ty, js_param_has_default(c));
        } else if (node_is(c, "optional_parameter")) {
            const char *nm = field_text(a, c, "pattern", src);
            const char *ty = trim_type_colon(field_text(a, c, "type", src));
            pv_push(v, nm ? nm : "...", ty, 1);
        } else if (node_is(c, "rest_pattern")) {
            pv_push(v, "...", NULL, 0);
        } else {
            pv_push(v, "...", NULL, 0); /* unknown named shape: arity stays visible */
        }
    }
}

static void extract_params_py(param_vec *v, TSNode list, oc_arena *a, const char *src) {
    uint32_t k = ts_node_child_count(list);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(list, i);
        if (!ts_node_is_named(c))
            continue;
        if (node_is(c, "identifier")) {
            pv_push(v, node_text(a, c, src), NULL, 0);
        } else if (node_is(c, "default_parameter") || node_is(c, "typed_default_parameter")) {
            const char *nm = field_text(a, c, "name", src);
            if (!nm)
                nm = first_identifier_text(a, c, src);
            const char *ty =
                node_is(c, "typed_default_parameter") ? field_text(a, c, "type", src) : NULL;
            pv_push(v, nm ? nm : "...", ty, 1);
        } else if (node_is(c, "typed_parameter")) {
            const char *nm = first_identifier_text(a, c, src);
            const char *ty = field_text(a, c, "type", src);
            pv_push(v, nm ? nm : "...", ty, 0);
        } else if (node_is(c, "list_splat_pattern") || node_is(c, "dictionary_splat_pattern")) {
            pv_push(v, "...", NULL, 0);
        } else {
            /* separator-shaped named nodes (bare *, **): no identifier
             * inside means it is a separator, not a parameter */
            if (first_identifier_text(a, c, src))
                pv_push(v, "...", NULL, 0);
        }
    }
}

/* Go (SPRINT-9): the compat (B3) signature of one parameter_declaration.
 * Go groups names: `(a, b int)` is ONE declaration with two name fields
 * sharing the type -- expand to one param per name so arity stays
 * honest. (SPRINT-26) */
static void go_push_param_declaration(param_vec *v, TSNode c, oc_arena *a, const char *src) {
    const char *ty = field_text(a, c, "type", src);
    size_t names = 0;
    const char *first_name = NULL;
    for (uint32_t j = 0; j < ts_node_child_count(c); j++) {
        TSNode ch = ts_node_child(c, j);
        if (ts_node_is_named(ch) && node_is(ch, "identifier")) {
            if (!first_name)
                first_name = node_text(a, ch, src);
            names++;
        }
    }
    if (!first_name && !ty)
        return; /* empty declaration slot */
    if (names > 1) {
        for (uint32_t j = 0; j < ts_node_child_count(c); j++) {
            TSNode ch = ts_node_child(c, j);
            if (ts_node_is_named(ch) && node_is(ch, "identifier")) {
                const char *nm = node_text(a, ch, src);
                pv_push(v, nm ? nm : "...", ty, 0);
            }
        }
    } else {
        pv_push(v, first_name ? first_name : "...", ty, 0);
    }
}

static void extract_params_go(param_vec *v, TSNode list, oc_arena *a, const char *src) {
    uint32_t k = ts_node_child_count(list);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(list, i);
        if (!ts_node_is_named(c))
            continue;
        if (node_is(c, KIND_PARAMETER_DECLARATION)) {
            go_push_param_declaration(v, c, a, src);
        } else if (node_is(c, "variadic_parameter_declaration")) {
            const char *nm = field_text(a, c, "name", src);
            const char *ty = field_text(a, c, "type", src);
            pv_push(v, nm ? nm : "...", ty, 0);
        } else {
            pv_push(v, "...", NULL, 0);
        }
    }
}

static void extract_params_java(param_vec *v, TSNode list, oc_arena *a, const char *src) {
    uint32_t k = ts_node_child_count(list);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(list, i);
        if (!ts_node_is_named(c))
            continue;
        if (node_is(c, "formal_parameter")) {
            const char *ty = field_text(a, c, "type", src);
            TSNode vd = ts_node_child_by_field_name(c, "name", 4);
            /* java variable names are `identifier`; type names are
             * `type_identifier`, so the first identifier descendant is
             * the parameter name even when the name field is absent. */
            const char *nm = ts_node_is_null(vd) ? NULL : first_identifier_text(a, vd, src);
            if (!nm)
                nm = first_identifier_text(a, c, src);
            pv_push(v, nm ? nm : "...", ty, 0);
        } else if (node_is(c, "spread_parameter")) {
            const char *ty = field_text(a, c, "type", src);
            pv_push(v, "...", ty, 0);
        }
        /* receiver_parameter: implicit this, not caller-visible -- skip */
    }
}

static void extract_params_cs(param_vec *v, TSNode list, oc_arena *a, const char *src) {
    uint32_t k = ts_node_child_count(list);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(list, i);
        if (!ts_node_is_named(c))
            continue;
        if (node_is(c, "parameter")) {
            const char *ty = field_text(a, c, "type", src);
            const char *nm = field_text(a, c, "name", src);
            /* tree-sitter-c-sharp v0.24: `int b = 2` is parameter(type,
             * name, "=" expression) -- the "=" is an anonymous token
             * child (the expression surfaces as its concrete type, so
             * scanning for it would miss); same detection as JS. */
            int has_default = 0;
            for (uint32_t j = 0; j < ts_node_child_count(c); j++) {
                TSNode ch = ts_node_child(c, j);
                if (!ts_node_is_named(ch) && strcmp(ts_node_type(ch), "=") == 0) {
                    has_default = 1;
                    break;
                }
            }
            pv_push(v, nm ? nm : "...", ty, has_default);
        } else if (node_is(c, "parameter_array")) {
            const char *ty = field_text(a, c, "type", src);
            pv_push(v, "...", ty, 0);
        }
    }
}

static void extract_params_rust(param_vec *v, TSNode list, oc_arena *a, const char *src) {
    uint32_t k = ts_node_child_count(list);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(list, i);
        if (!ts_node_is_named(c))
            continue;
        if (node_is(c, "parameter")) {
            TSNode pat = ts_node_child_by_field_name(c, "pattern", 7);
            const char *ty = field_text(a, c, "type", src);
            const char *nm = (!ts_node_is_null(pat) && node_is(pat, "identifier"))
                                 ? node_text(a, pat, src)
                                 : "...";
            pv_push(v, nm, ty, 0);
        } else if (node_is(c, "self_parameter")) {
            pv_push(v, "self", NULL, 0);
        } else {
            pv_push(v, "...", NULL, 0);
        }
    }
}

/* PHP (SPRINT-19): the compat (B3) signature records the parameter name
 * WITHOUT the `$` sigil -- the `name` node child inside the grammar's
 * `variable_name` wrapper (whose own text carries the sigil). Raw type
 * text, and `has_default` from the `default_value` field (the value
 * sits behind an anonymous `=`, the C# detection). */
static const char *php_var_identifier(oc_arena *a, TSNode var, const char *src) {
    if (node_is(var, "name"))
        return node_text(a, var, src);
    uint32_t k = ts_node_child_count(var);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(var, i);
        if (ts_node_is_named(c) && node_is(c, "name"))
            return node_text(a, c, src);
    }
    return NULL;
}

/* The default is the default_value-FIELD child behind an anonymous
 * `=`; a node with no `=` child carries no default. */
static int php_param_has_default(TSNode n) {
    uint32_t k = ts_node_child_count(n);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(n, i);
        if (!ts_node_is_named(c) && strcmp(ts_node_type(c), "=") == 0)
            return 1;
    }
    return 0;
}

static void extract_params_php(param_vec *v, TSNode list, oc_arena *a, const char *src) {
    uint32_t k = ts_node_child_count(list);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(list, i);
        if (!ts_node_is_named(c))
            continue;
        if (node_is(c, "simple_parameter") || node_is(c, "property_promotion_parameter")) {
            TSNode nm_node = ts_node_child_by_field_name(c, "name", 4);
            const char *ty = field_text(a, c, "type", src);
            const char *nm = ts_node_is_null(nm_node) ? NULL : php_var_identifier(a, nm_node, src);
            pv_push(v, nm ? nm : "...", ty, php_param_has_default(c));
        } else if (node_is(c, KIND_VARIADIC_PARAMETER)) {
            const char *ty = field_text(a, c, "type", src);
            /* a variadic parameter collapses to the `...` marker: the
             * caller-visible arity still ends here (contract section 2) */
            pv_push(v, "...", ty, 0);
        } else {
            /* an unrecognized named shape collapses to ONE marker so
             * arity stays caller-visible */
            pv_push(v, "...", NULL, 0);
        }
    }
}

/* The parenthesized (and any other fieldless) declarator wrapper: its
 * single named child IS the inner declarator. Returns a null node when
 * there is none. (SPRINT-26) */
static TSNode c_first_named_child(TSNode n) {
    uint32_t k = ts_node_child_count(n);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(n, i);
        if (ts_node_is_named(c))
            return c;
    }
    return null_tsnode();
}

/* C (SPRINT-20): the identifier at the BOTTOM of a declarator chain --
 * the shared name-resolution for functions, typedefs and object
 * declarators. The chain is linked by `declarator` fields (verified by
 * the adoption probe): function_declarator, pointer_declarator,
 * attributed_declarator and array_declarator all carry one; the
 * PARENTHESIZED wrapper does NOT (the grammar packs its inner declarator
 * as a bare positional child -- seq('(', _declarator, ')')), so the walk
 * falls back to the first named child when the field is absent; the chain
 * ends at an identifier (objects and function names) or a type_identifier
 * (typedef names, `typedef struct point point_t`). The tag inside a
 * type-field specifier is NOT on the chain, so the two names never
 * collide. A chain that ends without either (gnu_asm_expression
 * declarators) resolves to NULL -- nothing is guessed.
 *
 * SPRINT-21 (the C++ adoption, probe-verified): the cpp grammar shares
 * the declarator-chain model and adds four shapes the walk handles
 * without changing ANY C behavior (none of the node kinds exist in a
 * tree-sitter-c tree):
 *   - field_identifier: the inline method's name field (a C tree's
 *     field_declaration_list does not exist);
 *   - qualified_identifier (`void S::f()`): the name is the `name` FIELD
 *     child -- the positional fallback would wrongly take the scope's
 *     namespace_identifier, so the field is checked explicitly;
 *   - destructor_name (`~S`): carried AS WRITTEN ("~S") -- returning the
 *     bare identifier would collide with the constructor of the same
 *     class;
 *   - operator_name (`operator==`): carried AS WRITTEN -- the node has
 *     no identifier child at all (both tokens are anonymous). */
static TSNode c_declarator_ident(TSNode n) {
    TSNode null_node;
    memset(&null_node, 0, sizeof(null_node));
    while (!ts_node_is_null(n)) {
        const char *t = ts_node_type(n);
        if (strcmp(t, "identifier") == 0 || strcmp(t, KIND_TYPE_IDENTIFIER) == 0 ||
            strcmp(t, "field_identifier") == 0 || strcmp(t, "operator_name") == 0)
            return n;
        if (strcmp(t, "qualified_identifier") == 0) {
            TSNode name = ts_node_child_by_field_name(n, "name", 4);
            /* the name child may itself be a destructor_name: return it
             * and let the next iteration apply the destructor rule */
            return name;
        }
        if (strcmp(t, "destructor_name") == 0)
            return n; /* as written: "~S" */
        TSNode next = ts_node_child_by_field_name(n, "declarator", 10);
        if (ts_node_is_null(next))
            /* the parenthesized wrapper (and any other fieldless
             * declarator shape): its single named child IS the inner
             * declarator */
            next = c_first_named_child(n);
        if (ts_node_is_null(next))
            return null_node;
        n = next;
    }
    return null_node;
}

/* C (SPRINT-20): the function's OWN parameter list. For the
 * function-pointer-return shape `int (*get_step(int n))(int)` the
 * declarator chain carries TWO function_declarators and BOTH parameter
 * lists are honest AST facts -- but they are NOT the same list: the
 * OUTER declarator is the returned function POINTER's type (its
 * parameter list `(int)` is the pointed-to signature, abstract), and the
 * INNER one (the declarator chain bottom, adjacent to the identifier) is
 * the function's own caller-visible list `(int n)`. The finder descends
 * the full declarator chain (positional fallback for the parenthesized
 * wrapper) and takes the LAST function_declarator -- the one adjacent to
 * the identifier. */
static TSNode c_own_param_list(TSNode fexpr) {
    TSNode null_node;
    memset(&null_node, 0, sizeof(null_node));
    TSNode n = ts_node_child_by_field_name(fexpr, "declarator", 10);
    TSNode last_fd = null_node;
    while (!ts_node_is_null(n)) {
        if (node_is(n, "function_declarator"))
            last_fd = n;
        if (strcmp(ts_node_type(n), "identifier") == 0 ||
            strcmp(ts_node_type(n), KIND_TYPE_IDENTIFIER) == 0)
            break;
        TSNode next = ts_node_child_by_field_name(n, "declarator", 10);
        if (ts_node_is_null(next))
            /* the parenthesized wrapper: positional named child */
            next = c_first_named_child(n);
        if (ts_node_is_null(next))
            break;
        n = next;
    }
    if (ts_node_is_null(last_fd))
        return null_node;
    return ts_node_child_by_field_name(last_fd, "parameters", 10);
}

/* C (SPRINT-20): the raw AS-WRITTEN type text of a parameter -- the
 * source slice from the parameter_declaration's start to the declarator's
 * start (the qualifier and the base type as written; the pointer is
 * declarator syntax and stays out), whitespace collapsed. An UNNAMED
 * (abstract) parameter has no declarator: the whole node's text is the
 * type, pointer shape included (`char *`). Never guessed. */
static char *c_param_type_text(oc_arena *a, TSNode decl, TSNode declarator, const char *src) {
    uint32_t start = ts_node_start_byte(decl);
    uint32_t end =
        ts_node_is_null(declarator) ? ts_node_end_byte(decl) : ts_node_start_byte(declarator);
    if (end < start)
        return NULL;
    char *out = oc_arena_alloc(a, (size_t)(end - start) + 1);
    if (!out)
        return NULL;
    size_t w = 0;
    int pending_space = 0;
    for (uint32_t i = start; i < end; i++) {
        char ch = src[i];
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f') {
            pending_space = w > 0;
            continue;
        }
        if (pending_space) {
            out[w++] = ' ';
            pending_space = 0;
        }
        out[w++] = ch;
    }
    out[w] = '\0';
    return w > 0 ? out : NULL;
}

/* C (SPRINT-20): the compat (B3) signature of a parameter_declaration --
 * the name is the declarator chain's bottom identifier (UNNAMED and
 * abstract parameters have none: the honest `...` marker with the type
 * recorded, arity stays caller-visible); the type is the as-written
 * slice (c_param_type_text). A variadic parameter collapses to the
 * `...` marker (the PHP convention); K&R old-style lists carry bare
 * identifier NAMES (types are declared after the closing paren, the
 * probe verified) -- each pushes its name with the type honestly
 * unknown. */
static void extract_params_c(param_vec *v, TSNode list, oc_arena *a, const char *src) {
    uint32_t k = ts_node_child_count(list);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(list, i);
        if (!ts_node_is_named(c))
            continue;
        if (node_is(c, KIND_PARAMETER_DECLARATION)) {
            TSNode dn = ts_node_child_by_field_name(c, "declarator", 10);
            TSNode id = ts_node_is_null(dn) ? dn : c_declarator_ident(dn);
            const char *nm = ts_node_is_null(id) ? NULL : node_text(a, id, src);
            char *ty = c_param_type_text(a, c, dn, src);
            pv_push(v, nm ? nm : "...", ty, 0);
        } else if (node_is(c, KIND_VARIADIC_PARAMETER)) {
            pv_push(v, "...", NULL, 0);
        } else if (node_is(c, "identifier")) {
            pv_push(v, node_text(a, c, src), NULL, 0);
        } else {
            /* an unrecognized named shape collapses to ONE marker so
             * arity stays caller-visible */
            pv_push(v, "...", NULL, 0);
        }
    }
}

/* C++ (SPRINT-21): the compat (B3) signature of one C++ parameter. The
 * C shapes carry over unchanged (parameter_declaration with the
 * declarator chain; the as-written type slice via c_param_type_text;
 * the bare `...` variadic_parameter). Two C++ additions, verified by
 * the adoption probe:
 *   - optional_parameter_declaration (`int b = 2`): C++'s default-argument
 *     shape -- the name and type slice work identically and the DEFAULT
 *     flag is recorded (the B3 signature's third slot), so a signature
 *     diff flags default-value changes;
 *   - variadic_parameter_declaration (`Args &&... args`): the parameter
 *     PACK -- it collapses to the `...` marker like every other
 *     non-ordinary form (arity stays caller-visible, markers stay out of
 *     name diffs, the PHP convention). */
/* (SPRINT-27 W6) the two declaration arms of extract_params_cpp shared
 * one body (the OC024 self-scan finding): the declarator-chain name
 * resolution and the type text, differing only in the default flag. */
static void cpp_param_decl_push(param_vec *v, TSNode c, oc_arena *a, const char *src,
                                int has_default) {
    TSNode dn = ts_node_child_by_field_name(c, "declarator", 10);
    TSNode id = ts_node_is_null(dn) ? dn : c_declarator_ident(dn);
    /* operator/destructor name nodes carry no parameter name: the
     * honest marker (their text is not an identifier) */
    const char *nm = NULL;
    if (!ts_node_is_null(id) && strcmp(ts_node_type(id), "identifier") == 0)
        nm = node_text(a, id, src);
    char *ty = c_param_type_text(a, c, dn, src);
    pv_push(v, nm ? nm : "...", ty, has_default);
}

static void extract_params_cpp(param_vec *v, TSNode list, oc_arena *a, const char *src) {
    uint32_t k = ts_node_child_count(list);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(list, i);
        if (!ts_node_is_named(c))
            continue;
        if (node_is(c, KIND_PARAMETER_DECLARATION)) {
            cpp_param_decl_push(v, c, a, src, 0);
        } else if (node_is(c, "optional_parameter_declaration")) {
            cpp_param_decl_push(v, c, a, src, 1);
        } else if (node_is(c, KIND_VARIADIC_PARAMETER) ||
                   node_is(c, "variadic_parameter_declaration")) {
            pv_push(v, "...", NULL, 0);
        } else {
            /* an unrecognized named shape collapses to ONE marker so
             * arity stays caller-visible */
            pv_push(v, "...", NULL, 0);
        }
    }
}

/* The Kotlin/Swift shared parameter tail (SPRINT-26): the default value
 * trails the parameter AT THE LIST LEVEL -- the pinned grammars make
 * `b: Int = 2` a parameter followed by an anonymous `=` + the expression
 * as SIBLINGS of the parameter (probed), so the next "=" at list level
 * marks THIS parameter defaulted -- and the vararg shape collapses to
 * the `...` marker (the C++ pack convention: arity stays caller-visible,
 * markers stay out of name diffs). */
static void pv_push_trailing_default(param_vec *v, TSNode list, uint32_t i, const char *nm,
                                     char *ty, int is_vararg) {
    int has_default = 0;
    uint32_t k = ts_node_child_count(list);
    if (i + 1 < k) {
        TSNode next = ts_node_child(list, i + 1);
        if (!ts_node_is_named(next) && strcmp(ts_node_type(next), "=") == 0)
            has_default = 1;
    }
    if (is_vararg)
        pv_push(v, "...", ty, 0);
    else
        pv_push(v, nm ? nm : "...", ty, has_default);
}

/* The Kotlin parameter's vararg marker: an ADJACENT parameter_modifiers
 * sibling carrying the anonymous `vararg` token (the probed shape -- the
 * modifier is a separate child BEFORE the parameter). (SPRINT-26) */
static int kt_param_is_vararg(TSNode list, uint32_t i, const char *src) {
    if (i == 0)
        return 0;
    TSNode prev = ts_node_child(list, i - 1);
    if (!ts_node_is_named(prev) || !node_is(prev, KIND_PARAMETER_MODIFIERS))
        return 0;
    uint32_t mc = ts_node_child_count(prev);
    for (uint32_t j = 0; j < mc; j++) {
        TSNode pm = ts_node_child(prev, j);
        if (ts_node_is_named(pm) && node_is(pm, "parameter_modifier") &&
            node_has_anon_child_text(pm, src, "vararg"))
            return 1;
    }
    return 0;
}

/* The Kotlin parameter's field-less shape: the name is the direct
 * simple_identifier child, the type the first type-ish child
 * (user_type / nullable_type / not_nullable_type / parenthesized_type /
 * function_type, as written). (SPRINT-26) */
static void kt_scan_name_type(TSNode c, oc_arena *a, const char *src, const char **nm, char **ty) {
    static const char *const KT_PARAM_TYPES[] = {"user_type",         "nullable_type",
                                                 "not_nullable_type", "parenthesized_type",
                                                 "function_type",     NULL};
    uint32_t pc = ts_node_child_count(c);
    for (uint32_t j = 0; j < pc; j++) {
        TSNode ch = ts_node_child(c, j);
        if (!ts_node_is_named(ch))
            continue;
        const char *t = ts_node_type(ch);
        if (!*nm && strcmp(t, KIND_SIMPLE_IDENTIFIER) == 0)
            *nm = node_text(a, ch, src);
        else if (!*ty && kind_in_list(t, KT_PARAM_TYPES))
            *ty = node_text(a, ch, src);
    }
}

/* Kotlin parameter extraction (SPRINT-22, docs/LANGUAGES.md Kotlin
 * section 3): the pinned grammar's `parameter` node has NO fields -- the
 * name is the direct `simple_identifier` child, the type the first
 * type-ish child (user_type / nullable_type / not_nullable_type /
 * parenthesized_type / function_type, as written) and the default value
 * trails an anonymous `=` token (the C# `=` detection). The `vararg`
 * modifier wraps its parameter in a SIBLING `parameter_modifiers` node
 * (probed: the modifier is a separate child BEFORE the parameter), so a
 * vararg parameter collapses to the `...` marker (the C++ pack
 * convention: arity stays caller-visible, markers stay out of name
 * diffs); the parameter itself is still named/typed and is skipped only
 * as a distinct entry. An unrecognized shape collapses to ONE marker. */
static void extract_params_kotlin(param_vec *v, TSNode list, oc_arena *a, const char *src) {
    uint32_t k = ts_node_child_count(list);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(list, i);
        if (!ts_node_is_named(c))
            continue;
        if (node_is(c, KIND_PARAMETER_MODIFIERS))
            continue; /* the vararg marker is handled with its parameter below */
        if (!node_is(c, "parameter"))
            continue;
        const char *nm = NULL;
        char *ty = NULL;
        kt_scan_name_type(c, a, src, &nm, &ty);
        pv_push_trailing_default(v, list, i, nm, ty, kt_param_is_vararg(list, i, src));
    }
}

/* The Swift parameter's positional type: the type is the named child
 * AFTER the anonymous `:` token (the type ALSO carries the `name` field
 * label in the generated parser -- a grammar quirk the probe caught:
 * field-name lookup cannot distinguish them, so the extraction is
 * positional, skipping the parameter_modifiers wrapper). A trailing
 * anonymous `...` child INSIDE the parameter marks the variadic shape. (SPRINT-26) */
static void swift_scan_type_vararg(TSNode c, oc_arena *a, const char *src, char **ty,
                                   int *is_vararg) {
    int seen_colon = 0;
    uint32_t pc = ts_node_child_count(c);
    for (uint32_t j = 0; j < pc; j++) {
        TSNode ch = ts_node_child(c, j);
        if (!ts_node_is_named(ch)) {
            const char *t = ts_node_type(ch);
            if (strcmp(t, ":") == 0)
                seen_colon = 1;
            else if (strcmp(t, "...") == 0)
                *is_vararg = 1;
            continue;
        }
        if (seen_colon && !*ty && !node_is(ch, KIND_PARAMETER_MODIFIERS))
            *ty = node_text(a, ch, src);
    }
}

/* Swift parameter extraction (SPRINT-23, docs/LANGUAGES.md Swift
 * section 3): the pinned grammar's `parameter` node carries the
 * external_name/name fields -- the name is the `name` field (a direct
 * simple_identifier; an external argument label rides the separate
 * `external_name` field and stays OUT of the name: the signature the
 * caller writes after the call-site label is the local name, the
 * honest as-written choice), the type is the named child AFTER the
 * anonymous `:` token (the type ALSO carries the `name` field label in
 * the generated parser -- a grammar quirk the probe caught: field-name
 * lookup cannot distinguish them, so the extraction is positional,
 * skipping the parameter_modifiers wrapper), and the default value
 * trails the parameter AT THE LIST LEVEL (the declaration node IS the
 * list: an anonymous `=` SIBLING followed by the declaration's
 * `default_value` field -- the Kotlin shape verbatim, probed). A
 * trailing anonymous `...` child INSIDE the parameter marks the
 * variadic shape: the parameter collapses to the `...` marker (the
 * C++ pack convention: arity stays caller-visible, markers stay out of
 * name diffs). Unreadable shapes collapse to ONE marker (never
 * guessed). */
static void extract_params_swift(param_vec *v, TSNode list, oc_arena *a, const char *src) {
    uint32_t k = ts_node_child_count(list);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(list, i);
        if (!ts_node_is_named(c) || !node_is(c, "parameter"))
            continue;
        const char *nm = field_text(a, c, "name", src);
        char *ty = NULL;
        int is_vararg = 0;
        swift_scan_type_vararg(c, a, src, &ty, &is_vararg);
        pv_push_trailing_default(v, list, i, nm, ty, is_vararg);
    }
}

/* Scala parameter extraction (SPRINT-24, docs/LANGUAGES.md Scala
 * section 3): the `parameter` node carries name/type/default_value
 * FIELDS (probed -- unlike Kotlin's field-less shape) and the class
 * variant (class_parameter) shares the same fields, so one extractor
 * serves both. A variadic parameter's type is a repeated_parameter_type
 * (the trailing `*` rides the type text) -- it collapses to the `...`
 * marker, the Kotlin vararg discipline. Implicit/using parameter
 * modifiers are anonymous tokens before the parameter node and are
 * invisible here. */
static void extract_params_scala(param_vec *v, TSNode list, oc_arena *a, const char *src) {
    uint32_t k = ts_node_child_count(list);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(list, i);
        if (!ts_node_is_named(c) || (!node_is(c, "parameter") && !node_is(c, "class_parameter")))
            continue;
        const char *nm = field_text(a, c, "name", src);
        char *ty = NULL;
        int is_vararg = 0;
        TSNode typ = ts_node_child_by_field_name(c, "type", 4);
        if (!ts_node_is_null(typ)) {
            TSNode inner = typ;
            /* the variadic shape: `items: String*` parses the type as a
             * repeated_parameter_type wrapper -- collapse to `...` */
            if (node_is(inner, "repeated_parameter_type")) {
                is_vararg = 1;
                inner = ts_node_child_by_field_name(inner, "type", 4);
            }
            ty = ts_node_is_null(inner) ? NULL : node_text(a, inner, src);
        }
        TSNode def = ts_node_child_by_field_name(c, "default_value", 13);
        int has_default = !ts_node_is_null(def);
        if (is_vararg) {
            pv_push(v, "...", ty, 0);
        } else {
            pv_push(v, nm ? nm : "...", ty, has_default);
        }
    }
}

static void extract_params_ruby(param_vec *v, TSNode list, oc_arena *a, const char *src) {
    uint32_t k = ts_node_child_count(list);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(list, i);
        if (!ts_node_is_named(c))
            continue;
        if (node_is(c, "identifier")) {
            pv_push(v, node_text(a, c, src), NULL, 0);
        } else if (node_is(c, "optional_parameter")) {
            /* tree-sitter-ruby v0.23.x: `b = 2` is optional_parameter
             * (fields name + value); no default_parameter node exists. */
            const char *nm = field_text(a, c, "name", src);
            pv_push(v, nm ? nm : "...", NULL, 1);
        } else if (node_is(c, "keyword_parameter")) {
            const char *nm = field_text(a, c, "name", src);
            TSNode val = ts_node_child_by_field_name(c, "value", 5);
            pv_push(v, nm ? nm : "...", NULL, ts_node_is_null(val) ? 0 : 1);
        } else {
            /* splat/hash_splat/block/forward/destructured_parameter and
             * every unknown shape render as the rest ellipsis */
            pv_push(v, "...", NULL, 0);
        }
    }
}
static const char *const PL_JS[] = {"formal_parameters", NULL};
static const char *const PL_PY[] = {"parameters", NULL};
static const char *const PL_GO[] = {"parameter_list", NULL};
static const char *const PL_JAVA[] = {"formal_parameters", NULL};
static const char *const PL_CS[] = {"parameter_list", NULL};
static const char *const PL_RUST[] = {"parameters", NULL};
static const char *const PL_RUBY[] = {"method_parameters", NULL};
static const char *const PL_PHP[] = {"formal_parameters", NULL};
static const char *const PL_C[] = {"parameter_list", NULL};

/* Per-family parameter-list node kinds and per-language filler -- the
 * LANG_DESCRIPTORS pattern for the signature channel. The C family's
 * list-finding bypass is a property of the FAMILY, not of the entry
 * (extract_params checks it separately). (SPRINT-26) */
typedef struct param_family_map {
    oc_lang_family family;
    const char *const *types;
    void (*fill)(param_vec *, TSNode, oc_arena *, const char *);
} param_family_map;

/* Kotlin (SPRINT-22): the declaration's own function_value_parameters
 * (find_param_list's preorder is safe: the receiver type carries no
 * parameter list of its own; a function-type parameter's type is a
 * nested function_type whose function_type_parameters is a DIFFERENT
 * node kind, so the first hit is the declaration's own). Swift
 * (SPRINT-23): parameters are DIRECT children of the declaration --
 * there is no parameter-list wrapper (probed), so find_param_list
 * matches fexpr ITSELF (the root-first check). Scala (SPRINT-24): the
 * `parameters` wrapper node (the Kotlin discipline). */
static const param_family_map PARAM_FAMILIES[] = {
    {OC_LANG_JS, PL_JS, extract_params_js},
    {OC_LANG_PY, PL_PY, extract_params_py},
    {OC_LANG_GO, PL_GO, extract_params_go},
    {OC_LANG_JAVA, PL_JAVA, extract_params_java},
    {OC_LANG_CSHARP, PL_CS, extract_params_cs},
    {OC_LANG_RUST, PL_RUST, extract_params_rust},
    {OC_LANG_RUBY, PL_RUBY, extract_params_ruby},
    {OC_LANG_PHP, PL_PHP, extract_params_php},
    /* the C family bypasses the generic preorder finder: the
     * function-pointer-return shape carries TWO parameter_lists and the
     * honest one is the OUTER function's (c_own_param_list); C++
     * (SPRINT-21) shares the machinery and extract_params_cpp adds the
     * C++ parameter shapes (default arguments, parameter packs) on top */
    {OC_LANG_C, PL_C, extract_params_c},
    {OC_LANG_CPP, PL_C, extract_params_cpp},
    {OC_LANG_KOTLIN, PL_KT, extract_params_kotlin},
    {OC_LANG_SWIFT, PL_SW, extract_params_swift},
    {OC_LANG_SCALA, PL_SC, extract_params_scala},
};

/* The family's signature channel, or NULL when the family has no
 * parameter-list shape in the tree. (SPRINT-26) */
static const param_family_map *extract_params_select(oc_lang_family family) {
    for (size_t i = 0; i < sizeof(PARAM_FAMILIES) / sizeof(PARAM_FAMILIES[0]); i++)
        if (PARAM_FAMILIES[i].family == family)
            return &PARAM_FAMILIES[i];
    return NULL;
}

/* Extracts the signature of the function whose defining construct is
 * `fexpr`. Returns 1 on success (params may be NULL/0 when the family
 * has no parameter list shape in the tree); 0 on arena exhaustion. */
static int extract_params(oc_arena *a, TSNode fexpr, oc_lang_family family, const char *src,
                          oc_param **out_params, size_t *out_n) {
    *out_params = NULL;
    *out_n = 0;
    const param_family_map *sel = extract_params_select(family);
    if (!sel)
        return 1;
    TSNode list;
    if (family == OC_LANG_C || family == OC_LANG_CPP) {
        list = c_own_param_list(fexpr);
    } else {
        list = find_param_list(fexpr, sel->types);
    }
    if (ts_node_is_null(list))
        return 1; /* no recognizable list: signature unknown, honest shape */
    param_vec v;
    memset(&v, 0, sizeof(v));
    v.a = a;
    sel->fill(&v, list, a, src);
    if (v.oom)
        return 0;
    *out_params = v.items;
    *out_n = v.n;
    return 1;
}

/*
 * Parse-error detection (BUG-1 fix): a tree containing ERROR or MISSING
 * nodes is a PARTIAL tree. Treating it as clean is the silent-partial-
 * analysis failure mode named in plan v1.1 -- a clean report must never
 * mean "nothing was analyzed". Clean files pay exactly one
 * ts_node_has_error call; the full walk runs only when errors exist.
 *
 * The walk is an iterative DFS over a linked stack served from the
 * analysis arena with a free list, so arena growth is bounded by the
 * peak frontier, not the whole tree. An arena allocation failure
 * degrades to reporting the error at the root span -- it never degrades
 * to silently passing.
 */
typedef struct err_frame {
    TSNode node;
    struct err_frame *next;
} err_frame;

/* Pushes every child of `n` onto the arena-stack DFS stack, reusing
 * frames from the free list first. Returns 1 on success; 0 when the
 * arena is exhausted -- the caller keeps its honest partial state (the
 * never-silently-pass degradation). (SPRINT-26) */
static int err_push_children(oc_arena *a, err_frame **stack, err_frame **free_list, TSNode n) {
    uint32_t n_children = ts_node_child_count(n);
    for (uint32_t i = 0; i < n_children; i++) {
        err_frame *nf = *free_list;
        if (nf) {
            *free_list = nf->next;
        } else {
            nf = (err_frame *)oc_arena_alloc(a, sizeof(*nf));
            if (!nf)
                return 0;
        }
        nf->node = ts_node_child(n, i);
        nf->next = *stack;
        *stack = nf;
    }
    return 1;
}

static void diagnose_tree(oc_arena *a, TSNode root, oc_parse_diagnostics *diag) {
    memset(diag, 0, sizeof(*diag));
    if (!ts_node_has_error(root))
        return;

    diag->had_error = 1;
    err_frame *free_list = NULL;
    err_frame *stack = NULL;
    size_t counted = 0;

    err_frame *root_frame = (err_frame *)oc_arena_alloc(a, sizeof(*root_frame));
    if (!root_frame)
        goto oom_root;
    root_frame->node = root;
    root_frame->next = NULL;
    stack = root_frame;

    while (stack) {
        err_frame *cur = stack;
        stack = cur->next;
        TSNode n = cur->node;
        cur->next = free_list;
        free_list = cur;

        if (ts_node_is_error(n) || ts_node_is_missing(n)) {
            if (counted == 0) {
                diag->first_line = (size_t)ts_node_start_point(n).row + 1;
                diag->first_col = (size_t)ts_node_start_point(n).column + 1;
            }
            counted++;
        }

        if (!err_push_children(a, &stack, &free_list, n)) {
            /* Out of arena mid-walk: keep the honest count so far; if we
             * never reached an error node, report the root. */
            if (counted > 0) {
                diag->error_nodes = counted;
                return;
            }
            goto oom_root;
        }
    }
    diag->error_nodes = counted;
    return;

oom_root:
    diag->error_nodes = 1;
    diag->first_line = (size_t)ts_node_start_point(root).row + 1;
    diag->first_col = (size_t)ts_node_start_point(root).column + 1;
}

/* Compiles one per-language query and reports failures with the
 * grammar's name; `detail` adds the tree-sitter err_type/offset suffix
 * (the comments channel's historical message omits it). Returns NULL
 * with *st set on failure. (SPRINT-26) */
static TSQuery *ts_query_compile(const TSLanguage *lang, const char *src, const char *grammar,
                                 const char *what, int detail, oc_status *st) {
    uint32_t err_off = 0;
    TSQueryError err_type = TSQueryErrorNone;
    TSQuery *q = ts_query_new(lang, src, (uint32_t)strlen(src), &err_off, &err_type);
    if (!q) {
        if (detail)
            oc_status_set(st, OC_ERR_INTERNAL,
                          "%s failed to compile for '%s' (err_type=%d, offset=%u)", what, grammar,
                          (int)err_type, err_off);
        else
            oc_status_set(st, OC_ERR_INTERNAL, "%s failed to compile for '%s'", what, grammar);
        return NULL;
    }
    return q;
}

/* The optional per-language channels: compiled only when the descriptor
 * carries a query, NULL otherwise. Returns 0 on compile failure (*st
 * set). (SPRINT-26) */
static int ts_optional_query(const TSLanguage *lang, const char *src, TSQuery **slot,
                             const char *grammar, const char *what, oc_status *st) {
    *slot = NULL;
    if (!src)
        return 1;
    *slot = ts_query_compile(lang, src, grammar, what, 1, st);
    return *slot != NULL;
}

/* One language entry: grammar install + every query channel compile +
 * the complexity tables. Returns 0 with *st set on any failure (the
 * caller stops without registering the entry). (SPRINT-26) */
static int ts_lang_entry_compile(oc_parser *p, struct oc_lang_entry *e, const oc_lang_desc *d,
                                 oc_status *st) {
    e->grammar = d->grammar;
    e->lang = d->lang_fn();
    if (!ts_parser_set_language(p->parser, e->lang)) {
        oc_status_set(st, OC_ERR_INTERNAL,
                      "grammar ABI mismatch for '%s' (grammar built for a "
                      "different tree-sitter language version?)",
                      e->grammar);
        return 0;
    }
    e->q_functions =
        ts_query_compile(e->lang, d->q_functions, e->grammar, "functions query", 1, st);
    if (!e->q_functions)
        return 0;
    const char *q_comments_src = d->q_comments ? d->q_comments : Q_COMMENTS;
    e->q_comments = ts_query_compile(e->lang, q_comments_src, e->grammar, "comments query", 0, st);
    if (!e->q_comments)
        return 0;
    e->q_imports = ts_query_compile(e->lang, d->q_imports, e->grammar, "imports query", 1, st);
    if (!e->q_imports)
        return 0;
    e->q_exports = ts_query_compile(e->lang, d->q_exports, e->grammar, "exports query", 1, st);
    if (!e->q_exports)
        return 0;
    e->q_exports_cjs = NULL;
    if (d->family == OC_LANG_JS) {
        /* BUGFIX N-3: the CommonJS export channel compiles for the
         * whole JS family (javascript / typescript / tsx). */
        if (!ts_optional_query(e->lang, Q_EXPORTS_JS_CJS, &e->q_exports_cjs, e->grammar,
                               "CommonJS exports query", st))
            return 0;
    }
    if (!ts_optional_query(e->lang, d->q_package, &e->q_package, e->grammar, "package query", st))
        return 0;
    if (!ts_optional_query(e->lang, d->q_main, &e->q_main, e->grammar, "main-fact query", st))
        return 0;
    if (!ts_optional_query(e->lang, d->q_top, &e->q_top, e->grammar, "top-level-statements query",
                           st))
        return 0;
    if (!ts_optional_query(e->lang, d->q_bodyless, &e->q_bodyless, e->grammar,
                           "bodyless-symbol query", st))
        return 0;
    if (!ts_optional_query(e->lang, d->q_accessors, &e->q_accessors, e->grammar, "accessor query",
                           st))
        return 0;
    e->family = d->family;
    e->cx_ops_node = d->cx_ops_node;
    e->cx_kinds = d->cx_kinds;
    e->cx_ops = d->cx_ops;
    return 1;
}

/* Creates the tree-sitter backend: the shared parser and every vendored grammar compiled with its
 * queries; NULL on any failure. */
oc_parser *oc_parser_ts_new(oc_arena *arena, oc_status *st) {
    oc_parser *p = (oc_parser *)oc_arena_alloc(arena, sizeof(oc_parser));
    if (!p) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory creating parser");
        return NULL;
    }
    memset(p, 0, sizeof(*p));
    p->backend_name = "tree-sitter";
    p->arena = arena;

    p->parser = ts_parser_new();
    if (!p->parser) {
        oc_status_set(st, OC_ERR_INTERNAL, "ts_parser_new failed");
        return NULL;
    }

    size_t n_desc = sizeof(LANG_DESCRIPTORS) / sizeof(LANG_DESCRIPTORS[0]);
    for (size_t i = 0; i < n_desc && i < OC_PARSER_MAX_LANGS; i++) {
        struct oc_lang_entry *e = &p->langs[p->n_langs];
        if (!ts_lang_entry_compile(p, e, &LANG_DESCRIPTORS[i], st))
            return NULL;
        p->n_langs++;
        ts_parser_reset(p->parser);
    }
    oc_status_clear(st);
    return p;
}

/* Deletes every per-language query and the shared parser. */
void oc_parser_ts_free(oc_parser *p) {
    if (!p)
        return;
    for (size_t i = 0; i < p->n_langs; i++) {
        if (p->langs[i].q_functions)
            ts_query_delete(p->langs[i].q_functions);
        if (p->langs[i].q_comments)
            ts_query_delete(p->langs[i].q_comments);
        if (p->langs[i].q_imports)
            ts_query_delete(p->langs[i].q_imports);
        if (p->langs[i].q_exports)
            ts_query_delete(p->langs[i].q_exports);
        if (p->langs[i].q_exports_cjs)
            ts_query_delete(p->langs[i].q_exports_cjs);
        if (p->langs[i].q_package)
            ts_query_delete(p->langs[i].q_package);
        if (p->langs[i].q_main)
            ts_query_delete(p->langs[i].q_main);
        if (p->langs[i].q_top)
            ts_query_delete(p->langs[i].q_top);
        if (p->langs[i].q_bodyless)
            ts_query_delete(p->langs[i].q_bodyless);
        if (p->langs[i].q_accessors)
            ts_query_delete(p->langs[i].q_accessors);
    }
    if (p->parser)
        ts_parser_delete(p->parser);
    p->parser = NULL;
}

static struct oc_lang_entry *find_lang(oc_parser *p, const char *grammar) {
    for (size_t i = 0; i < p->n_langs; i++) {
        if (strcmp(p->langs[i].grammar, grammar) == 0)
            return &p->langs[i];
    }
    return NULL;
}

/*
 * Cyclomatic complexity: decisions + operators inside the function body
 * (nested closures count toward the enclosing function -- inclusive by
 * design, so per-function numbers are additive-safe). Same arena-stack
 * DFS pattern as diagnose_tree; an arena OOM yields 0 = "not computed".
 */

/* Java (SPRINT-12): a classic switch group counts ONLY when it carries
 * a `case` label -- a default-only group is not a decision
 * (docs/LANGUAGES.md Java section). The label is a NAMED `switch_label`
 * child (verified against the pinned grammar's node-types); its
 * `case`/`default` head is an anonymous token. (SPRINT-26) */
static int java_switch_group_has_case(TSNode n, const char *src) {
    uint32_t gnc = ts_node_child_count(n);
    for (uint32_t gi = 0; gi < gnc; gi++) {
        TSNode gc = ts_node_child(n, gi);
        if (!ts_node_is_named(gc) || strcmp(ts_node_type(gc), "switch_label") != 0)
            continue;
        if (node_has_anon_child_text(gc, src, "case"))
            return 1;
    }
    return 0;
}

/* Scala (SPRINT-24): an infix_expression counts ONLY when its
 * `operator` field (a NAMED operator_identifier node -- probed) carries
 * `&&` or `||`; every other infix operator (+, -, ==, ...) is not a
 * decision. The shared ops mechanism reads ANONYMOUS tokens and cannot
 * express this container, so the kind is gated here (the Java
 * switch-group family-special-case pattern). (SPRINT-26) */
static int scala_infix_is_decision(TSNode n, const char *src) {
    TSNode op = ts_node_child_by_field_name(n, "operator", 8);
    if (ts_node_is_null(op))
        return 0;
    uint32_t s = ts_node_start_byte(op), e = ts_node_end_byte(op);
    size_t len = (size_t)(e - s);
    return (len == 2 && memcmp(src + s, "&&", 2) == 0) ||
           (len == 2 && memcmp(src + s, "||", 2) == 0);
}

/* The per-language decision gate for one named node whose type is in
 * the family's kind list: the Java classic switch group counts only
 * with a `case` label, the C# switch_section only with its anonymous
 * `case` head, the C/C++ case_statement only WITH a `value` field (the
 * `default:` arm is the SAME case_statement node WITHOUT one -- the
 * gocyclo discipline). Everything else counts. (SPRINT-26) */
static int cx_kind_counts(oc_lang_family family, TSNode n, const char *type, const char *src) {
    int is_case_group = 1;
    if (family == OC_LANG_JAVA && strcmp(type, "switch_block_statement_group") == 0)
        is_case_group = java_switch_group_has_case(n, src);
    if (family == OC_LANG_CSHARP && strcmp(type, "switch_section") == 0)
        is_case_group = node_has_anon_child_text(n, src, "case");
    if ((family == OC_LANG_C || family == OC_LANG_CPP) && strcmp(type, "case_statement") == 0)
        is_case_group = !ts_node_is_null(ts_node_child_by_field_name(n, "value", 5));
    if (family == OC_LANG_SCALA && strcmp(type, "infix_expression") == 0)
        is_case_group = scala_infix_is_decision(n, src);
    return is_case_group;
}

/* The operator-token scan: the family's binary-operator container
 * (`ops_node`, NULL -> the shared "binary_expression" default) counts
 * one decision per anonymous operator child matching the ops table. (SPRINT-26) */
static size_t count_node_ops(TSNode n, const char *const *ops, const char *ops_node,
                             const char *src) {
    if (!ops)
        return 0;
    const char *container = ops_node && ops_node[0] ? ops_node : "binary_expression";
    if (strcmp(ts_node_type(n), container) != 0)
        return 0;
    size_t count = 0;
    uint32_t nc = ts_node_child_count(n);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(n, i);
        if (ts_node_is_named(c))
            continue;
        uint32_t s = ts_node_start_byte(c), e = ts_node_end_byte(c);
        size_t len = (size_t)(e - s);
        for (size_t k = 0; ops[k]; k++) {
            if (strlen(ops[k]) == len && memcmp(src + s, ops[k], len) == 0)
                count++;
        }
    }
    return count;
}

static size_t count_complexity(oc_arena *a, TSNode body, const char *const *kinds,
                               const char *const *ops, const char *ops_node, const char *src,
                               oc_lang_family family) {
    size_t count = 0;
    err_frame *free_list = NULL;
    err_frame *stack;

    err_frame *root = (err_frame *)oc_arena_alloc(a, sizeof(*root));
    if (!root)
        return 0; /* OOM: report "not computed", never a wrong number */
    root->node = body;
    root->next = NULL;
    stack = root;

    while (stack) {
        err_frame *cur = stack;
        stack = cur->next;
        TSNode n = cur->node;
        cur->next = free_list;
        free_list = cur;

        const char *type = ts_node_type(n);
        /* SPRINT-16 (Ruby) hardening: decision kinds are matched on NAMED
         * nodes only. The pinned Ruby grammar labels the anonymous KEYWORD
         * tokens with the same type strings as the constructs they open
         * (`if`, `when`, `rescue`, ...) -- without the named check every
         * Ruby count would be roughly double. Verified by inspection that
         * no other language's kind list matches an anonymous node type, so
         * the existing tables are unaffected (the ops loop keeps its own
         * explicit anonymous-token read). */
        if (ts_node_is_named(n) && kind_in_list(type, kinds) &&
            cx_kind_counts(family, n, type, src))
            count++;
        count += count_node_ops(n, ops, ops_node, src);

        if (!err_push_children(a, &stack, &free_list, n))
            return count; /* partial count is still >= full-tree minimum (1 added by caller) */
    }
    return count;
}

/* JS import sources arrive as quoted strings; strip the outer quotes. */
static char *string_payload(oc_arena *a, TSNode n, const char *src) {
    uint32_t start = ts_node_start_byte(n);
    uint32_t end = ts_node_end_byte(n);
    if (end <= start)
        return NULL;
    const char *s = src + start;
    size_t len = (size_t)(end - start);
    if (len >= 2 && (s[0] == '\'' || s[0] == '"' || s[0] == '`') && s[len - 1] == s[0]) {
        s += 1;
        len -= 2;
    }
    return oc_arena_strndup(a, s, len);
}

/* ------------------------------------------------ module surface ------ */

/* --- CommonJS export extraction (BUGFIX N-3) ---------------------------
 * The helpers below classify what the Q_EXPORTS_JS_CJS query matched.
 * Contract: record every HONESTLY readable CommonJS export name; record
 * NOTHING for shapes whose names cannot be known without guessing. */

typedef enum {
    CJS_TARGET_NONE = 0, /* not a CommonJS export target */
    CJS_TARGET_WHOLE,    /* module.exports = rhs / exports = rhs */
    CJS_TARGET_MEMBER    /* module.exports.name = rhs / exports.name = rhs */
} cjs_target_kind;

/* Classifies a CJS assignment LEFT member_expression (by its exact
 * source text): CJS_TARGET_MEMBER sets *name to the exported name,
 * CJS_TARGET_WHOLE means the RHS shape decides, CJS_TARGET_NONE rejects
 * everything else (nested member chains like module.exports.a.b, foreign
 * objects like foo.exports, unwritable text). */
static cjs_target_kind cjs_classify_left(TSNode left, const char *src, char **name, oc_arena *a) {
    *name = NULL;
    char *t = node_text(a, left, src);
    if (!t)
        return CJS_TARGET_NONE;
    if (strcmp(t, "module.exports") == 0 || strcmp(t, "exports") == 0)
        return CJS_TARGET_WHOLE;
    static const char MODP[] = "module.exports.";
    static const char EXPP[] = "exports.";
    const char *rest = NULL;
    if (strncmp(t, MODP, sizeof(MODP) - 1) == 0)
        rest = t + sizeof(MODP) - 1;
    else if (strncmp(t, EXPP, sizeof(EXPP) - 1) == 0)
        rest = t + sizeof(EXPP) - 1;
    if (!rest || rest[0] == '\0' || strchr(rest, '.') != NULL)
        return CJS_TARGET_NONE; /* nested chain: not a one-level export name */
    *name = oc_arena_strdup(a, rest);
    return *name ? CJS_TARGET_MEMBER : CJS_TARGET_NONE;
}

/* Dedup within one file's CJS channel (order-stable, names are
 * arena-owned): 1 = recorded (or already present), 0 = OOM. */
static int cjs_seen_push(char ***seen, size_t *n, size_t *cap, const char *name) {
    for (size_t i = 0; i < *n; i++)
        if (strcmp((*seen)[i], name) == 0)
            return 1; /* duplicate within the file: already recorded */
    if (*n == *cap) {
        size_t nc = *cap ? *cap * 2 : 16;
        char **ns = (char **)realloc(*seen, nc * sizeof(*ns));
        if (!ns)
            return 0;
        *seen = ns;
        *cap = nc;
    }
    (*seen)[(*n)++] = (char *)name;
    return 1;
}

/* The honest export name of a pair/method key node: property_identifier
 * text or the unquoted string payload; NULL for computed / number keys
 * (nothing honest to record). (SPRINT-26) */
static char *cjs_resolve_key(oc_arena *a, TSNode key, const char *src) {
    if (ts_node_is_null(key))
        return NULL;
    const char *kt = ts_node_type(key);
    if (strcmp(kt, "property_identifier") == 0)
        return node_text(a, key, src);
    if (strcmp(kt, "string") == 0)
        return string_payload(a, key, src);
    return NULL;
}

/* Records one honest export name: per-file dedup then the export push;
 * sets *oom on allocation failure. Returns 0 when recording failed. (SPRINT-26) */
/* (SPRINT-27 W6) the CJS export-scan state, one struct instead of the
 * nine threaded parameters (the OC023 self-scan finding): the arena and
 * source, the file identity and anchor line, the export sink and the
 * per-file seen set, and the OOM flag the callers share. */
typedef struct cjs_export {
    oc_arena *a;
    const char *src;
    const char *path;
    size_t line;
    oc_export_vec *exports;
    char ***seen;
    size_t *n_seen, *cap_seen;
    int *oom;
} cjs_export;

static int cjs_record_name(cjs_export *cx, const char *name) {
    if (!cjs_seen_push(cx->seen, cx->n_seen, cx->cap_seen, name)) {
        *cx->oom = 1;
        return 0;
    }
    if (!oc_surface_export_push(cx->exports, cx->a, cx->path, name, cx->line, 0)) {
        *cx->oom = 1;
        return 0;
    }
    return 1;
}

/* Extracts the honest names of an object literal used as a CJS export
 * value: pair keys (identifier or quoted -- quoted keys are unquoted
 * via string_payload), method_definition names, shorthand identifiers.
 * Computed keys and numeric keys are skipped, never guessed. Outputs:
 * *n_pushed = names recorded; *opaque = 1 when the literal spreads an
 * unknowable source (spread_element), so the caller can fall back to
 * the "default" pseudo-name. Returns 0 only on allocation failure. */
static int cjs_push_object_keys(cjs_export *cx, TSNode obj, int *n_pushed, int *opaque) {
    *n_pushed = 0;
    *opaque = 0;
    uint32_t nc = ts_node_child_count(obj);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(obj, i);
        if (!ts_node_is_named(c))
            continue;
        const char *t = ts_node_type(c);
        char *name = NULL;
        if (strcmp(t, "pair") == 0) {
            name = cjs_resolve_key(cx->a, ts_node_child_by_field_name(c, "key", 3), cx->src);
        } else if (strcmp(t, "method_definition") == 0) {
            TSNode key = ts_node_child_by_field_name(c, "name", 4);
            if (ts_node_is_null(key))
                key = ts_node_child_by_field_name(c, "key", 3);
            name = cjs_resolve_key(cx->a, key, cx->src);
        } else if (strcmp(t, "shorthand_property_identifier") == 0) {
            name = node_text(cx->a, c, cx->src);
        } else if (strcmp(t, "spread_element") == 0) {
            *opaque = 1; /* names from the spread are unknowable */
            continue;
        } else {
            continue; /* comment and anything else: nothing honest here */
        }
        if (!name || name[0] == '\0')
            continue;
        if (!cjs_record_name(cx, name))
            return 0;
        (*n_pushed)++;
    }
    return 1;
}

/* The `arguments` node of a call whose callee text is exactly
 * Object.assign; a NULL node when the call is anything else (or the
 * arguments are unreadable). (SPRINT-26) */
static TSNode cjs_object_assign_args(oc_arena *a, TSNode call, const char *src) {
    TSNode fn = ts_node_child_by_field_name(call, "function", 8);
    if (ts_node_is_null(fn) || strcmp(ts_node_type(fn), "member_expression") != 0)
        return null_tsnode(); /* not Object.assign after all */
    TSNode fobj = ts_node_child_by_field_name(fn, "object", 6);
    TSNode fprop = ts_node_child_by_field_name(fn, "property", 8);
    if (ts_node_is_null(fobj) || ts_node_is_null(fprop))
        return null_tsnode();
    char *oi = node_text(a, fobj, src);
    char *op = node_text(a, fprop, src);
    if (!oi || !op || strcmp(oi, "Object") != 0 || strcmp(op, "assign") != 0)
        return null_tsnode();
    return ts_node_child_by_field_name(call, "arguments", 9);
}

/* The verify_target first argument: exactly module.exports / exports
 * (the standalone-statement pattern). Returns 0 = some other
 * Object.assign target (nothing recorded). (SPRINT-26) */
static int cjs_assign_target_ok(oc_arena *a, TSNode c, const char *src) {
    char *tt = node_text(a, c, src);
    return tt && (strcmp(tt, "module.exports") == 0 || strcmp(tt, "exports") == 0);
}

/* One object-literal argument of Object.assign: push its honest keys,
 * then the wholesale-change pseudo-name when the merge is opaque and
 * produced nothing. Returns 0 on allocation failure (*oom set). (SPRINT-26) */
static int cjs_assign_object_arg(cjs_export *cx, TSNode c) {
    int np = 0, opq = 0;
    if (!cjs_push_object_keys(cx, c, &np, &opq))
        return 0;
    if (np == 0 && opq && !cjs_record_name(cx, "default"))
        return 0;
    return 1;
}

/* Handles Object.assign(<target>, {...}, ...) -- either as the
 * standalone statement pattern (verify_target: the first argument must
 * itself be exactly a CJS export target) or as the RHS of
 * `module.exports = Object.assign(...)` (target already implied by the
 * assignment's LEFT). Pushes the honest keys of every object-literal
 * argument after the target. Returns 1 = an Object.assign call that was
 * processed (keys pushed, or honestly unknowable), -1 = not an
 * Object.assign call at all (nothing recorded; the caller decides),
 * 0 = allocation failure (*oom set). */
static int cjs_push_object_assign(cjs_export *cx, TSNode call, int verify_target) {
    TSNode args = cjs_object_assign_args(cx->a, call, cx->src);
    if (ts_node_is_null(args))
        return -1;
    int first = 1;
    uint32_t nc = ts_node_child_count(args);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(args, i);
        if (!ts_node_is_named(c))
            continue; /* parens / commas are anonymous */
        if (first) {
            first = 0;
            if (!verify_target)
                continue; /* RHS form: the target is the assignment's LEFT */
            if (!cjs_assign_target_ok(cx->a, c, cx->src))
                return 1; /* some other Object.assign: nothing recorded */
            continue;
        }
        if (strcmp(ts_node_type(c), "object") == 0 && !cjs_assign_object_arg(cx, c))
            return 0;
        /* non-object sources (identifier, require(...), spread): honest
         * skip -- their names are not statically knowable */
    }
    return 1;
}

/* True when the node sits directly under the Python module (possibly
 * wrapped in a decorated_definition). Nested defs are not exports. */
static int py_is_top_level(TSNode n) {
    TSNode p = ts_node_parent(n);
    if (!ts_node_is_null(p) && strcmp(ts_node_type(p), "decorated_definition") == 0)
        p = ts_node_parent(p);
    return !ts_node_is_null(p) && strcmp(ts_node_type(p), "module") == 0;
}

/* Java import shapes (SPRINT-12, docs/LANGUAGES.md Java section): the
 * declaration's path child is an identifier / scoped_identifier whose
 * TEXT is the dotted path as written; `static` is an anonymous
 * token; the wildcard is an `asterisk` node. Shapes:
 *   import a.b.C;            -> spec "a.b.C", binds "C"
 *   import static a.b.C.f;   -> spec "a.b.C" (the qualifier; the member
 *                               segment is stripped), binds "C" (the
 *                               resolved class's export)
 *   import static a.b.C.*;   -> spec "a.b.C" (the CLASS claim), binds "C"
 *   import a.b.*;            -> spec "a.b.*" (package claim), binds NULL
 *                               (fail-open)
 * Returns 0 when the shape cannot be modeled honestly (static path
 * without a qualifier segment) -- nothing is recorded, never guessed. */
/* The import_declaration scan (SPRINT-26): the first identifier /
 * scoped_identifier child is the path (NULL node when none), the
 * `asterisk` child marks the wildcard, the anonymous `static` token
 * marks the static form. */
static TSNode java_import_scan(TSNode ist, const char *src, int *is_static, int *is_wildcard) {
    TSNode pathnode = null_tsnode();
    *is_static = node_has_anon_child_text(ist, src, "static");
    *is_wildcard = 0;
    uint32_t nc = ts_node_child_count(ist);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(ist, i);
        if (!ts_node_is_named(c))
            continue;
        const char *t = ts_node_type(c);
        if ((strcmp(t, "identifier") == 0 || strcmp(t, "scoped_identifier") == 0) &&
            ts_node_is_null(pathnode))
            pathnode = c;
        else if (strcmp(t, "asterisk") == 0)
            *is_wildcard = 1;
    }
    return pathnode;
}

static int java_import_shape(oc_arena *a, TSNode ist, const char *src, char **spec_out,
                             char **bind_out) {
    *spec_out = NULL;
    *bind_out = NULL;
    int is_static = 0, is_wildcard = 0;
    TSNode pathnode = java_import_scan(ist, src, &is_static, &is_wildcard);
    if (ts_node_is_null(pathnode))
        return 0;
    char *path = node_text(a, pathnode, src);
    if (!path || path[0] == '\0')
        return 0;
    if (is_wildcard && !is_static) {
        /* package wildcard: keep the trailing .* -- a package claim */
        *spec_out = oc_arena_sprintf(a, "%s.*", path);
        return *spec_out != NULL;
    }
    char *qual = path;
    if (is_wildcard && is_static) {
        /* static member wildcard names the CLASS */
        qual = path;
    } else if (is_static) {
        char *dot = strrchr(path, '.');
        if (!dot || dot == path)
            return 0; /* `import static C;`: no qualifier, never guess */
        *dot = '\0';
        qual = path;
        if (qual[0] == '\0')
            return 0;
    }
    *spec_out = oc_arena_strdup(a, qual);
    if (!*spec_out)
        return 0;
    char *last = strrchr(qual, '.');
    *bind_out = oc_arena_strdup(a, last ? last + 1 : qual);
    return *bind_out != NULL;
}

/* Kotlin import shapes (SPRINT-22, docs/LANGUAGES.md Kotlin section 5):
 * the import_header's dotted `identifier` child is the path AS WRITTEN
 * (the pinned grammar keeps the whole dotted chain inside ONE
 * identifier node -- probed); a `wildcard_import` child marks the
 * package claim; an `import_alias` child is local surface detail.
 * Shapes:
 *   import a.b.C      -> spec "a.b.C", binds "C"   (2 segments: the
 *                       Java single-type record; the declared-fact
 *                       resolver reads the last segment as the claim)
 *   import a.b.C.f    -> spec "a.b.C.f", binds NULL (3+ segments: the
 *                       member reading is ambiguous at parse time -- C
 *                       may be an object carrying member f, or a
 *                       package carrying top-level f -- so the record
 *                       is the whole-file claim direction, the C++
 *                       include discipline; the resolver matches BOTH
 *                       readings against the declared facts)
 *   import a.b.*      -> spec "a.b.*", binds NULL  (the Java
 *                       asterisk-marker package claim, fail-open)
 *   import a.b.C as D -> spec "a.b.C", binds "C"   (the ORIGINAL name:
 *                       the reference proves the original declaration
 *                       is used; the alias is never a narrowing
 *                       predicate -- the Go alias note)
 * Returns 0 when no identifier child exists (never guessed). */
/* The import_header scan (SPRINT-26): the dotted `identifier` child is
 * the path AS WRITTEN (the pinned grammar keeps the whole dotted chain
 * inside ONE identifier node -- probed); a `wildcard_import` child
 * marks the package claim. */
static TSNode kt_import_scan(TSNode ist, int *is_wildcard) {
    TSNode pathnode = null_tsnode();
    *is_wildcard = 0;
    uint32_t nc = ts_node_child_count(ist);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(ist, i);
        if (!ts_node_is_named(c))
            continue;
        const char *t = ts_node_type(c);
        if (strcmp(t, "identifier") == 0 && ts_node_is_null(pathnode))
            pathnode = c;
        else if (strcmp(t, "wildcard_import") == 0)
            *is_wildcard = 1;
    }
    return pathnode;
}

/* The bind decision (SPRINT-26): an import_alias child makes the claim
 * UNAMBIGUOUS (Kotlin cannot alias a member -- only a declaration).
 * Without an alias: one/two segments are the unambiguous single-type
 * record (the Java discipline); three or more keep the NULL bind (the
 * ambiguous member shape, whole-file claim). */
static int kt_import_binds_last_segment(TSNode ist, const char *path) {
    int has_alias = 0;
    uint32_t ac = ts_node_child_count(ist);
    for (uint32_t i = 0; i < ac; i++) {
        TSNode c = ts_node_child(ist, i);
        if (ts_node_is_named(c) && strcmp(ts_node_type(c), "import_alias") == 0) {
            has_alias = 1;
            break;
        }
    }
    const char *first_dot = strchr(path, '.');
    return has_alias || first_dot == NULL || (first_dot != NULL && strrchr(path, '.') == first_dot);
}

static int kotlin_import_shape(oc_arena *a, TSNode ist, const char *src, char **spec_out,
                               char **bind_out) {
    *spec_out = NULL;
    *bind_out = NULL;
    int is_wildcard = 0;
    TSNode pathnode = kt_import_scan(ist, &is_wildcard);
    if (ts_node_is_null(pathnode))
        return 0;
    char *path = node_text(a, pathnode, src);
    if (!path || path[0] == '\0')
        return 0;
    if (is_wildcard) {
        *spec_out = oc_arena_sprintf(a, "%s.*", path);
        return *spec_out != NULL;
    }
    *spec_out = oc_arena_strdup(a, path);
    if (!*spec_out)
        return 0;
    const char *last_seg = strrchr(path, '.');
    last_seg = last_seg ? last_seg + 1 : path;
    if (kt_import_binds_last_segment(ist, path))
        *bind_out = oc_arena_strdup(a, last_seg);
    return *spec_out != NULL;
}

/* The Kotlin/Swift shared visibility walk (SPRINT-26): the pinned
 * grammars wrap the keywords as modifiers > visibility_modifier >
 * ANONYMOUS tokens (probed); 1 when any modifier child carries one of
 * `keywords`. A declaration without the modifiers wrapper is public
 * (Kotlin default) / internal (Swift default) -- surface either way. */
static int vis_modifiers_match(TSNode n, const char *const *keywords, const char *src) {
    uint32_t nc = ts_node_child_count(n);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(n, i);
        if (!ts_node_is_named(c) || strcmp(ts_node_type(c), "modifiers") != 0)
            continue;
        uint32_t mc = ts_node_child_count(c);
        for (uint32_t j = 0; j < mc; j++) {
            TSNode vm = ts_node_child(c, j);
            if (!ts_node_is_named(vm) || strcmp(ts_node_type(vm), "visibility_modifier") != 0)
                continue;
            for (size_t k = 0; keywords[k]; k++)
                if (node_has_anon_child_text(vm, src, keywords[k]))
                    return 1;
        }
    }
    return 0;
}

/* Kotlin (SPRINT-22): the `private` filter -- the pinned grammar wraps
 * the keyword as modifiers > visibility_modifier > ANONYMOUS `private`
 * (probed; the C# shape's Kotlin spelling). A declaration without the
 * modifiers wrapper is public-by-default (the Kotlin default). */
static int kt_is_private(TSNode n, const char *src) {
    static const char *const KT_PRIVATE[] = {"private", NULL};
    return vis_modifiers_match(n, KT_PRIVATE, src);
}

/* Swift (SPRINT-23): the `private`/`fileprivate` filter -- the pinned
 * grammar wraps the keywords as modifiers > visibility_modifier >
 * ANONYMOUS tokens (probed; the Kotlin shape verbatim). A declaration
 * without the modifiers wrapper is internal-by-default (the Swift
 * default: module-visible, surface). */
static int swift_is_private(TSNode n, const char *src) {
    static const char *const SW_PRIVATE[] = {"private", "fileprivate", NULL};
    return vis_modifiers_match(n, SW_PRIVATE, src);
}

/* Swift import shapes (SPRINT-23, docs/LANGUAGES.md Swift section 5):
 * the import_declaration's `identifier` child carries the dotted path
 * as SEPARATE simple_identifier children joined by anonymous `.` tokens
 * (probed -- the C side joins the segment texts, the path AS WRITTEN).
 * The optional import KIND is an anonymous child token (probed:
 * class/func/struct/enum/protocol/typealias/var/let); `@testable` /
 * `@_exported` ride modifiers > attribute and never change the module.
 * Shapes:
 *   import M            -> spec "M", binds NULL   (the whole-module
 *                        claim: importing a module loads ALL of it --
 *                        the Kotlin wildcard fail-open record)
 *   import M.Sub        -> spec "M", binds NULL   (the submodule path:
 *                        the FIRST segment is the module -- the
 *                        declared-fact key; the submodule refine is a
 *                        recorded v1 boundary)
 *   import kind M.T     -> spec "M", binds "T"    (kind-scoped with a
 *                        member: the LAST segment names the member,
 *                        the over-mark direction bounded by the
 *                        declared facts -- the Kotlin single-type
 *                        record's Swift spelling)
 *   import kind M       -> spec "M", binds NULL   (kind without a
 *                        member path: the module claim stands)
 * The pinned grammar has NO import-alias shape (probed boundary:
 * `import struct Kit.Tag as T` does not parse -- nothing to
 * classify, never guessed). Returns 0 when no identifier child exists. */
/* The Swift import scan (SPRINT-26): the `identifier` child carries the
 * dotted path; the optional import KIND is an anonymous child token
 * (probed: class/func/struct/enum/protocol/typealias/var/let -- the
 * LAST kind token stands, never two). */
static TSNode swift_import_scan(TSNode ist, const char **kind_tok) {
    static const char *const SW_IMPORT_KINDS[] = {"class",     "func", "struct", "enum", "protocol",
                                                  "typealias", "var",  "let",    NULL};
    TSNode pathnode = null_tsnode();
    *kind_tok = NULL;
    uint32_t nc = ts_node_child_count(ist);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(ist, i);
        if (ts_node_is_named(c)) {
            if (strcmp(ts_node_type(c), "identifier") == 0 && ts_node_is_null(pathnode))
                pathnode = c;
            continue;
        }
        const char *t = ts_node_type(c);
        if (strcmp(t, "import") == 0)
            continue;
        if (kind_in_list(t, SW_IMPORT_KINDS))
            *kind_tok = t;
    }
    return pathnode;
}

/* The dotted path (SPRINT-26): the identifier's own children, segment
 * texts joined with '.' (the anonymous dots are skipped; the segments
 * are simple_identifier nodes -- probed). Returns NULL on a
 * pathological path (record nothing, never guessed); *n_segs receives
 * the segment count. */
static char *swift_import_path_join(oc_arena *a, TSNode pathnode, const char *src, int *n_segs) {
    uint32_t sc = ts_node_child_count(pathnode);
    size_t cap = 64, len = 0;
    char *path = (char *)oc_arena_alloc(a, cap);
    if (!path)
        return NULL;
    path[0] = '\0';
    *n_segs = 0;
    for (uint32_t i = 0; i < sc; i++) {
        TSNode c = ts_node_child(pathnode, i);
        if (!ts_node_is_named(c))
            continue;
        char *seg = node_text(a, c, src);
        if (!seg || seg[0] == '\0')
            return NULL;
        size_t sl = strlen(seg);
        if (len + sl + 2 > cap)
            return NULL; /* pathological path: record nothing, never guessed */
        if (*n_segs > 0)
            path[len++] = '.';
        memcpy(path + len, seg, sl + 1);
        len += sl;
        (*n_segs)++;
    }
    if (*n_segs == 0)
        return NULL;
    return path;
}

static int swift_import_shape(oc_arena *a, TSNode ist, const char *src, char **spec_out,
                              char **bind_out) {
    *spec_out = NULL;
    *bind_out = NULL;
    const char *kind_tok = NULL;
    TSNode pathnode = swift_import_scan(ist, &kind_tok);
    if (ts_node_is_null(pathnode))
        return 0;
    int n_segs = 0;
    char *path = swift_import_path_join(a, pathnode, src, &n_segs);
    if (!path)
        return 0;
    /* the module is the FIRST segment (the compilation target -- the
     * declared-fact key); the full path stays out of the record: the
     * submodule refine is the recorded v1 boundary and the kind-scoped
     * member rides the BIND */
    char *dot = strchr(path, '.');
    if (dot)
        *dot = '\0';
    *spec_out = oc_arena_strdup(a, path);
    if (!*spec_out)
        return 0;
    if (kind_tok && n_segs >= 2) {
        /* kind-scoped member claim: the LAST segment is the member */
        const char *seg = dot + 1;
        const char *tail = strrchr(seg, '.');
        *bind_out = oc_arena_strdup(a, tail ? tail + 1 : seg);
        if (!*bind_out)
            return 0;
    }
    return 1;
}

/* Scala (SPRINT-24): the `private` filter -- the pinned grammar wraps
 * the keyword as modifiers > access_modifier > ANONYMOUS `private`
 * (the C# shape's Kotlin spelling; `protected` is package/superclass-
 * visible and stays surface -- the Kotlin treatment of `internal`). A
 * declaration without the modifiers wrapper is public-by-default (the
 * Scala default). */
static int scala_is_private(TSNode n, const char *src) {
    uint32_t nc = ts_node_child_count(n);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(n, i);
        if (!ts_node_is_named(c) || strcmp(ts_node_type(c), "modifiers") != 0)
            continue;
        uint32_t mc = ts_node_child_count(c);
        for (uint32_t j = 0; j < mc; j++) {
            TSNode am = ts_node_child(c, j);
            if (!ts_node_is_named(am) || strcmp(ts_node_type(am), "access_modifier") != 0)
                continue;
            if (node_has_anon_child_text(am, src, "private"))
                return 1;
        }
    }
    return 0;
}

/* Scala import expansion (SPRINT-24, docs/LANGUAGES.md Scala section 5):
 * the Rust use-tree / PHP use-declaration channel -- complete in C, ONE
 * import + one bind per leaf pushed here (the selector group expands,
 * everything else is a single record). The dotted `path` field children
 * join with '.' (the path AS WRITTEN); the trailing child classifies
 * the shape:
 *   namespace_wildcard    -> `a.b.*` (bind NULL: the whole-package
 *                            claim, the Java asterisk-marker record);
 *   namespace_selectors   -> one record per selector child (identifier
 *                            -> bind the selector; as/arrow rename ->
 *                            bind the ORIGINAL name, the alias is local
 *                            surface detail -- the Kotlin alias note);
 *   as_renamed_identifier -> the Scala 3 tail rename, binds the
 *                            ORIGINAL name;
 *   plain                 -> bind the LAST segment for one/two-segment
 *                            paths (the canonical class import), NULL
 *                            for three or more (the AMBIGUOUS MEMBER
 *                            shape -- `a.b.C.f` binds `f` would
 *                            under-mark the object `C` the member
 *                            reading actually uses; the whole-file
 *                            claim, the C++ include discipline; the
 *                            resolver matches BOTH declared readings).
 * On failure the records stay out entirely -- nothing recorded, never
 * guessed. */
/* Joins the dotted path segments (SPRINT-26) -- only the NAMED children
 * carrying the `path` field, in order (the ANONYMOUS `.` separator
 * tokens carry the path field too -- probed; joining them too fabricates
 * a doubled-dot path) -- and keeps the FIRST named child OUTSIDE the
 * path field (the trailing shape child; a plain import has none).
 * Returns the segment count; 0 on a pathological path (record nothing,
 * never guessed) or when there are no segments. */
static int scala_join_path(oc_arena *a, TSNode ist, const char *src, char *path, size_t cap,
                           TSNode *tail) {
    size_t len = 0;
    int n_segs = 0;
    *tail = null_tsnode();
    uint32_t nc = ts_node_child_count(ist);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(ist, i);
        const char *fname = ts_node_field_name_for_child(ist, i);
        int is_path = fname && strcmp(fname, "path") == 0;
        if (is_path && ts_node_is_named(c)) {
            char *seg = node_text(a, c, src);
            if (!seg)
                continue;
            size_t sl = strlen(seg);
            if (len + sl + 2 > cap)
                return 0; /* pathological path: record nothing, never guessed */
            if (n_segs > 0)
                path[len++] = '.';
            memcpy(path + len, seg, sl + 1);
            len += sl;
            n_segs++;
        } else if (ts_node_is_named(c) && !is_path) {
            if (ts_node_is_null(*tail))
                *tail = c;
        }
    }
    if (n_segs == 0)
        return 0;
    path[len] = '\0';
    return n_segs;
}

/* One import + one bind record for a completed specifier (SPRINT-26);
 * sets *oom on allocation failure. */
static int scala_push_record(oc_arena *a, const char *from_path, const char *spec, const char *bind,
                             oc_lang_family family, oc_import_vec *imports, oc_bind_vec *binds,
                             int *oom) {
    if (imports && !oc_imports_push(imports, a, from_path, spec, family)) {
        *oom = 1;
        return 0;
    }
    if (binds && !oc_surface_bind_push(binds, a, from_path, spec, bind, family)) {
        *oom = 1;
        return 0;
    }
    return 1;
}

/* The namespace_selectors arm (SPRINT-26): one record per selector
 * child (identifier -> bind the selector; as/arrow rename -> bind the
 * ORIGINAL name, the alias is local surface detail -- the Kotlin alias
 * note). Returns 1 = the selector channel is complete for this match. */
static int scala_expand_selectors(oc_arena *a, TSNode tail, const char *src, const char *path,
                                  const char *from_path, oc_import_vec *imports, oc_bind_vec *binds,
                                  oc_lang_family family, int *oom) {
    uint32_t sc = ts_node_child_count(tail);
    for (uint32_t i = 0; i < sc; i++) {
        TSNode c = ts_node_child(tail, i);
        if (!ts_node_is_named(c))
            continue;
        const char *ct = ts_node_type(c);
        char *sel = NULL;
        if (strcmp(ct, "identifier") == 0) {
            sel = node_text(a, c, src);
        } else if (strcmp(ct, "as_renamed_identifier") == 0 ||
                   strcmp(ct, "arrow_renamed_identifier") == 0) {
            TSNode nm = ts_node_child_by_field_name(c, "name", 4);
            sel = ts_node_is_null(nm) ? NULL : node_text(a, nm, src);
        } else {
            continue; /* a typed selector shape records nothing v1 */
        }
        if (!sel || sel[0] == '\0')
            continue;
        char *sbind = oc_arena_strdup(a, sel);
        char *sspec = oc_arena_sprintf(a, "%s.%s", path, sel);
        if (!sspec) {
            *oom = 1;
            return 0;
        }
        if (!scala_push_record(a, from_path, sspec, sbind, family, imports, binds, oom))
            return 0;
    }
    return 1;
}

/* The Scala 3 tail rename (SPRINT-26): spec = path.orig, bind = the
 * ORIGINAL name. Returns 0 when the original name is unreadable
 * (nothing recorded, never guessed); an arena failure on the spec sets
 * *oom (the caller's push_one tail treats spec == NULL as OOM). */
static int scala_rename_spec(oc_arena *a, TSNode tail, const char *src, const char *path,
                             char **spec, char **bind, int *oom) {
    TSNode nm = ts_node_child_by_field_name(tail, "name", 4);
    if (ts_node_is_null(nm))
        return 0; /* unreadable original name: nothing recorded */
    char *orig = node_text(a, nm, src);
    if (!orig || orig[0] == '\0')
        return 0;
    *spec = oc_arena_sprintf(a, "%s.%s", path, orig);
    *bind = oc_arena_strdup(a, orig);
    if (!*spec)
        *oom = 1;
    return *spec != NULL;
}

/* Plain-path arm of scala_import_expand (SPRINT-26): a bare dotted
 * path has no explicit tail shape, so the spec is the joined path
 * itself and the bind is the last segment only for one/two segments
 * (three or more dots would bind the ambiguous member, so bind stays
 * NULL there). */
static void scala_plain_spec_bind(oc_arena *a, const char *path, char **spec, char **bind,
                                  int *push_one) {
    *spec = oc_arena_strdup(a, path);
    *push_one = *spec != NULL;
    const char *last = strrchr(path, '.');
    last = last ? last + 1 : path;
    int n_dots = 0;
    for (const char *q = path; q && *q; q++) {
        if (*q == '.')
            n_dots++;
    }
    if (n_dots <= 1) {
        *bind = oc_arena_strdup(a, last);
        if (!*bind)
            *push_one = 0;
    }
}

static int scala_import_expand(oc_arena *a, TSNode ist, const char *src, const char *from_path,
                               oc_import_vec *imports, oc_bind_vec *binds, oc_lang_family family,
                               int *oom) {
    if (*oom)
        return 0;
    char path[512];
    TSNode tail; /* the first named child OUTSIDE the path field */
    int n_segs = scala_join_path(a, ist, src, path, sizeof(path), &tail);
    if (n_segs == 0)
        return 0;
    const char *tail_type = ts_node_is_null(tail) ? "" : ts_node_type(tail);
    int push_one = 0;
    char *spec = NULL;
    char *bind = NULL;
    if (strcmp(tail_type, "namespace_wildcard") == 0) {
        spec = oc_arena_sprintf(a, "%s.*", path);
        push_one = 1; /* bind stays NULL */
    } else if (strcmp(tail_type, "as_renamed_identifier") == 0) {
        if (!scala_rename_spec(a, tail, src, path, &spec, &bind, oom))
            return 0;
        push_one = 1;
    } else if (strcmp(tail_type, "namespace_selectors") == 0) {
        return scala_expand_selectors(a, tail, src, path, from_path, imports, binds, family, oom);
    } else {
        /* the plain path: the bind is the last segment for one/two
         * segments, NULL for three or more (the ambiguous member) */
        scala_plain_spec_bind(a, path, &spec, &bind, &push_one);
    }
    if (!push_one) {
        *oom = spec == NULL ? 1 : *oom;
        return 0;
    }
    return scala_push_record(a, from_path, spec, bind, family, imports, binds, oom);
}

/* Swift (SPRINT-23): the declared NAME inside a property's `name`-field
 * pattern node. The pinned grammar parses the pattern in TWO shapes
 * (probed): `pattern > bound_identifier > simple_identifier` (the
 * stored/value-binding shape) and `pattern > simple_identifier` (the
 * annotated/computed shape) -- the walk takes the FIRST
 * simple_identifier at bounded depth, never guessed. */
static TSNode swift_pattern_ident(TSNode pat) {
    TSNode null_node;
    memset(&null_node, 0, sizeof(null_node));
    if (ts_node_is_null(pat))
        return null_node;
    for (int depth = 0; depth < 3; depth++) {
        uint32_t nc = ts_node_child_count(pat);
        for (uint32_t i = 0; i < nc; i++) {
            TSNode c = ts_node_child(pat, i);
            if (ts_node_is_named(c) && strcmp(ts_node_type(c), KIND_SIMPLE_IDENTIFIER) == 0)
                return c;
        }
        /* descend one level: the bound_identifier wrapper shape */
        TSNode next = null_node;
        for (uint32_t i = 0; i < nc && ts_node_is_null(next); i++) {
            TSNode c = ts_node_child(pat, i);
            if (ts_node_is_named(c))
                next = c;
        }
        if (ts_node_is_null(next))
            return null_node;
        pat = next;
    }
    return null_node;
}

/* Swift (SPRINT-23, the C# accessor precedent): the accessor keyword is
 * the node TYPE itself (computed_getter / computed_setter, the
 * implicit-getter computed_property, the observers willset_clause /
 * didset_clause), and the owning property_declaration is reached by a
 * PARENT CLIMB -- the pinned grammar nests the accessors INSIDE the
 * property (probed: computed_getter sits in a computed_property wrapper
 * under the property's computed_value FIELD; the observers sit in a
 * willset_didset_block; the implicit getter's statements sit directly
 * in the computed_property). The name is the owner property's
 * pattern > bound_identifier > simple_identifier (one level down, the
 * Kotlin variable_declaration shape). The honest qualified names are
 * `Prop.get` / `Prop.set` / `Prop.willSet` / `Prop.didSet`. Returns 0
 * when no owning property exists (never guessed). */
static int swift_accessor_name(oc_arena *a, TSNode aexpr, const char *src, char **out) {
    const char *kw = "get";
    const char *t = ts_node_type(aexpr);
    if (strcmp(t, "computed_setter") == 0)
        kw = "set";
    else if (strcmp(t, "willset_clause") == 0)
        kw = "willSet";
    else if (strcmp(t, "didset_clause") == 0)
        kw = "didSet";
    TSNode decl = aexpr;
    int hops = 0;
    while (!ts_node_is_null(decl) && strcmp(ts_node_type(decl), KIND_PROPERTY_DECLARATION) != 0) {
        decl = ts_node_parent(decl);
        if (++hops > 6)
            return 0; /* pathological nesting: record nothing */
    }
    if (ts_node_is_null(decl))
        return 0;
    /* the owner's name: the `name` field is a pattern whose identifier
     * sits either directly inside or one wrapper down (both shapes
     * probed) */
    TSNode nm = ts_node_child_by_field_name(decl, "name", 4);
    if (ts_node_is_null(nm))
        return 0;
    TSNode sid = swift_pattern_ident(nm);
    if (ts_node_is_null(sid))
        return 0;
    char *base = node_text(a, sid, src);
    if (!base || base[0] == '\0')
        return 0;
    *out = oc_arena_sprintf(a, "%s.%s", base, kw);
    return *out != NULL;
}

/* Swift (SPRINT-23): the plain string text of a literal argument value.
 * Only line/multi-line string literals whose pieces are ALL plain text
 * count (the probe shape); an interpolated, raw or non-literal value
 * records NOTHING (never guessed). Two-pass exact-size join (paths can
 * be long; a truncated path would silently mis-map a target). */
static char *swift_string_text(oc_arena *a, TSNode val, const char *src) {
    const char *t = ts_node_type(val);
    if (strcmp(t, "line_string_literal") != 0 && strcmp(t, "multi_line_string_literal") != 0)
        return NULL; /* interpolated, raw, or non-literal: not static text */
    uint32_t nc = ts_node_child_count(val);
    size_t total = 0;
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(val, i);
        if (!ts_node_is_named(c))
            continue;
        const char *ct = ts_node_type(c);
        if (strcmp(ct, "line_str_text") != 0 && strcmp(ct, "multi_line_str_text") != 0)
            return NULL; /* an interpolated piece: not static text */
        total += ts_node_end_byte(c) - ts_node_start_byte(c);
    }
    char *out = (char *)oc_arena_alloc(a, total + 1);
    if (!out)
        return NULL;
    size_t w = 0;
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(val, i);
        if (!ts_node_is_named(c))
            continue;
        uint32_t s = ts_node_start_byte(c), e = ts_node_end_byte(c);
        memcpy(out + w, src + s, e - s);
        w += (size_t)(e - s);
    }
    out[w] = '\0';
    return out;
}

/* Swift (SPRINT-23): true when a top-level statement candidate is a
 * `#if` DIRECTIVE CONDITION, not code -- the pinned grammar flattens
 * compilation directives, so `#if compiler(>=5.9)` puts the condition
 * call on the source_file as a SIBLING of the directive node (probed
 * on real SPM manifests). The builtin condition functions are a fixed
 * small set; any other callee IS executable top-level code. */
static int swift_is_directive_condition(oc_arena *a, TSNode stmt, const char *src) {
    if (strcmp(ts_node_type(stmt), KIND_CALL_EXPRESSION) != 0)
        return 0;
    static const char *const DIR_BUILTINS[] = {"canImport",
                                               "compiler",
                                               "swift",
                                               "os",
                                               "arch",
                                               "targetEnvironment",
                                               "sourceLocation",
                                               "module",
                                               "_compiler_version",
                                               "_hasFeature",
                                               NULL};
    uint32_t nc = ts_node_child_count(stmt);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(stmt, i);
        if (!ts_node_is_named(c))
            continue;
        const char *t = ts_node_type(c);
        if (strcmp(t, KIND_SIMPLE_IDENTIFIER) == 0 || strcmp(t, "prefix_expression") == 0) {
            char *ct = node_text(a, c, src);
            if (!ct)
                return 0;
            for (size_t k = 0; DIR_BUILTINS[k]; k++)
                if (strcmp(ct, DIR_BUILTINS[k]) == 0)
                    return 1;
            return 0;
        }
        break; /* the first named child is the callee slot */
    }
    return 0;
}

/* Swift (SPRINT-23): the Package.swift declared-target fact. The
 * manifest filename is SPM's FIXED name (not a heuristic: the tooling
 * itself looks for exactly this file). The depth-bounded preorder walk
 * extracts every `.target` / `.executableTarget` / `.testTarget` call's
 * `name:` string and optional `path:` string (the probe verified the
 * shape: the callee is a prefix_expression carrying the leading dot or
 * a bare simple_identifier; the labeled arguments are value_argument
 * nodes with value_argument_label names). Dependencies arrays, the
 * platform clauses and every other call shape never match the callee
 * set. Returns 0 on OOM (the caller degrades to no facts). */
static int swift_is_manifest_path(const char *path) {
    const char *b = strrchr(path, '/');
    b = b ? b + 1 : path;
    return strcmp(b, "Package.swift") == 0;
}

/* The target-call scan (SPRINT-26): the first simple_identifier /
 * prefix_expression child is the callee (the dot-led callee is a
 * prefix_expression), the call_suffix child carries the arguments. */
static void swift_target_parts(TSNode n, TSNode *callee, TSNode *suffix) {
    uint32_t nc = ts_node_child_count(n);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(n, i);
        if (!ts_node_is_named(c))
            continue;
        const char *t = ts_node_type(c);
        if (ts_node_is_null(*callee) &&
            (strcmp(t, KIND_SIMPLE_IDENTIFIER) == 0 || strcmp(t, "prefix_expression") == 0))
            *callee = c;
        else if (strcmp(t, "call_suffix") == 0)
            *suffix = c;
    }
}

/* The SPM target callees: `.target` / `.executableTarget` /
 * `.testTarget` with and without the leading dot (the callee is a
 * prefix_expression carrying the dot or a bare simple_identifier). (SPRINT-26) */
static int sw_is_target_callee(const char *ct) {
    static const char *const SW_TARGET_CALLEES[] = {
        "target",      ".target", "executableTarget", ".executableTarget", "testTarget",
        ".testTarget", NULL};
    return kind_in_list(ct, SW_TARGET_CALLEES);
}

/* The call_suffix's value_arguments node (NULL when absent). (SPRINT-26) */
static TSNode swift_suffix_arguments(TSNode suffix) {
    uint32_t sc = ts_node_child_count(suffix);
    for (uint32_t i = 0; i < sc; i++) {
        TSNode c = ts_node_child(suffix, i);
        if (ts_node_is_named(c) && strcmp(ts_node_type(c), "value_arguments") == 0)
            return c;
    }
    return null_tsnode();
}

/* The value_argument_label's simple_identifier text (the labeled
 * argument's name). (SPRINT-26) */
static char *swift_arg_label_text(oc_arena *a, TSNode lbl, const char *src) {
    uint32_t lc = ts_node_child_count(lbl);
    for (uint32_t j = 0; j < lc; j++) {
        TSNode c2 = ts_node_child(lbl, j);
        if (ts_node_is_named(c2) && strcmp(ts_node_type(c2), KIND_SIMPLE_IDENTIFIER) == 0)
            return node_text(a, c2, src);
    }
    return NULL;
}

/* The labeled arguments of one `.target(...)` call (SPRINT-26): the
 * `name:` string and optional `path:` string (the probe verified the
 * shape: value_argument nodes with value_argument_label names). */
static void swift_target_args(oc_arena *a, TSNode args, const char *src, char **nm, char **dp) {
    uint32_t ac = ts_node_child_count(args);
    for (uint32_t i = 0; i < ac; i++) {
        TSNode va = ts_node_child(args, i);
        if (!ts_node_is_named(va) || strcmp(ts_node_type(va), "value_argument") != 0)
            continue;
        TSNode lbl = ts_node_child_by_field_name(va, "name", 4);
        TSNode val = ts_node_child_by_field_name(va, "value", 5);
        if (ts_node_is_null(lbl) || ts_node_is_null(val))
            continue;
        char *lt = swift_arg_label_text(a, lbl, src);
        if (!lt)
            continue;
        if (strcmp(lt, "name") == 0 && !*nm)
            *nm = swift_string_text(a, val, src);
        else if (strcmp(lt, "path") == 0 && !*dp)
            *dp = swift_string_text(a, val, src);
    }
}

/* One call_expression arm of the manifest walk (SPRINT-26): a
 * `.target` / `.executableTarget` / `.testTarget` call pushes its
 * declared-target fact; every other call shape never matches. */
static void swift_target_call(oc_arena *a, TSNode n, const char *src, oc_hint_vec *hints,
                              const char *path, int *fail) {
    TSNode callee = null_tsnode();
    TSNode suffix = null_tsnode();
    swift_target_parts(n, &callee, &suffix);
    if (ts_node_is_null(callee) || ts_node_is_null(suffix))
        return;
    char *ct = node_text(a, callee, src);
    if (!ct || !sw_is_target_callee(ct))
        return;
    TSNode args = swift_suffix_arguments(suffix);
    if (ts_node_is_null(args))
        return;
    char *nm = NULL, *dp = NULL;
    swift_target_args(a, args, src, &nm, &dp);
    if (nm && nm[0] != '\0') {
        if (!oc_surface_hint_push_swift_target(hints, a, path, nm, dp))
            *fail = 1;
    }
}

static void swift_manifest_walk(TSNode n, oc_arena *a, const char *src, oc_hint_vec *hints,
                                const char *path, int depth, int *fail) {
    if (*fail || depth > 48)
        return;
    if (ts_node_is_named(n) && strcmp(ts_node_type(n), KIND_CALL_EXPRESSION) == 0)
        swift_target_call(a, n, src, hints, path, fail);
    uint32_t nc2 = ts_node_child_count(n);
    for (uint32_t i = 0; i < nc2; i++)
        swift_manifest_walk(ts_node_child(n, i), a, src, hints, path, depth + 1, fail);
}

/* C# helper (SPRINT-13): one NAMED child whose type is `modifier` and
 * whose TEXT is the keyword (verified: individual modifier nodes, no
 * wrapper -- unlike Java's anonymous tokens inside a `modifiers`). */
static int node_has_modifier_text(TSNode n, const char *src, const char *text) {
    uint32_t nc = ts_node_child_count(n);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(n, i);
        if (!ts_node_is_named(c) || strcmp(ts_node_type(c), "modifier") != 0)
            continue;
        uint32_t s = ts_node_start_byte(c), e = ts_node_end_byte(c);
        size_t tl = strlen(text);
        if ((size_t)(e - s) == tl && memcmp(src + s, text, tl) == 0)
            return 1;
    }
    return 0;
}

/* C# top-level walk (SPRINT-13): TRUE when the type declaration sits
 * outside any other TYPE. Namespace nesting (block
 * `namespace_declaration` or file-scoped
 * `file_scoped_namespace_declaration`) and preprocessor wrappers
 * (`preproc_if` / `preproc_elif` / `preproc_else` and the attribute
 * variant) are climbed; a `declaration_list` whose owner is a TYPE
 * declaration means nested -- not module surface (the verified node
 * walk, docs/LANGUAGES.md C# section 6). */
static int csharp_type_is_toplevel(TSNode n) {
    TSNode p = ts_node_parent(n);
    while (!ts_node_is_null(p)) {
        const char *t = ts_node_type(p);
        if (strcmp(t, KIND_COMPILATION_UNIT) == 0)
            return 1;
        if (strcmp(t, KIND_NAMESPACE_DECLARATION) == 0 ||
            strcmp(t, KIND_FILE_SCOPED_NAMESPACE_DECLARATION) == 0 ||
            strcmp(t, "preproc_if") == 0 || strcmp(t, "preproc_elif") == 0 ||
            strcmp(t, "preproc_else") == 0 || strcmp(t, "preproc_if_in_attribute_list") == 0) {
            p = ts_node_parent(p);
            continue;
        }
        if (strcmp(t, "declaration_list") == 0) {
            TSNode gp = ts_node_parent(p);
            if (!ts_node_is_null(gp) && strcmp(ts_node_type(gp), KIND_NAMESPACE_DECLARATION) == 0) {
                p = gp;
                continue;
            }
        }
        return 0; /* nested in a type (or anything else): not top-level */
    }
    return 0;
}

/* C (SPRINT-20): top-level check for module-surface candidates. The
 * parent chain must climb ONLY the three C wrapper kinds -- preprocessor
 * conditionals (the conventional #ifndef include guard wraps EVERYTHING
 * in a header; #if/#else/#elif blocks around declarations are
 * ubiquitous), `extern "C"` linkage blocks, and the declaration_list a
 * BLOCK-form linkage carries its candidates in (the C# namespace
 * declaration_list precedent) -- and then reach translation_unit.
 * Anything else (a compound_statement, a struct's field_declaration_list)
 * is not top level.
 *
 * SPRINT-21 (the C++ adoption, probe-verified): two C++ wrapper kinds
 * join the climb -- named namespace_definition bodies (the PHP namespace
 * precedent: the members of a named namespace are the file's surface;
 * the body is a declaration_list) and template_declaration (the wrapper
 * around class/struct/function templates). An ANONYMOUS namespace (no
 * name field) is C++ internal linkage: every candidate inside it is
 * excluded -- the C `static` rule generalized, applied by the climb
 * itself. NONE of the three node kinds can occur in a tree-sitter-c
 * tree, so C behavior is unchanged byte for byte. */
static int c_is_toplevel(TSNode n) {
    TSNode p = ts_node_parent(n);
    while (!ts_node_is_null(p)) {
        const char *t = ts_node_type(p);
        if (strcmp(t, "translation_unit") == 0)
            return 1;
        if (strcmp(t, "preproc_if") == 0 || strcmp(t, "preproc_ifdef") == 0 ||
            strcmp(t, "preproc_elif") == 0 || strcmp(t, "preproc_else") == 0 ||
            strcmp(t, "linkage_specification") == 0 || strcmp(t, "template_declaration") == 0) {
            p = ts_node_parent(p);
            continue;
        }
        if (strcmp(t, "namespace_definition") == 0) {
            /* anonymous namespace: internal linkage, never surface */
            if (ts_node_is_null(ts_node_child_by_field_name(p, "name", 4)))
                return 0;
            p = ts_node_parent(p);
            continue;
        }
        if (strcmp(t, "declaration_list") == 0) {
            /* only the extern "C" block's list and a named namespace's
             * body are wrappers; a function body is a compound_statement
             * and never reaches here */
            TSNode gp = ts_node_parent(p);
            if (!ts_node_is_null(gp) && (strcmp(ts_node_type(gp), "linkage_specification") == 0 ||
                                         strcmp(ts_node_type(gp), "namespace_definition") == 0)) {
                p = gp;
                continue;
            }
        }
        return 0;
    }
    return 0;
}

/* C (SPRINT-20): does the declaration carry `static` (internal linkage)?
 * The storage-class specifiers are named storage_class_specifier children
 * whose own anonymous token child is the keyword text; `extern` does not
 * narrow (external linkage by definition). */
static int c_has_static(TSNode n, const char *src) {
    uint32_t k = ts_node_child_count(n);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(n, i);
        if (ts_node_is_named(c) && strcmp(ts_node_type(c), "storage_class_specifier") == 0 &&
            node_has_anon_child_text(c, src, "static"))
            return 1;
    }
    return 0;
}

/* C (SPRINT-20) and C++ (SPRINT-21): is this type-field specifier a tag
 * DEFINITION (name AND body fields)? A bare `struct point p;` merely uses
 * the tag -- the tag name is module surface only when the specifier
 * defines the type. class_specifier is the C++ shape of the same node
 * family (it cannot occur in a C tree). */
static int c_specifier_defines_named(TSNode spec) {
    if (ts_node_is_null(spec))
        return 0;
    const char *t = ts_node_type(spec);
    if (strcmp(t, "struct_specifier") != 0 && strcmp(t, "union_specifier") != 0 &&
        strcmp(t, "enum_specifier") != 0 && strcmp(t, "class_specifier") != 0)
        return 0;
    TSNode name = ts_node_child_by_field_name(spec, "name", 4);
    TSNode body = ts_node_child_by_field_name(spec, "body", 4);
    return !ts_node_is_null(name) && !ts_node_is_null(body);
}

/* The directive's path child (SPRINT-26): the first identifier /
 * qualified_name / alias_qualified_name child that is not the alias's
 * own name node. */
static TSNode csharp_import_pathnode(TSNode ist, TSNode alias) {
    TSNode pathnode = null_tsnode();
    uint32_t nc = ts_node_child_count(ist);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(ist, i);
        if (!ts_node_is_named(c))
            continue;
        const char *t = ts_node_type(c);
        if ((strcmp(t, "identifier") == 0 || strcmp(t, "qualified_name") == 0 ||
             strcmp(t, "alias_qualified_name") == 0) &&
            (ts_node_is_null(alias) || !ts_node_eq(c, alias)) && ts_node_is_null(pathnode))
            pathnode = c;
    }
    return pathnode;
}

/* The `using static A.B.C;` claim (SPRINT-26): spec "static A.B.C" (the
 * TYPE claim), bind the last segment. */
static int csharp_static_spec(oc_arena *a, const char *path, char **spec_out, char **bind_out) {
    if (path[0] == '\0')
        return 0;
    *spec_out = oc_arena_sprintf(a, "static %s", path);
    if (!*spec_out)
        return 0;
    char *last = strrchr(path, '.');
    *bind_out = oc_arena_strdup(a, last ? last + 1 : path);
    return *bind_out != NULL;
}

/* The `using X = A.B.C;` alias claim (SPRINT-26): spec "X = A.B.C",
 * binds NULL (the alias never narrows marking). */
static int csharp_alias_spec(oc_arena *a, TSNode alias, const char *src, const char *path,
                             char **spec_out) {
    char *aname = node_text(a, alias, src);
    if (!aname || aname[0] == '\0')
        return 0;
    *spec_out = oc_arena_sprintf(a, "%s = %s", aname, path);
    return *spec_out != NULL;
}

/* C# import shapes (SPRINT-13, docs/LANGUAGES.md C# section 5): the
 * directive's children decide the shape; the recorded SPECIFIER keeps
 * the directive's own tokens (everything between `using` and `;`):
 *   using A.B.C;         -> spec "A.B.C" (NAMESPACE claim), binds NULL
 *   using static A.B.C;  -> spec "static A.B.C" (TYPE claim), binds "C"
 *   using X = A.B.C;     -> spec "X = A.B.C" (ALIAS claim), binds NULL
 *                           (the alias never narrows marking)
 *   using global::A.B.C; -> the "global::" prefix is stripped from the
 *                           path (C#'s own root spelling; the verbatim
 *                           mapping IS the root-relative mapping)
 * Any other alias-qualification (X::Y.Z) and non-identifier paths
 * (generics, tuples) stay unresolved -- NULL, never guessed. */
static int csharp_import_shape(oc_arena *a, TSNode ist, const char *src, char **spec_out,
                               char **bind_out) {
    *spec_out = NULL;
    *bind_out = NULL;
    int is_static = node_has_anon_child_text(ist, src, "static");
    TSNode alias = ts_node_child_by_field_name(ist, "name", 4);
    TSNode pathnode = csharp_import_pathnode(ist, alias);
    if (ts_node_is_null(pathnode))
        return 0;
    char *path = node_text(a, pathnode, src);
    if (!path || path[0] == '\0')
        return 0;
    /* global:: is C#'s own root spelling; strip the prefix, never
     * re-map anything else that carries '::' */
    if (strncmp(path, "global::", 8) == 0)
        path += 8;
    else if (strstr(path, "::") != NULL)
        return 0; /* extern-alias qualification: unresolved, never guessed */
    if (is_static)
        return csharp_static_spec(a, path, spec_out, bind_out);
    if (!ts_node_is_null(alias))
        return csharp_alias_spec(a, alias, src, path, spec_out);
    *spec_out = oc_arena_strdup(a, path);
    return *spec_out != NULL; /* plain namespace claim, binds NULL */
}

/* Go (SPRINT-14): a promoted function-value assignment must have exactly
 * ONE name on the left side (`a, b := func(){}` is never promoted --
 * deciding which name carries the function would be a guess). For the
 * var_spec shape the spec must carry exactly one `name` field. */
static int go_promotion_single_name(TSNode fexpr) {
    const char *t = ts_node_type(fexpr);
    if (strcmp(t, "var_spec") == 0) {
        uint32_t nc = ts_node_child_count(fexpr);
        int n_names = 0;
        for (uint32_t i = 0; i < nc; i++) {
            const char *f = ts_node_field_name_for_child(fexpr, i);
            if (f && strcmp(f, "name") == 0)
                n_names++;
        }
        return n_names == 1;
    }
    TSNode left = ts_node_child_by_field_name(fexpr, "left", 4);
    if (ts_node_is_null(left) || strcmp(ts_node_type(left), "expression_list") != 0)
        return 0;
    uint32_t nc = ts_node_child_count(left);
    int n_names = 0;
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(left, i);
        if (ts_node_is_named(c))
            n_names++;
    }
    return n_names == 1;
}

/* Go (SPRINT-14): the plain assignment shape promotes ONLY the plain `=`
 * operator (never `+=` -- `f += func(){}` is not a definition). */
static int go_plain_assign_op(TSNode fexpr, const char *src) {
    TSNode op = ts_node_child_by_field_name(fexpr, "operator", 8);
    if (ts_node_is_null(op))
        return 0;
    return ts_node_end_byte(op) - ts_node_start_byte(op) == 1 && src[ts_node_start_byte(op)] == '=';
}

/* C# (SPRINT-14): the honest accessor name -- the declaring member's
 * simple name joined to the accessor keyword by a dot (`Prop.get`,
 * `Evt.add`). The accessor_declaration's `name` field IS the keyword
 * token (verified); the owner is the accessor_list's parent. Returns 0
 * when either cannot be read -- nothing recorded, never guessed. */
static int csharp_accessor_name(oc_arena *a, TSNode aexpr, const char *src, char **out) {
    TSNode list = ts_node_parent(aexpr);
    if (ts_node_is_null(list) || strcmp(ts_node_type(list), "accessor_list") != 0)
        return 0;
    TSNode decl = ts_node_parent(list);
    if (ts_node_is_null(decl))
        return 0;
    const char *dt = ts_node_type(decl);
    if (strcmp(dt, KIND_PROPERTY_DECLARATION) != 0 && strcmp(dt, "event_declaration") != 0)
        return 0;
    TSNode kw = ts_node_child_by_field_name(aexpr, "name", 4);
    if (ts_node_is_null(kw))
        return 0;
    TSNode nm = ts_node_child_by_field_name(decl, "name", 4);
    if (ts_node_is_null(nm))
        return 0;
    char *kw_txt = node_text(a, kw, src);
    char *base = node_text(a, nm, src);
    if (!kw_txt || kw_txt[0] == '\0' || !base || base[0] == '\0')
        return 0;
    *out = oc_arena_sprintf(a, "%s.%s", base, kw_txt);
    return *out != NULL;
}

/* Kotlin (SPRINT-22, the C# accessor precedent): the accessor keyword
 * is the node type itself (`getter` / `setter`), and the owning
 * property_declaration is the accessor's nearest PRECEDING SIBLING --
 * the pinned grammar parses the accessor as a sibling of the
 * property_declaration under the same body node (class_body /
 * source_file / enum_class_body), NOT as its child (probed at
 * adoption: ts_node_parent(getter) is class_body). The name is the
 * owner's variable_declaration identifier; the honest qualified name is
 * `Prop.get` / `Prop.set`. Returns 0 when no preceding property exists
 * (never guessed). */

/* The accessor's owning property (SPRINT-26): the LAST
 * property_declaration before the accessor itself wins. */
static TSNode kotlin_accessor_owner(TSNode body, TSNode aexpr) {
    TSNode decl = null_tsnode();
    uint32_t nc = ts_node_child_count(body);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(body, i);
        if (ts_node_is_named(c) && strcmp(ts_node_type(c), KIND_PROPERTY_DECLARATION) == 0)
            decl = c; /* the LAST property before the accessor wins */
        else if (!ts_node_is_null(decl) && ts_node_eq(c, aexpr))
            break; /* the accessor itself: the tracked property is the owner */
    }
    return decl;
}

/* The owner's variable_declaration simple_identifier (the first one; a
 * variable_declaration carries one). (SPRINT-26) */
static char *kotlin_property_base(oc_arena *a, TSNode decl, const char *src) {
    uint32_t dc = ts_node_child_count(decl);
    for (uint32_t i = 0; i < dc; i++) {
        TSNode c = ts_node_child(decl, i);
        if (!ts_node_is_named(c) || strcmp(ts_node_type(c), "variable_declaration") != 0)
            continue;
        uint32_t vc = ts_node_child_count(c);
        for (uint32_t j = 0; j < vc; j++) {
            TSNode v = ts_node_child(c, j);
            if (ts_node_is_named(v) && strcmp(ts_node_type(v), KIND_SIMPLE_IDENTIFIER) == 0)
                return node_text(a, v, src);
        }
    }
    return NULL;
}

static int kotlin_accessor_name(oc_arena *a, TSNode aexpr, const char *src, char **out) {
    TSNode body = ts_node_parent(aexpr);
    if (ts_node_is_null(body))
        return 0;
    TSNode decl = kotlin_accessor_owner(body, aexpr);
    if (ts_node_is_null(decl))
        return 0;
    /* the accessor KEYWORD (`get` / `set`), not the node type spelling */
    const char *kw_txt = strcmp(ts_node_type(aexpr), "setter") == 0 ? "set" : "get";
    char *base = kotlin_property_base(a, decl, src);
    if (!base || base[0] == '\0')
        return 0;
    *out = oc_arena_sprintf(a, "%s.%s", base, kw_txt);
    return *out != NULL;
}

/* C# (SPRINT-14): one dotted namespace chain per namespace declaration.
 * `namespace A.B {}` carries the dotted name in ONE node; nested block
 * namespaces join their ancestors with dots (innermost first, reversed
 * on join). Preprocessor wrappers and declaration_list wrappers are
 * skipped while climbing. Depth is bounded -- a pathological chain
 * records nothing, never a wrong name. */
static char *csharp_ns_chain(oc_arena *a, TSNode n, const char *src) {
    char *texts[32];
    size_t depth = 0;
    TSNode cur = n;
    while (!ts_node_is_null(cur)) {
        const char *t = ts_node_type(cur);
        if (strcmp(t, KIND_NAMESPACE_DECLARATION) == 0 ||
            strcmp(t, KIND_FILE_SCOPED_NAMESPACE_DECLARATION) == 0) {
            TSNode nm = ts_node_child_by_field_name(cur, "name", 4);
            if (ts_node_is_null(nm))
                return NULL;
            if (depth >= 32)
                return NULL;
            char *txt = node_text(a, nm, src);
            if (!txt || txt[0] == '\0')
                return NULL;
            texts[depth++] = txt;
            cur = ts_node_parent(cur);
            continue;
        }
        if (strcmp(t, KIND_COMPILATION_UNIT) == 0)
            break;
        cur = ts_node_parent(cur); /* declaration_list / preproc wrappers */
    }
    if (depth == 0)
        return NULL;
    size_t len = 0;
    for (size_t i = 0; i < depth; i++)
        len += strlen(texts[depth - 1 - i]) + 1;
    char *out = oc_arena_alloc(a, len);
    if (!out)
        return NULL;
    size_t w = 0;
    for (size_t i = 0; i < depth; i++) {
        const char *seg = texts[depth - 1 - i];
        size_t sl = strlen(seg);
        if (w)
            out[w++] = '.';
        memcpy(out + w, seg, sl);
        w += sl;
    }
    out[w] = '\0';
    return out;
}

/* C# (SPRINT-14): record the file's declared dotted namespace(s) as
 * parse hints -- the Go package_clause channel -- for same-namespace
 * OC005 marking. The walk descends everywhere, so preprocessor-wrapped
 * and nested namespaces are all recorded. Returns 0 on OOM. */
static int csharp_record_namespaces(oc_arena *a, TSNode root, const char *src, oc_hint_vec *hints,
                                    const char *path) {
    err_frame *free_list = NULL;
    err_frame *stack;
    err_frame *rf = (err_frame *)oc_arena_alloc(a, sizeof(*rf));
    if (!rf)
        return 0;
    rf->node = root;
    rf->next = NULL;
    stack = rf;
    while (stack) {
        err_frame *cur = stack;
        stack = cur->next;
        TSNode n = cur->node;
        cur->next = free_list;
        free_list = cur;
        const char *t = ts_node_type(n);
        if (strcmp(t, KIND_NAMESPACE_DECLARATION) == 0 ||
            strcmp(t, KIND_FILE_SCOPED_NAMESPACE_DECLARATION) == 0) {
            char *ns = csharp_ns_chain(a, n, src);
            if (ns && !oc_surface_hint_push_namespace(hints, a, path, ns))
                return 0;
        }
        if (!err_push_children(a, &stack, &free_list, n))
            return 0;
    }
    return 1;
}

/* Rust (SPRINT-15): TRUE when the bodyless mod_item is preceded by a
 * sibling attribute_item whose text carries `path = ` -- the attribute
 * MOVES the file, so probing the conventional name could fabricate a
 * WRONG edge (docs/LANGUAGES.md Rust section 5). Any other attribute
 * (`#[cfg(...)]`, ...) does not move the file: the conventional probe
 * stands (the C# `#if` keep-discipline: both branches stay analyzed,
 * over-report never hides). */
static int rust_mod_is_path_attributed(TSNode mod_item, const char *src) {
    TSNode prev = ts_node_prev_sibling(mod_item);
    while (!ts_node_is_null(prev)) {
        if (ts_node_is_named(prev)) {
            const char *t = ts_node_type(prev);
            if (strcmp(t, "attribute_item") == 0) {
                uint32_t s = ts_node_start_byte(prev), e = ts_node_end_byte(prev);
                size_t len = (size_t)(e - s);
                if (len >= 6 && memcmp(src + s, "#[path", 6) == 0)
                    return 1;
                return 0; /* first preceding attribute decides; a second
                           * attribute never overrides the first */
            }
            break; /* a non-attribute named sibling ends the walk */
        }
        prev = ts_node_prev_sibling(prev); /* skip anonymous trivia */
    }
    return 0;
}

/* Rust (SPRINT-15): the leaf binding name -- the LAST path segment of
 * the pre-alias leaf (the target's own export name; the alias is a
 * local rename and never a marking predicate). A glob leaf (`::*`)
 * binds NULL (fail-open). Returns an arena copy or NULL (glob / empty /
 * OOM -- the caller pushes the wildcard mark for NULL). */
static char *rust_leaf_bind_name(oc_arena *a, const char *leaf) {
    if (!leaf || leaf[0] == '\0')
        return NULL;
    size_t len = strlen(leaf);
    if (len >= 3 && strcmp(leaf + len - 3, "::*") == 0)
        return NULL; /* glob: fail-open wildcard */
    const char *cut = strrchr(leaf, ':');
    if (cut && cut > leaf && *(cut - 1) == ':')
        return oc_arena_strdup(a, cut + 1);
    return oc_arena_strdup(a, leaf);
}

/* The leaf shapes of a use-tree (SPRINT-26): identifier /
 * scoped_identifier, the bare crate-self-super keywords, and the glob. */
static int rust_use_is_leaf(const char *t) {
    static const char *const RUST_LEAF_KINDS[] = {
        "identifier", "scoped_identifier", "crate", "self", "super", "use_wildcard", NULL};
    return kind_in_list(t, RUST_LEAF_KINDS);
}

/* One leaf specifier (SPRINT-26): spec = prefix::txt (or txt bare),
 * one import record and one bind record (the leaf segment pre-alias;
 * globs bind NULL). Returns 0 on allocation failure (*oom set). */
static int rust_leaf_emit(oc_arena *a, const char *prefix, const char *txt, const char *from_path,
                          oc_import_vec *imports, oc_bind_vec *binds, oc_lang_family family,
                          int *oom) {
    char *spec;
    if (prefix[0] != '\0')
        spec = oc_arena_sprintf(a, "%s::%s", prefix, txt);
    else
        spec = oc_arena_strdup(a, txt);
    if (!spec) {
        *oom = 1;
        return 0;
    }
    if (imports && !oc_imports_push(imports, a, from_path, spec, family)) {
        *oom = 1;
        return 0;
    }
    if (binds) {
        char *bname = rust_leaf_bind_name(a, spec);
        if (!oc_surface_bind_push(binds, a, from_path, spec, bname, family)) {
            *oom = 1;
            return 0;
        }
    }
    return 1;
}

/* The brace group (SPRINT-26): every named child is itself a use-tree
 * node (commas are anonymous); nested groups pass the prefix through
 * unchanged (the relative paths join at the leaf emitters). */
/* (SPRINT-27 W6) the rust use-tree expansion context, one struct
 * instead of the eight threaded parameters (the OC023 self-scan
 * finding): the arena and source, the importing file, the import/bind
 * sinks, the family and the shared OOM flag. */
typedef struct rust_use_ctx {
    oc_arena *a;
    const char *src;
    const char *from_path;
    oc_import_vec *imports;
    oc_bind_vec *binds;
    oc_lang_family family;
    int *oom;
    oc_status *st;
} rust_use_ctx;

static int rust_use_expand(rust_use_ctx *cx, TSNode n, const char *prefix, int depth);
static int rust_use_list_expand(rust_use_ctx *cx, TSNode n, const char *prefix, int depth) {
    uint32_t nc = ts_node_child_count(n);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(n, i);
        if (!ts_node_is_named(c))
            continue;
        if (!rust_use_expand(cx, c, prefix, depth + 1))
            return 0;
    }
    return 1;
}

/* The scoped_use_list prefix join (SPRINT-26): path::prefix (or the
 * bare path when no prefix yet); an absent path passes the prefix
 * through. */
static char *rust_scoped_prefix(oc_arena *a, TSNode path, const char *prefix, const char *src) {
    char *ptxt = ts_node_is_null(path) ? NULL : node_text(a, path, src);
    if (!ptxt)
        return oc_arena_strdup(a, prefix);
    if (prefix[0] != '\0')
        return oc_arena_sprintf(a, "%s::%s", prefix, ptxt);
    return oc_arena_strdup(a, ptxt);
}

/* Rust (SPRINT-15): expand one use-tree node into its leaf specifiers,
 * joining the accumulated `prefix` with `::` (the verified node shapes:
 * identifier / scoped_identifier / bare crate-self-super / use_as_clause
 * / use_wildcard / scoped_use_list / nested use_list). Each leaf pushes
 * ONE import record and ONE bind record (the leaf segment pre-alias;
 * globs bind NULL). Returns 0 on OOM or on exceeding the nesting budget
 * (the caller aborts the parse -- fail loud, never silently partial).
 *
 * H-2 (P-2): this walk used to recurse once per nesting level with no
 * depth limit while allocating an ever-longer prefix at every level --
 * a 500 KB Rust file with a 100,000-level use-tree overflowed the C
 * stack (SIGSEGV, ASan: rust_use_expand parser_ts.c:4052/4075, evidence
 * T7) and accumulated O(depth^2) prefix bytes in the arena. The explicit
 * depth budget bounds both; the parse-level tree-depth guard in
 * oc_parser_ts_parse provides the outer defense. */
#define OC_RUST_USE_MAX_DEPTH 256
static int rust_use_expand(rust_use_ctx *cx, TSNode n, const char *prefix, int depth) {
    if (*cx->oom)
        return 0;
    if (depth >= OC_RUST_USE_MAX_DEPTH) {
        oc_status_set(cx->st, OC_ERR_PARSE,
                      "Rust use-tree in '%s' nests more than %d levels deep -- over the "
                      "expansion budget; refusing (fail loud, never guessed)",
                      cx->from_path, OC_RUST_USE_MAX_DEPTH);
        return 0;
    }
    const char *t = ts_node_type(n);
    if (rust_use_is_leaf(t)) {
        char *txt = node_text(cx->a, n, cx->src);
        if (!txt)
            txt = oc_arena_strdup(cx->a, "");
        return rust_leaf_emit(cx->a, prefix, txt ? txt : "", cx->from_path, cx->imports, cx->binds,
                              cx->family, cx->oom);
    }
    if (strcmp(t, "use_as_clause") == 0) {
        TSNode path = ts_node_child_by_field_name(n, "path", 4);
        if (ts_node_is_null(path))
            return 1; /* unreadable path: nothing recorded, never guessed */
        char *txt = node_text(cx->a, path, cx->src);
        if (!txt)
            return 1;
        return rust_leaf_emit(cx->a, prefix, txt, cx->from_path, cx->imports, cx->binds, cx->family,
                              cx->oom);
    }
    if (strcmp(t, "use_list") == 0)
        return rust_use_list_expand(cx, n, prefix, depth);
    if (strcmp(t, "scoped_use_list") == 0) {
        TSNode path = ts_node_child_by_field_name(n, "path", 4);
        TSNode list = ts_node_child_by_field_name(n, "list", 4);
        char *new_prefix = rust_scoped_prefix(cx->a, path, prefix, cx->src);
        if (!new_prefix) {
            *cx->oom = 1;
            return 0;
        }
        if (ts_node_is_null(list))
            return 1;
        return rust_use_expand(cx, list, new_prefix, depth + 1);
    }
    /* metavariable and anything else: nothing recorded, never guessed */
    return 1;
}

/* The exactly-one-static-string argument guard shared by the Ruby
 * require and PHP include channels (SPRINT-26): the holder node must
 * carry EXACTLY ONE named `string` child whose own named children are
 * all `string_content` (require / include take exactly one STATIC
 * argument; a multi-argument call, a non-string argument, an
 * interpolated or heredoc payload would fabricate a path that is not
 * what the code loads -- the guard records NOTHING in those shapes,
 * never guessed). Returns the string node, or a null node when the
 * shape is not the honest one. */
static TSNode require_static_string_arg(TSNode holder) {
    TSNode arg = null_tsnode();
    uint32_t nc = ts_node_child_count(holder);
    int n_named = 0;
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(holder, i);
        if (!ts_node_is_named(c))
            continue;
        if (strcmp(ts_node_type(c), "string") != 0)
            return null_tsnode(); /* a non-string argument: not the honest shape */
        if (++n_named > 1)
            return null_tsnode(); /* exactly ONE static string child (the guard) */
        arg = c;
    }
    if (n_named != 1)
        return null_tsnode();
    /* interpolation / heredoc guard: every NAMED child of the string
     * must be plain string_content (a dynamic payload is never guessed) */
    uint32_t sc = ts_node_child_count(arg);
    for (uint32_t i = 0; i < sc; i++) {
        TSNode c = ts_node_child(arg, i);
        if (!ts_node_is_named(c))
            continue;
        if (strcmp(ts_node_type(c), "string_content") != 0)
            return null_tsnode();
    }
    return arg;
}

/* Ruby (SPRINT-16): the require call shape -- the method text must be
 * `require` or `require_relative` (receiver forms like Kernel.require
 * keep the same method field), and the argument list must carry EXACTLY
 * ONE named child of type `string` whose named children are all
 * `string_content` (Kernel#require takes exactly one STATIC argument; a
 * multi-argument call, a non-string argument, an interpolated or heredoc
 * string would fabricate a path that is not what the code loads -- the
 * guard records NOTHING in those shapes, never guessed). On success *out
 * is the recorded specifier carrying its own channel tag
 * (`require_relative p` / `require p` -- the Rust `mod ` precedent).
 * Returns 0 when the shape is not the honest one (nothing recorded). */
static int ruby_require_shape(oc_arena *a, TSNode meth, TSNode args, const char *src, char **out) {
    *out = NULL;
    if (ts_node_is_null(meth) || ts_node_is_null(args))
        return 0;
    char *mname = node_text(a, meth, src);
    if (!mname)
        return 0;
    int relative;
    if (strcmp(mname, "require_relative") == 0)
        relative = 1;
    else if (strcmp(mname, "require") == 0)
        relative = 0;
    else
        return 0;
    TSNode arg = require_static_string_arg(args);
    if (ts_node_is_null(arg))
        return 0;
    char *payload = string_payload(a, arg, src);
    if (!payload || payload[0] == '\0')
        return 0;
    *out = oc_arena_sprintf(a, "%s %s", relative ? "require_relative" : "require", payload);
    return *out != NULL;
}

/* PHP (SPRINT-19): the require/include expression shape -- the node must
 * be one of the four expression kinds and the argument list must carry
 * EXACTLY ONE named child of type `string` whose named children are all
 * `string_content` (include takes exactly one STATIC argument; a
 * multi-child argument list, a concatenation, an interpolated or
 * variable argument would fabricate a path that is not what the code
 * loads -- the guard records NOTHING in those shapes, never guessed).
 * On success *out is the recorded specifier carrying its own channel
 * tag (`require p` / `require_once p` / `include p` /
 * `include_once p` -- the Rust `mod ` precedent; a use record is a bare
 * qualified name and cannot carry a space, so the two PHP channels
 * cannot collide). Returns 0 when the shape is not the honest one
 * (nothing recorded). */
static int php_include_shape(oc_arena *a, TSNode expr, const char *src, char **out) {
    *out = NULL;
    const char *t = ts_node_type(expr);
    const char *kw;
    if (strcmp(t, "require_expression") == 0)
        kw = "require";
    else if (strcmp(t, "require_once_expression") == 0)
        kw = "require_once";
    else if (strcmp(t, "include_expression") == 0)
        kw = "include";
    else if (strcmp(t, "include_once_expression") == 0)
        kw = "include_once";
    else
        return 0;
    TSNode arg = require_static_string_arg(expr);
    if (ts_node_is_null(arg))
        return 0;
    char *payload = string_payload(a, arg, src);
    if (!payload || payload[0] == '\0')
        return 0;
    *out = oc_arena_sprintf(a, "%s %s", kw, payload);
    return *out != NULL;
}

/* C (SPRINT-20): the include directive's honest static shapes. The path
 * child of a preproc_include (verified by the adoption probe) is one of:
 *   - string_literal: the quoted form, payload = the string content ->
 *     specifier `include <p>`;
 *   - system_lib_string: the angle form, a LEAF node whose text carries
 *     the angle brackets -> specifier `system <p>`;
 *   - identifier / call_expression: a macro path (#include HEADER) -- the
 *     payload is not static text, NOTHING is recorded (never guessed).
 * Payload guards shared with the PHP include channel: non-empty, no
 * control characters, no backslash separators (non-portable; also the
 * Ruby/PHP escape-guard discipline). Returns 0 when the shape is not an
 * honest static path (nothing recorded). */
static int c_include_shape(oc_arena *a, TSNode path, const char *src, char **out) {
    *out = NULL;
    if (ts_node_is_null(path))
        return 0;
    const char *t = ts_node_type(path);
    const char *kw;
    if (strcmp(t, "string_literal") == 0) {
        kw = "include";
    } else if (strcmp(t, "system_lib_string") == 0) {
        kw = "system";
    } else {
        return 0; /* a macro path: not a static payload */
    }
    char *payload;
    if (strcmp(t, "string_literal") == 0) {
        payload = string_payload(a, path, src);
    } else {
        char *raw = node_text(a, path, src);
        size_t len = raw ? strlen(raw) : 0;
        if (len >= 2 && raw[0] == '<' && raw[len - 1] == '>') {
            raw[len - 1] = '\0';
            payload = oc_arena_strdup(a, raw + 1);
        } else {
            payload = NULL;
        }
    }
    if (!payload || payload[0] == '\0')
        return 0;
    for (const char *q = payload; *q; q++)
        if (*q == '\\' || (unsigned char)*q < 0x20)
            return 0;
    *out = oc_arena_sprintf(a, "%s %s", kw, payload);
    return *out != NULL;
}

/* PHP (SPRINT-19): the binding name of one use clause -- the LAST
 * backslash segment of the qualified name (the simple name the resolved
 * file's export carries). The `as` alias is the importing file's LOCAL
 * name and never narrows the marking (the C# alias discipline): binding
 * the alias would false-positive OC005 on the declared name. */
static char *php_use_bind_name(oc_arena *a, const char *qname) {
    const char *last = strrchr(qname, '\\');
    return oc_arena_strdup(a, last ? last + 1 : qname);
}

/* PHP (SPRINT-19): the import target of one use clause -- the clause's
 * own `name` or `qualified_name` child (no name FIELD exists on
 * namespace_use_clause; the target comes before the optional
 * function/const keyword tokens and the as-alias, so the FIRST named
 * child of those two types is the qualified name as written). */
static char *php_clause_target(oc_arena *a, TSNode clause, const char *src) {
    uint32_t k = ts_node_child_count(clause);
    for (uint32_t i = 0; i < k; i++) {
        TSNode c = ts_node_child(clause, i);
        if (!ts_node_is_named(c))
            continue;
        if (node_is(c, "name") || node_is(c, "qualified_name"))
            return node_text(a, c, src);
    }
    return NULL;
}

/* Records one use clause (SPRINT-26): one import + one bind (the
 * binding is the name's own last segment -- the alias never narrows
 * marking, the C# alias discipline). */
static int php_push_clause(oc_arena *a, const char *from_path, const char *name,
                           oc_import_vec *imports, oc_bind_vec *binds, oc_lang_family family,
                           int *oom) {
    if (imports && !oc_imports_push(imports, a, from_path, name, family)) {
        *oom = 1;
        return 0;
    }
    if (binds) {
        char *bname = php_use_bind_name(a, name);
        if (!bname || !oc_surface_bind_push(binds, a, from_path, name, bname, family)) {
            *oom = 1;
            return 0;
        }
    }
    return 1;
}

/* One pass over the clause children of a use declaration (SPRINT-26):
 * the grouped form's clauses live in the namespace_use_group body, the
 * direct clauses are the declaration's own namespace_use_clause
 * children; `prefix` (the grouped form's namespace_name, or NULL for
 * the direct clauses) prepends to each record. */
static int php_expand_clauses(oc_arena *a, TSNode holder, const char *src, const char *from_path,
                              const char *prefix, oc_import_vec *imports, oc_bind_vec *binds,
                              oc_lang_family family, int *oom) {
    uint32_t nc = ts_node_child_count(holder);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode clause = ts_node_child(holder, i);
        if (!ts_node_is_named(clause) || strcmp(ts_node_type(clause), "namespace_use_clause") != 0)
            continue;
        char *nm = php_clause_target(a, clause, src);
        if (!nm || nm[0] == '\0')
            continue; /* unreadable clause: nothing recorded, never guessed */
        const char *name = nm;
        if (prefix) {
            /* the group prefix prepends (an empty namespace_name still
             * records the clause on its own copy -- the original shape) */
            char *full =
                prefix[0] ? oc_arena_sprintf(a, "%s\\%s", prefix, nm) : oc_arena_strdup(a, nm);
            if (!full) {
                *oom = 1;
                return 0;
            }
            name = full;
        }
        if (!php_push_clause(a, from_path, name, imports, binds, family, oom))
            return 0;
    }
    return 1;
}

/* PHP (SPRINT-19): expand one namespace_use_declaration into its clause
 * records -- one import + one bind per clause (the Rust use-tree
 * expansion precedent). Shapes (verified at adoption):
 *   - direct clauses as named children (each: an optional function/
 *     const keyword token, a name/qualified_name child, an optional
 *     alias FIELD behind `as`);
 *   - the grouped form: a namespace_name prefix + a body field holding
 *     a namespace_use_group whose clauses are the same shapes (the
 *     group prefix prepends).
 * `use function`/`use const` clauses record the SAME record shape (the
 * resolver's classmap discipline decides resolution). Returns 0 on OOM
 * (the caller aborts the parse -- fail loud, never silently partial). */
static int php_use_expand(oc_arena *a, TSNode decl, const char *src, const char *from_path,
                          oc_import_vec *imports, oc_bind_vec *binds, oc_lang_family family,
                          int *oom) {
    char prefix[512];
    prefix[0] = '\0';
    TSNode group = null_tsnode();
    uint32_t nc = ts_node_child_count(decl);
    /* pass 1: find the grouped form's prefix + body */
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(decl, i);
        if (!ts_node_is_named(c))
            continue;
        if (strcmp(ts_node_type(c), "namespace_name") == 0) {
            char *txt = node_text(a, c, src);
            if (!txt)
                return 1;
            if (snprintf(prefix, sizeof(prefix), "%s", txt) >= (int)sizeof(prefix))
                return 1;
        } else if (strcmp(ts_node_type(c), "namespace_use_group") == 0) {
            group = c;
        }
    }
    if (!ts_node_is_null(group))
        return php_expand_clauses(a, group, src, from_path, prefix, imports, binds, family, oom);
    /* pass 2: direct clauses */
    return php_expand_clauses(a, decl, src, from_path, NULL, imports, binds, family, oom);
}

/*
 * H-5: syntax-tree depth budget. gprof on a 30,000-deep nested-call
 * chain: 95% of wall time inside ts_query_cursor__advance -- the
 * vendored tree-sitter query engine is quadratic on adversarially deep
 * trees, and every pass in this file (functions, accessors, imports,
 * exports, surface) runs query cursors over the same root. Legitimate
 * code nests orders of magnitude below this budget (the deepest pinned
 * fixture, brace_bomb.js, sits near ~2k raw bracket levels); anything
 * deeper is hostile input and is refused LOUDLY before any cursor runs,
 * per the project contract (scan.c aborts the run with this message).
 * The probe itself is one linear arena-stack DFS (the diagnose_tree /
 * count_complexity pattern) -- no quadratic behavior, no recursion.
 */
#define OC_TS_MAX_TREE_DEPTH 8192

static uint32_t ts_max_depth(oc_arena *a, TSNode root) {
    typedef struct dframe {
        TSNode node;
        uint32_t depth;
        struct dframe *next;
    } dframe;
    dframe *free_list = NULL;
    dframe *stack; /* assigned from rootf before any read (the OC038 gate) */
    uint32_t maxd = 0;

    dframe *rootf = (dframe *)oc_arena_alloc(a, sizeof(*rootf));
    if (!rootf)
        return 0; /* OOM: caller fails loud, never fails open */
    rootf->node = root;
    rootf->depth = 1;
    rootf->next = NULL;
    stack = rootf;

    while (stack) {
        dframe *cur = stack;
        stack = cur->next;
        TSNode n = cur->node;
        uint32_t d = cur->depth;
        cur->next = free_list;
        free_list = cur;

        if (d > maxd)
            maxd = d;
        uint32_t nc = ts_node_child_count(n);
        for (uint32_t i = 0; i < nc; i++) {
            dframe *nf = free_list;
            if (nf) {
                free_list = nf->next;
            } else {
                nf = (dframe *)oc_arena_alloc(a, sizeof(*nf));
                if (!nf)
                    return 0; /* OOM: caller fails loud */
            }
            nf->node = ts_node_child(n, i);
            nf->depth = d + 1;
            nf->next = stack;
            stack = nf;
        }
    }
    return maxd;
}

/* ---- C linkage-specification normalization (self-scan zero-parse-errors) ----
 *
 * ISO C++ linkage specifications (`extern "C" { ... }`, `extern "C" decl`)
 * are not part of the C grammar: tree-sitter-c emits ERROR nodes at the
 * string literal, and every conventional C++-interop header in the wild --
 * including OmniCheck's own oc headers -- parses dirty. The fix is a
 * parse-time normalization, NOT a grammar fork: blank the linkage tokens
 * space-for-char (newlines preserved, byte offsets unchanged) and drop the
 * matching braces, then hand tree-sitter pure C. The resulting tree maps
 * 1:1 onto the untouched source bytes, so consumers that quote text by
 * offset (OC002 comment markers, OC011 patterns) read the original bytes
 * and are unaffected. The transform is a pure function of the input, so
 * byte-level determinism holds. Applied for the "c" grammar always (the
 * wrapper is not valid C) and for the "cpp" grammar on routed HEADERS,
 * where the #ifdef-split guard shape errors under both grammars
 * as-written. */

static int oc_scan_is_ident(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* Blank/tab/newline/CR run starting at j (the linkage scanner's
 * whitespace class). (SPRINT-26) */
static size_t oc_skip_link_ws(const char *s, size_t len, size_t j) {
    while (j < len && (s[j] == ' ' || s[j] == '\t' || s[j] == '\n' || s[j] == '\r'))
        j++;
    return j;
}

/* The quoted linkage name at j (SPRINT-26): "C" or "C++" (a bare `C+`
 * is not a linkage name). Returns 1 with *end just past the closing
 * quote. */
static int oc_linkage_name(const char *s, size_t len, size_t j, size_t *end) {
    if (j >= len || s[j] != '"')
        return 0;
    j++;
    if (j >= len || s[j] != 'C')
        return 0;
    j++;
    if (j + 1 < len && s[j] == '+' && s[j + 1] == '+')
        j += 2;
    else if (j < len && s[j] == '+')
        return 0; /* `C+` is not a linkage name */
    if (j >= len || s[j] != '"')
        return 0;
    *end = j + 1;
    return 1;
}

/* The `extern` head at i (SPRINT-26): keyword boundary checks (plain
 * `extern int x;` never matches -- part of a longer identifier is
 * rejected on both sides), the whitespace run, the quoted linkage name.
 * Returns 1 with *link_end just past the closing quote. */
static int oc_linkage_head(const char *s, size_t len, size_t i, size_t *link_end) {
    static const char KW[] = "extern";
    if (i + sizeof(KW) > len)
        return 0;
    for (size_t k = 0; k < 6; k++)
        if (s[i + k] != KW[k])
            return 0;
    if (i > 0 && oc_scan_is_ident(s[i - 1]))
        return 0; /* part of a longer identifier */
    if (i + 6 < len && oc_scan_is_ident(s[i + 6]))
        return 0;
    size_t end = 0;
    if (!oc_linkage_name(s, len, oc_skip_link_ws(s, len, i + 6), &end))
        return 0;
    *link_end = end;
    return 1;
}

/* Whitespace AND comments between the closing quote and the optional
 * opening brace are skipped (a commented brace is legal). Returns 0 on
 * an UNTERMINATED block comment -- the caller keeps the declaration
 * form and leaves *brace_open untouched (the pinned quirk). (SPRINT-26) */
static int oc_linkage_skip_comments(const char *s, size_t len, size_t *k2) {
    for (;;) {
        *k2 = oc_skip_link_ws(s, len, *k2);
        if (*k2 + 1 < len && s[*k2] == '/' && s[*k2 + 1] == '/') {
            while (*k2 < len && s[*k2] != '\n')
                (*k2)++;
            continue;
        }
        if (*k2 + 1 < len && s[*k2] == '/' && s[*k2 + 1] == '*') {
            const char *end = strstr(s + *k2 + 2, "*/");
            if (!end)
                return 0; /* unterminated comment: declaration form, done */
            *k2 = (size_t)(end - s) + 2;
            continue;
        }
        return 1;
    }
}

/* Match `extern` <ws> `"C"` or `"C++"` at i (CODE state). On success set
 * *link_end just past the closing quote and *brace_open to the index of
 * the opening brace of the block form, or (size_t)-1 for the declaration
 * form. Whitespace AND comments between the quote and the brace are
 * skipped (a commented brace is legal). Returns 0 when the text at
 * i is not a linkage specification (plain `extern int x;` never matches:
 * the quote is mandatory). */
static int oc_match_linkage_spec(const char *s, size_t len, size_t i, size_t *link_end,
                                 size_t *brace_open) {
    if (!oc_linkage_head(s, len, i, link_end))
        return 0;
    size_t k2 = *link_end;
    if (!oc_linkage_skip_comments(s, len, &k2))
        return 1; /* unterminated comment: declaration form, brace_open untouched */
    *brace_open = (k2 < len && s[k2] == '{') ? k2 : (size_t)-1;
    return 1;
}

/* The linkage stripper's lexer states (SPRINT-26): plain code, inside a
 * string, inside a char literal, inside a line or block comment. */
typedef enum { OC_CX_CODE, OC_CX_STR, OC_CX_CHR, OC_CX_LINEC, OC_CX_BLOCKC } oc_c_lex_state;

/* The CODE-state transitions (SPRINT-26): entering a string, a char
 * literal, a line or block comment; any other byte is plain code. */
static oc_c_lex_state oc_c_code_step(char c, const char *s, size_t len, size_t i) {
    if (c == '"')
        return OC_CX_STR;
    if (c == '\'')
        return OC_CX_CHR;
    if (c == '/' && i + 1 < len && s[i + 1] == '/')
        return OC_CX_LINEC;
    if (c == '/' && i + 1 < len && s[i + 1] == '*')
        return OC_CX_BLOCKC;
    return OC_CX_CODE;
}

/* The non-CODE states consume exactly one token (SPRINT-26): an escaped
 * byte rides with its backslash; the closing quote / delimiter returns
 * to CODE. Returns the index just past the consumed bytes. */
static size_t oc_c_inner_step(const char *s, size_t len, size_t i, oc_c_lex_state *st) {
    char c = s[i];
    switch (*st) {
    case OC_CX_STR:
        if (c == '\\')
            return i + 2;
        if (c == '"')
            *st = OC_CX_CODE;
        return i + 1;
    case OC_CX_CHR:
        if (c == '\\')
            return i + 2;
        if (c == '\'')
            *st = OC_CX_CODE;
        return i + 1;
    case OC_CX_LINEC:
        if (c == '\n')
            *st = OC_CX_CODE;
        return i + 1;
    case OC_CX_BLOCKC:
        if (c == '*' && i + 1 < len && s[i + 1] == '/') {
            *st = OC_CX_CODE;
            return i + 2;
        }
        return i + 1;
    default: /* OC_CX_CODE: handled by the caller */
        return i + 1;
    }
}

/* One full scanner step over the byte at i, any state (SPRINT-26):
 * returns the index just past the consumed bytes, updating *st. */
static size_t oc_c_lex_step(const char *s, size_t len, size_t i, oc_c_lex_state *st) {
    if (*st != OC_CX_CODE)
        return oc_c_inner_step(s, len, i, st);
    *st = oc_c_code_step(s[i], s, len, i);
    if (*st == OC_CX_LINEC || *st == OC_CX_BLOCKC)
        return i + 2;
    return i + 1;
}

/* Blanks the block form's wrapper braces and everything the scanner
 * walks to the matching closing brace (SPRINT-26): the opening brace at
 * bo and, when the braces balance, the closing one; the body stays
 * as-is (it is valid C already). Returns 0 on UNBALANCED braces -- the
 * caller leaves the rest untouched (the honest-degradation discipline).
 * The scan continues the shared lexer state *st. */
static int oc_strip_linkage_block(char *s, size_t len, size_t bo, oc_c_lex_state *st) {
    s[bo] = ' ';
    size_t i = bo + 1;
    int depth = 1;
    while (i < len && depth > 0) {
        oc_c_lex_state before = *st;
        char d = s[i];
        i = oc_c_lex_step(s, len, i, st);
        if (before == OC_CX_CODE) {
            if (d == '{')
                depth++;
            else if (d == '}')
                depth--;
        }
    }
    if (depth != 0)
        return 0;   /* unbalanced input: leave the rest untouched */
    s[i - 1] = ' '; /* the matching closing brace */
    return 1;
}

/* Blank `extern "C"` wrappers in-place. s is a mutable copy of the source;
 * every stripped byte becomes a space (except newlines, which stay
 * newlines so line/column accounting is untouched). Returns 1 when at
 * least one linkage specification was stripped: the wrapper-presence
 * fact survives the normalization for the header sniff. */
static int oc_strip_c_linkage(char *s, size_t len) {
    oc_c_lex_state st = OC_CX_CODE;
    size_t i = 0;
    int stripped = 0;
    while (i < len) {
        char c = s[i];
        if (st == OC_CX_CODE && c == 'e') {
            size_t le = 0, bo = 0;
            if (oc_match_linkage_spec(s, len, i, &le, &bo)) {
                stripped = 1;
                for (size_t k = i; k < le; k++)
                    if (s[k] != '\n')
                        s[k] = ' ';
                i = le;
                if (bo != (size_t)-1 && !oc_strip_linkage_block(s, len, bo, &st))
                    return stripped; /* unbalanced input: leave the rest untouched */
                continue;
            }
        }
        i = oc_c_lex_step(s, len, i, &st);
    }
    return stripped;
}

/* Header-suffix check for the cpp-grammar parse gate: routed HEADERS
 * need the wrapper blanked because the #ifdef-split guard shape is
 * unparseable as-written under every grammar; real C++ SOURCES
 * (.cpp/.cc/.cxx) keep their native linkage_specification trees. */
static int oc_path_is_c_header(const char *path) {
    if (!path)
        return 0;
    size_t n = strlen(path);
    static const char *const SUFS[] = {".h", ".hpp", ".hh", ".hxx"};
    for (unsigned k = 0; k < 4; k++) {
        size_t sl = strlen(SUFS[k]);
        if (n > sl && strcmp(path + n - sl, SUFS[k]) == 0)
            return 1;
    }
    return 0;
}

/* (SPRINT-26) per-parse context threaded through the ts_parse_tree /
 * ts_depth_guard / ts_record_hints / ts_scan_* phase helpers below.
 * Fields are populated progressively by oc_parser_ts_parse: e first,
 * tree/root right after ts_parse_tree succeeds, file_id by ts_open_file.
 * Phase helpers only read fields the orchestrator already set; no
 * helper frees cx->tree (the orchestrator owns it and frees it exactly
 * once per return path, as the pre-split code did inline). */
struct ts_parse_ctx {
    oc_parser *p;
    const oc_parser_input *in;
    oc_graph *g;
    oc_parse_out *out;
    oc_status *st;
    struct oc_lang_entry *e;
    TSTree *tree;
    TSNode root;
    uint32_t file_id;
    int skip_tree_free; /* set ONLY where the pre-split code returned without freeing the tree */
};

/* (SPRINT-26) shebang hint for entry-point classification (OC006). A
 * `#!` line prefix is a shebang ONLY when the `!` is not followed by `[`:
 * Rust inner attributes (`#![allow(...)]` -- SPRINT-15, measured on
 * the pinned corpus) are item-ish attributes at file top, not
 * executable-line claims; a kernel shebang interpreter path can
 * never start with `[`. PHP (SPRINT-19) is excluded by contract:
 * outside PHP blocks a `#!` line is template TEXT (not a comment,
 * not a kernel claim the way the CLI conventions use it) and the
 * PHP pack claims its runner scripts by NAME conventions only
 * (index.php and the bin glob) -- docs/LANGUAGES.md PHP section 6.
 * Returns 1 on failure (status set, parse aborts). */
static int ts_hint_shebang(struct ts_parse_ctx *cx) {
    oc_parse_out *out = cx->out;
    const oc_parser_input *in = cx->in;
    if (out && out->hints && cx->e->family != OC_LANG_PHP && in->len >= 2 && in->source[0] == '#' &&
        in->source[1] == '!' && !(in->len >= 3 && in->source[2] == '[')) {
        if (!oc_surface_hint_push(out->hints, cx->p->arena, in->path, 1)) {
            oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording file hints");
            return 1;
        }
    }
    return 0;
}

/* (SPRINT-26) package-clause parse fact (Go, SPRINT-26): recorded as a
 * hint so the surface build can claim `package main` files as entry
 * points (docs/LANGUAGES.md §Go.6). Exactly one package_clause per
 * file. */
static int ts_hint_package(struct ts_parse_ctx *cx) {
    if (!(cx->out && cx->out->hints && cx->e->q_package))
        return 0;
    TSQueryCursor *pcur = ts_query_cursor_new();
    ts_query_cursor_exec(pcur, cx->e->q_package, cx->root);
    TSQueryMatch pm;
    int fail = 0;
    if (ts_query_cursor_next_match(pcur, &pm)) {
        TSNode pkg = match_capture(cx->e->q_package, &pm, "pkg");
        if (!ts_node_is_null(pkg)) {
            char *pname = node_text(cx->p->arena, pkg, cx->in->source);
            if (!pname ||
                !oc_surface_hint_push_package(cx->out->hints, cx->p->arena, cx->in->path, pname))
                fail = 1;
        }
    }
    ts_query_cursor_delete(pcur);
    if (fail) {
        oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording package hint");
        return 1;
    }
    return 0;
}

/* (SPRINT-26) family-specific main-fact shape check (Java SPRINT-12,
 * C# SPRINT-13, Rust SPRINT-15, C SPRINT-20 / C++ SPRINT-21, Kotlin
 * SPRINT-22, Scala SPRINT-24). Returns 1 when this q_main match
 * claims the file as an entry point.
 * C#: method named `Main` whose modifier set carries `static` --
 * accessibility NOT required (C# accepts non-public entry points; the
 * fact fires on the declaration as parsed).
 * Rust: the source_file-anchored function_item named `main` (the
 * query's source_file anchor keeps impl/trait methods and nested
 * items out -- the fact fires only on the top-level declaration).
 * C/C++: a function DEFINITION named `main` (the query requires a
 * body, so a lone prototype claims nothing; the query's identifier-
 * only inner declarator keeps C++ member functions and out-of-class
 * definitions out -- probed). C/C++ functions cannot nest, so no
 * anchor is needed; a main behind an #ifdef wrapper still matches
 * (the honest over-claim direction; OC006 severity is INFO and
 * triage decides).
 * Kotlin: the source_file-anchored function DECLARATION with a body
 * named `main` (the Rust branch shape; the query's anchor keeps
 * class/object members out -- probed: a member `fun main` claims
 * nothing). Both entry spellings match: `fun main()` and
 * `fun main(args: Array<String>)`.
 * Scala: BOTH entry spellings carry the name in the capture -- the
 * object-main shape (a function_definition named `main` with a
 * parameters list inside an object_definition) and the Scala 3
 * `@main` annotation shape (the annotation's name-field
 * type_identifier). The object need not be top-level -- the honest
 * over-claim direction, the C #ifdef note (OC006 severity INFO). */
static int ts_main_family_claim(struct ts_parse_ctx *cx, const char *nm, TSQueryMatch *mm) {
    struct oc_lang_entry *e = cx->e;
    if (e->family == OC_LANG_CSHARP) {
        TSNode jdecl = match_capture(e->q_main, mm, "jdecl");
        if (ts_node_is_null(jdecl) || strcmp(nm, "Main") != 0 ||
            !node_has_modifier_text(jdecl, cx->in->source, "static"))
            return 0;
        return 1;
    }
    if (e->family == OC_LANG_RUST || e->family == OC_LANG_C || e->family == OC_LANG_CPP ||
        e->family == OC_LANG_KOTLIN || e->family == OC_LANG_SCALA)
        return strcmp(nm, "main") == 0;
    return 0; /* no main-fact semantics for this family */
}

/* (SPRINT-26) main-method parse fact driver (Java SPRINT-12, C#
 * SPRINT-13): recorded as a hint so the surface build can claim
 * main-method files as entry points (docs/LANGUAGES.md Java section /
 * C# section 6). First matching method wins; one hint per file. */
static int ts_hint_main(struct ts_parse_ctx *cx) {
    if (!(cx->out && cx->out->hints && cx->e->q_main))
        return 0;
    TSQueryCursor *mcur = ts_query_cursor_new();
    ts_query_cursor_exec(mcur, cx->e->q_main, cx->root);
    TSQueryMatch mm;
    int fail = 0;
    while (ts_query_cursor_next_match(mcur, &mm)) {
        TSNode jname = match_capture(cx->e->q_main, &mm, "jname");
        if (ts_node_is_null(jname))
            continue;
        char *nm = node_text(cx->p->arena, jname, cx->in->source);
        if (!nm)
            continue;
        if (!ts_main_family_claim(cx, nm, &mm))
            continue;
        if (!oc_surface_hint_push_main(cx->out->hints, cx->p->arena, cx->in->path))
            fail = 1;
        break; /* one hint per file is enough to claim it */
    }
    ts_query_cursor_delete(mcur);
    if (fail) {
        oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording main-method hint");
        return 1;
    }
    return 0;
}

/* (SPRINT-26) top-level-statements parse fact (C# 9, SPRINT-13): a
 * compilation_unit with a `global_statement` direct child IS the
 * program entry point by specification -- recorded as a hint, the
 * same class of cheap parse fact as the Go package_clause
 * (docs/LANGUAGES.md C# section 6). One hint per file; the query
 * matches at most the direct children. Swift (SPRINT-23): a `#if`
 * condition call rides the same query (the grammar flattens
 * directives) -- the directive builtin set keeps the version check
 * out; every other statement shape claims (docs/LANGUAGES.md Swift
 * section 6). */
static int ts_hint_toplevel(struct ts_parse_ctx *cx) {
    if (!(cx->out && cx->out->hints && cx->e->q_top))
        return 0;
    TSQueryCursor *tcur = ts_query_cursor_new();
    ts_query_cursor_exec(tcur, cx->e->q_top, cx->root);
    TSQueryMatch tm;
    int fail = 0;
    int claimed = 0;
    while (!claimed && ts_query_cursor_next_match(tcur, &tm)) {
        if (cx->e->family == OC_LANG_SWIFT) {
            TSNode stmt = match_capture(cx->e->q_top, &tm, "stmt");
            if (!ts_node_is_null(stmt) &&
                swift_is_directive_condition(cx->p->arena, stmt, cx->in->source))
                continue;
        }
        if (!oc_surface_hint_push_top(cx->out->hints, cx->p->arena, cx->in->path))
            fail = 1;
        claimed = 1;
    }
    ts_query_cursor_delete(tcur);
    if (fail) {
        oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording top-level-statements hint");
        return 1;
    }
    return 0;
}

/* (SPRINT-26) declared-namespace parse fact (C#, SPRINT-14): the
 * file's dotted namespace(s) recorded as hints for same-namespace
 * OC005 marking -- the same class of cheap parse fact as the Go
 * package_clause (docs/LANGUAGES.md C# section 5). */
static int ts_hint_namespaces(struct ts_parse_ctx *cx) {
    if (!(cx->out && cx->out->hints && cx->e->family == OC_LANG_CSHARP))
        return 0;
    if (!csharp_record_namespaces(cx->p->arena, cx->root, cx->in->source, cx->out->hints,
                                  cx->in->path)) {
        oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording namespace hints");
        return 1;
    }
    return 0;
}

/* (SPRINT-26) Swift manifest target fact (SPRINT-23): a Package.swift's
 * declared (target, path) pairs recorded as hints -- the resolver
 * v1-swift's module channel, the manifest-declared facts
 * (docs/LANGUAGES.md Swift section 5). The filename check is SPM's
 * own fixed convention, never a heuristic. */
static int ts_hint_manifest(struct ts_parse_ctx *cx) {
    if (!(cx->out && cx->out->hints && cx->e->family == OC_LANG_SWIFT &&
          swift_is_manifest_path(cx->in->path)))
        return 0;
    int fail = 0;
    swift_manifest_walk(cx->root, cx->p->arena, cx->in->source, cx->out->hints, cx->in->path, 0,
                        &fail);
    if (fail) {
        oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording Swift target hints");
        return 1;
    }
    return 0;
}

/* (SPRINT-26) HINTS phase driver: the six parse-fact blocks, invoked
 * in the pre-split order (shebang, package, main, top-level,
 * namespaces, manifest). Returns OC_ERR_ALLOC after the failing fact
 * set its own status message. */
static oc_code ts_record_hints(struct ts_parse_ctx *cx) {
    if (ts_hint_shebang(cx) || ts_hint_package(cx) || ts_hint_main(cx) || ts_hint_toplevel(cx) ||
        ts_hint_namespaces(cx) || ts_hint_manifest(cx))
        return OC_ERR_ALLOC;
    return OC_OK;
}

/* (SPRINT-26) resolve the symbol name for one q_functions match (the
 * pre-split name-resolution chain). Swift (SPRINT-23): the pinned
 * grammar gives init/deinit no readable name node (the `name` FIELD
 * is the anonymous `init` token -- probed), so their query
 * alternatives carry NO fname capture and the C side synthesizes the
 * honest spellings (the C# constructor precedent: the defining
 * construct names it). C and C++ (SPRINT-20/21): the capture carries
 * the whole function_declarator -- the grammar has no name field, so
 * the symbol name is the identifier at the bottom of the declarator
 * chain (pointer returns, parenthesized and fn-pointer-return shapes
 * included; the cpp walk adds field_identifier, the
 * qualified_identifier name field and the as-written
 * destructor/operator spellings), resolved here, never guessed.
 * Returns NULL for a skipped match; *fname_out carries the (possibly
 * declarator-resolved) name node for the decl_line fallback. */
static char *ts_function_resolve_name(struct ts_parse_ctx *cx, TSQueryMatch *m, TSNode fexpr,
                                      TSNode *fname_out) {
    struct oc_lang_entry *e = cx->e;
    TSNode fname = match_capture(e->q_functions, m, "fname");
    *fname_out = fname;
    if (e->family == OC_LANG_SWIFT && ts_node_is_null(fname)) {
        const char *ft = ts_node_type(fexpr);
        if (strcmp(ft, "init_declaration") != 0 && strcmp(ft, "deinit_declaration") != 0)
            return NULL; /* a named-shape match without a name: unreadable */
        return oc_arena_sprintf(cx->p->arena, "%s",
                                strcmp(ft, "init_declaration") == 0 ? "init" : "deinit");
    }
    if (ts_node_is_null(fname))
        return NULL;
    if (e->family == OC_LANG_C || e->family == OC_LANG_CPP)
        fname = c_declarator_ident(fname);
    *fname_out = fname;
    if (ts_node_is_null(fname))
        return NULL;
    return node_text(cx->p->arena, fname, cx->in->source);
}

/* (SPRINT-26) Go (SPRINT-14): promoted function-value assignments must
 * be the honest shapes only -- single-name left side, non-blank name,
 * plain `=` operator for the assignment shape. Returns 0 when the
 * match must be skipped. */
static int ts_go_function_shape_ok(struct ts_parse_ctx *cx, TSNode fexpr, const char *name) {
    if (strcmp(name, "_") == 0)
        return 0; /* blank identifier: discarded, not a name */
    const char *ft = ts_node_type(fexpr);
    if (strcmp(ft, "short_var_declaration") == 0 || strcmp(ft, "assignment_statement") == 0 ||
        strcmp(ft, "var_spec") == 0) {
        if (!go_promotion_single_name(fexpr))
            return 0;
        if (strcmp(ft, "assignment_statement") == 0 && !go_plain_assign_op(fexpr, cx->in->source))
            return 0;
    }
    return 1;
}

/* (SPRINT-26) Python: every top-level function is importable surface
 * unless the file declares __all__ (handled at surface build). */
static oc_code ts_py_export_function(struct ts_parse_ctx *cx, const char *name, TSNode fexpr,
                                     size_t def_start) {
    if (!(cx->out && cx->out->exports && cx->e->family == OC_LANG_PY && py_is_top_level(fexpr) &&
          name[0] != '_'))
        return OC_OK;
    if (!oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, name, def_start, 0)) {
        oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording exports");
        return OC_ERR_ALLOC;
    }
    return OC_OK;
}

/* (SPRINT-26) one q_functions match: name resolution, Go shape filter,
 * symbol + complexity + signature + (Python) export. OC_OK covers both
 * recorded and skipped matches (the pre-split continue paths). */
static oc_code ts_function_match(struct ts_parse_ctx *cx, TSQueryMatch *m) {
    struct oc_lang_entry *e = cx->e;
    TSNode fbody = match_capture(e->q_functions, m, "fbody");
    TSNode fexpr = match_capture(e->q_functions, m, "fexpr");
    if (ts_node_is_null(fbody))
        return OC_OK;
    TSNode fname = null_tsnode();
    char *name = ts_function_resolve_name(cx, m, fexpr, &fname);
    if (!name || name[0] == '\0')
        return OC_OK;
    if (e->family == OC_LANG_GO && !ts_go_function_shape_ok(cx, fexpr, name))
        return OC_OK;
    size_t def_start = (size_t)ts_node_start_point(fexpr).row + 1;
    size_t def_end = (size_t)ts_node_end_point(fexpr).row + 1;
    size_t decl_line =
        ts_node_is_null(fexpr) ? (size_t)ts_node_start_point(fname).row + 1 : def_start;
    size_t comp = 1 + count_complexity(cx->p->arena, fbody, e->cx_kinds, e->cx_ops, e->cx_ops_node,
                                       cx->in->source, e->family);
    oc_node_id sid = oc_graph_add_symbol(cx->g, OC_NODE_FUNCTION, name, cx->in->path, decl_line,
                                         def_start, def_end);
    if (sid == OC_NODE_INVALID) {
        oc_status_set(cx->st, OC_ERR_ALLOC, MSG_OUT_MEMORY_BUILDING_GRAPH);
        return OC_ERR_ALLOC;
    }
    cx->g->nodes[sid].complexity = comp;
    /* SPRINT-17 (B3): attach the ordered parameter signature. OOM
     * keeps the honest failure mode of the rest of the graph build
     * (hard error, never a silently-missing signature). */
    oc_param *sig = NULL;
    size_t n_sig = 0;
    if (!extract_params(cx->p->arena, fexpr, e->family, cx->in->source, &sig, &n_sig)) {
        oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory extracting signature");
        return OC_ERR_ALLOC;
    }
    if (!oc_graph_set_params(cx->g, sid, sig, n_sig)) {
        oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory storing signature");
        return OC_ERR_ALLOC;
    }
    return ts_py_export_function(cx, name, fexpr, def_start);
}

/* (SPRINT-26) FUNCTIONS phase driver: (decl_line, DEFINITION-EXTENT
 * span) + CONTAINS edges. OBS-2 fix (Sprint 2): the canonical span is
 * the whole defining construct (fexpr), not the body block -- one
 * semantic for every language. For 1TBS JavaScript this equals the old
 * decl..brace span; for Python it now includes the `def` line, closing
 * the cross-language threshold asymmetry. */
static oc_code ts_scan_functions(struct ts_parse_ctx *cx) {
    TSQueryCursor *cur = ts_query_cursor_new();
    ts_query_cursor_exec(cur, cx->e->q_functions, cx->root);
    TSQueryMatch m;
    oc_code rc = OC_OK;
    while (rc == OC_OK && ts_query_cursor_next_match(cur, &m))
        rc = ts_function_match(cx, &m);
    ts_query_cursor_delete(cur);
    return rc;
}

/* (SPRINT-26) one q_bodyless match: a Java bodyless method (SPRINT-14)
 * IS a symbol -- the declaration itself is the definition extent,
 * complexity exactly 1 (no body, no decisions; JaCoCo never carries
 * counters for them, so OC007 honestly marks them uncovered). */
static oc_code ts_bodyless_match(struct ts_parse_ctx *cx, TSQueryMatch *bm) {
    TSNode bname = match_capture(cx->e->q_bodyless, bm, "fname");
    TSNode bexpr = match_capture(cx->e->q_bodyless, bm, "fexpr");
    if (ts_node_is_null(bname) || ts_node_is_null(bexpr))
        return OC_OK;
    char *bname_txt = node_text(cx->p->arena, bname, cx->in->source);
    if (!bname_txt || bname_txt[0] == '\0')
        return OC_OK;
    size_t bs = (size_t)ts_node_start_point(bexpr).row + 1;
    size_t be = (size_t)ts_node_end_point(bexpr).row + 1;
    oc_node_id sid =
        oc_graph_add_symbol(cx->g, OC_NODE_FUNCTION, bname_txt, cx->in->path, bs, bs, be);
    if (sid == OC_NODE_INVALID) {
        oc_status_set(cx->st, OC_ERR_ALLOC, MSG_OUT_MEMORY_BUILDING_GRAPH);
        return OC_ERR_ALLOC;
    }
    cx->g->nodes[sid].complexity = 1;
    /* SPRINT-17 (B3): bodyless declarations carry caller-visible
     * signatures too (Java abstract/interface, Rust traits, Ruby
     * endless defs) -- extract and attach like bodyful ones. */
    oc_param *bsig = NULL;
    size_t n_bsig = 0;
    if (!extract_params(cx->p->arena, bexpr, cx->e->family, cx->in->source, &bsig, &n_bsig)) {
        oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory extracting signature");
        return OC_ERR_ALLOC;
    }
    if (!oc_graph_set_params(cx->g, sid, bsig, n_bsig)) {
        oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory storing signature");
        return OC_ERR_ALLOC;
    }
    return OC_OK;
}

/* (SPRINT-26) Java bodyless methods phase driver (SPRINT-14): abstract
 * and interface methods ARE symbols. The negated-field query cannot
 * match a bodyful method twice. */
static oc_code ts_scan_bodyless(struct ts_parse_ctx *cx) {
    if (!cx->e->q_bodyless)
        return OC_OK;
    TSQueryCursor *bcur = ts_query_cursor_new();
    ts_query_cursor_exec(bcur, cx->e->q_bodyless, cx->root);
    TSQueryMatch bm;
    oc_code rc = OC_OK;
    while (rc == OC_OK && ts_query_cursor_next_match(bcur, &bm))
        rc = ts_bodyless_match(cx, &bm);
    ts_query_cursor_delete(bcur);
    return rc;
}

/* (SPRINT-26) one q_accessors match (SPRINT-14): property/event
 * accessors with a real body are symbols named `Declaring.get` etc.;
 * their decisions were previously counted toward NOTHING (properties
 * are not symbols and class members have no enclosing function -- the
 * accounting hole the promotion closes). Inclusive discipline
 * unchanged for nested lambdas: they count toward the accessor now,
 * too. */
static oc_code ts_accessor_match(struct ts_parse_ctx *cx, TSQueryMatch *am) {
    TSNode abody = match_capture(cx->e->q_accessors, am, "fbody");
    TSNode aexpr = match_capture(cx->e->q_accessors, am, "fexpr");
    if (ts_node_is_null(abody) || ts_node_is_null(aexpr))
        return OC_OK;
    char *aname = NULL;
    int acc_ok = 0;
    if (cx->e->family == OC_LANG_KOTLIN)
        acc_ok = kotlin_accessor_name(cx->p->arena, aexpr, cx->in->source, &aname);
    else if (cx->e->family == OC_LANG_SWIFT)
        acc_ok = swift_accessor_name(cx->p->arena, aexpr, cx->in->source, &aname);
    else
        acc_ok = csharp_accessor_name(cx->p->arena, aexpr, cx->in->source, &aname);
    if (!acc_ok)
        return OC_OK; /* unreadable declaring name or keyword: nothing recorded */
    size_t as = (size_t)ts_node_start_point(aexpr).row + 1;
    size_t ae = (size_t)ts_node_end_point(aexpr).row + 1;
    size_t acomp = 1 + count_complexity(cx->p->arena, abody, cx->e->cx_kinds, cx->e->cx_ops,
                                        cx->e->cx_ops_node, cx->in->source, cx->e->family);
    oc_node_id sid = oc_graph_add_symbol(cx->g, OC_NODE_FUNCTION, aname, cx->in->path, as, as, ae);
    if (sid == OC_NODE_INVALID) {
        oc_status_set(cx->st, OC_ERR_ALLOC, MSG_OUT_MEMORY_BUILDING_GRAPH);
        return OC_ERR_ALLOC;
    }
    cx->g->nodes[sid].complexity = acomp;
    return OC_OK;
}

/* (SPRINT-26) C# accessors phase driver (SPRINT-14). */
static oc_code ts_scan_accessors(struct ts_parse_ctx *cx) {
    if (!cx->e->q_accessors)
        return OC_OK;
    TSQueryCursor *acur = ts_query_cursor_new();
    ts_query_cursor_exec(acur, cx->e->q_accessors, cx->root);
    TSQueryMatch am;
    oc_code rc = OC_OK;
    while (rc == OC_OK && ts_query_cursor_next_match(acur, &am))
        rc = ts_accessor_match(cx, &am);
    ts_query_cursor_delete(acur);
    return rc;
}

/* (SPRINT-26) import-match state: the q_imports captures for one match
 * plus the resolved spec / family bind slots, threaded through the
 * ts_import_* helpers below. */
struct ts_import_rec {
    TSQueryMatch *m;
    TSNode ical;
    TSNode isrc;
    TSNode iname;
    TSNode imod;
    TSNode ist;
    TSNode est;
    TSNode ifs;
    TSNode ispec;
    TSNode imeth;
    TSNode ial;
    const char *spec;
    char *java_bind;   /* Java: the binding name (NULL = wildcard) */
    char *csharp_bind; /* C#: the static form binds the type simple name */
    char *kt_bind;     /* Kotlin/Swift (SPRINT-22/23): the binding name
                        * (NULL = wildcard or ambiguous member) */
};

/* (SPRINT-26) import spec-resolution outcomes: fall through to the
 * generic record push (TS_IMP_NEXT), match finished (TS_IMP_DONE), OOM
 * abort with status set (TS_IMP_FAIL), abort returning the code the
 * status already carries -- the Rust use-tree depth-budget path
 * (TS_IMP_STCODE; the status is always set there, never OC_OK). */
enum { TS_IMP_NEXT = 0, TS_IMP_DONE, TS_IMP_FAIL, TS_IMP_STCODE };

/* (SPRINT-26) capture the q_imports match into the record. */
static void ts_import_captures(struct ts_parse_ctx *cx, TSQueryMatch *m, struct ts_import_rec *r) {
    r->m = m;
    r->ical = match_capture(cx->e->q_imports, m, "ical");
    r->isrc = match_capture(cx->e->q_imports, m, "isrc");
    r->iname = match_capture(cx->e->q_imports, m, "iname");
    r->imod = match_capture(cx->e->q_imports, m, "imod");
    r->ist = match_capture(cx->e->q_imports, m, "ist");
    r->est = match_capture(cx->e->q_imports, m, "est");
    r->ifs = match_capture(cx->e->q_imports, m, "ifs");
    r->ispec = match_capture(cx->e->q_imports, m, "ispec");
    r->imeth = match_capture(cx->e->q_imports, m, "imeth");
    r->ial = match_capture(cx->e->q_imports, m, "ial");
    r->spec = NULL;
    r->java_bind = NULL;
    r->csharp_bind = NULL;
    r->kt_bind = NULL;
}

/* (SPRINT-26) shared include-channel push (PHP include/require and the
 * C/C++ #include): one import record + one bind record with a NULL
 * name (a whole-file claim: loading a file makes all its top-level
 * declarations visible -- the Ruby require discipline). Returns
 * non-zero on OOM (status set). */
static int ts_import_push_include(struct ts_parse_ctx *cx, const char *pspec) {
    if (cx->out->imports &&
        !oc_imports_push(cx->out->imports, cx->p->arena, cx->in->path, pspec, cx->e->family)) {
        oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording include");
        return 1;
    }
    if (cx->out->binds && !oc_surface_bind_push(cx->out->binds, cx->p->arena, cx->in->path, pspec,
                                                NULL, cx->e->family)) {
        oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording include binding");
        return 1;
    }
    return 0;
}

/* (SPRINT-26) the PHP arm of the declaration chain (SPRINT-19): BOTH
 * channels are complete in C -- the use-declaration expansion pushes
 * one import + one bind per clause (the Rust use-tree precedent), and
 * the include channel pushes one import with a NULL bind (a whole-file
 * claim: requiring a file loads all its top-level declarations -- the
 * Ruby require discipline). Either way the match is finished here.
 * docs/LANGUAGES.md PHP section 5. */
static int ts_import_php(struct ts_parse_ctx *cx, struct ts_import_rec *r) {
    if (strcmp(ts_node_type(r->ist), "namespace_use_declaration") == 0) {
        int oom = 0;
        php_use_expand(cx->p->arena, r->ist, cx->in->source, cx->in->path, cx->out->imports,
                       cx->out->binds, cx->e->family, &oom);
        if (oom) {
            oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording use records");
            return TS_IMP_FAIL;
        }
        return TS_IMP_DONE; /* the use channel is complete for this match */
    }
    char *pspec = NULL;
    if (php_include_shape(cx->p->arena, r->ist, cx->in->source, &pspec) &&
        ts_import_push_include(cx, pspec))
        return TS_IMP_FAIL; /* status already set by the shared push */
    return TS_IMP_DONE;     /* the include channel is complete for this match */
}

/* (SPRINT-26) the C/C++ arm of the declaration chain (SPRINT-20/21):
 * the include channel is complete in C -- the shape guard classifies
 * the two static forms (quoted -> `include p`, angle -> `system p`)
 * and a macro path records NOTHING. One import + one bind with a NULL
 * name (a whole-file claim: including a header makes all its
 * declarations visible -- the Ruby require discipline). The cpp family
 * shares the shape guard and the resolver verbatim
 * (docs/LANGUAGES.md C++ section 5). */
static int ts_import_c_include(struct ts_parse_ctx *cx, struct ts_import_rec *r) {
    char *pspec = NULL;
    if (c_include_shape(cx->p->arena, match_capture(cx->e->q_imports, r->m, "ipath"),
                        cx->in->source, &pspec) &&
        ts_import_push_include(cx, pspec))
        return TS_IMP_FAIL; /* status already set by the shared push */
    return TS_IMP_DONE;     /* the include channel is complete for this match */
}

/* (SPRINT-26) the remaining per-family arms of the declaration chain:
 * the spec-shape helpers fill the record (spec + family bind slot) and
 * the match falls through to the generic record push. On failure the
 * spec stays NULL and the empty-spec check skips cleanly (nothing
 * recorded, never guessed). */
static void ts_import_decl_shape(struct ts_parse_ctx *cx, struct ts_import_rec *r) {
    struct oc_lang_entry *e = cx->e;
    char *dspec = NULL;
    if (e->family == OC_LANG_CSHARP) {
        /* C# (SPRINT-13): the static form binds the type simple name
         * (the resolved type's export); plain namespace claims and
         * alias claims bind NULL (fail-open marking). */
        if (csharp_import_shape(cx->p->arena, r->ist, cx->in->source, &dspec, &r->csharp_bind))
            r->spec = dspec;
    } else if (e->family == OC_LANG_JAVA) {
        /* Java (SPRINT-12): the member segment of a static import is
         * stripped from the SPECIFIER and the binding is the resolved
         * class's export name; package wildcards bind NULL. */
        if (java_import_shape(cx->p->arena, r->ist, cx->in->source, &dspec, &r->java_bind))
            r->spec = dspec;
    } else if (e->family == OC_LANG_KOTLIN) {
        /* Kotlin (SPRINT-22): kotlin_import_shape classifies the four
         * shapes (single / member / wildcard / alias), one import + one
         * bind per header. */
        if (kotlin_import_shape(cx->p->arena, r->ist, cx->in->source, &dspec, &r->kt_bind))
            r->spec = dspec;
    } else if (e->family == OC_LANG_SWIFT) {
        /* Swift (SPRINT-23): swift_import_shape classifies the shapes
         * (whole-module / submodule / kind-scoped member); the bind
         * reuses the shared local-bind slot (the push is
         * family-generic). */
        char *sbind = NULL;
        if (swift_import_shape(cx->p->arena, r->ist, cx->in->source, &dspec, &sbind)) {
            r->spec = dspec;
            r->kt_bind = sbind;
        }
    } else if (e->family == OC_LANG_RUBY) {
        /* Ruby (SPRINT-16): the require/require_relative call channel
         * -- the shape guard (method text + exactly one static string
         * argument) is applied in C. */
        if (ruby_require_shape(cx->p->arena, r->imeth, r->ial, cx->in->source, &dspec))
            r->spec = dspec;
    }
}

/* (SPRINT-26) the Rust mod-tree channel (SPRINT-15): a bodyless
 * mod_item records `mod <name>` UNLESS a #[path = ...] attribute moved
 * the file (the conventional probe would fabricate a WRONG edge). The
 * record pushes NO bind: declaring a module is not using any of its
 * items (docs/LANGUAGES.md Rust section 5, channel 1). */
static int ts_import_rust_mod(struct ts_parse_ctx *cx, struct ts_import_rec *r) {
    TSNode mname = match_capture(cx->e->q_imports, r->m, "imodname");
    if (!ts_node_is_null(mname) && !rust_mod_is_path_attributed(r->imod, cx->in->source)) {
        char *mn = node_text(cx->p->arena, mname, cx->in->source);
        if (mn && mn[0] != '\0') {
            char *mspec = oc_arena_sprintf(cx->p->arena, "mod %s", mn);
            if (!mspec) {
                oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording mod declaration");
                return TS_IMP_FAIL;
            }
            if (cx->out->imports && !oc_imports_push(cx->out->imports, cx->p->arena, cx->in->path,
                                                     mspec, cx->e->family)) {
                oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording imports");
                return TS_IMP_FAIL;
            }
        }
    }
    return TS_IMP_DONE; /* the mod channel is complete for this match */
}

/* (SPRINT-26) the Rust use-tree channel (SPRINT-15): the C side
 * expands the argument use-tree into leaf specifiers (heads, groups,
 * aliases, globs), one import + one bind per leaf
 * (docs/LANGUAGES.md Rust section 5, channel 2). */
static int ts_import_rust_use(struct ts_parse_ctx *cx, struct ts_import_rec *r) {
    TSNode arg = ts_node_child_by_field_name(r->ist, "argument", 8);
    if (ts_node_is_null(arg))
        return TS_IMP_DONE; /* the use channel is complete for this match */
    int oom = 0;
    rust_use_ctx uctx = {cx->p->arena,   cx->in->source, cx->in->path, cx->out->imports,
                         cx->out->binds, cx->e->family,  &oom,         cx->st};
    if (!rust_use_expand(&uctx, arg, "", 0)) {
        /* OOM and depth-budget failures both abort the parse loudly;
         * the status already carries the depth message in the non-OOM
         * case. */
        if (oom)
            oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording use-tree records");
        return oom ? TS_IMP_FAIL : TS_IMP_STCODE;
    }
    return TS_IMP_DONE; /* the use channel is complete for this match */
}

/* (SPRINT-26) the @isrc arm of the spec chain: a static import/export
 * payload, or require()/import() when the callee matches. */
static int ts_import_spec_string(struct ts_parse_ctx *cx, struct ts_import_rec *r) {
    if (ts_node_is_null(r->ical))
        r->spec = string_payload(cx->p->arena, r->isrc, cx->in->source); /* static import/export */
    else {
        char *callee = node_text(cx->p->arena, r->ical, cx->in->source);
        if (callee && (strcmp(callee, "require") == 0 || strcmp(callee, "import") == 0))
            r->spec = string_payload(cx->p->arena, r->isrc, cx->in->source);
    }
    return TS_IMP_NEXT;
}

/* (SPRINT-26) the @ist arm of the spec chain, dispatched per family.
 * The Scala/PHP/C arms below are COMPLETE channels (the match is
 * finished, the pre-split `continue` paths); the remaining families
 * fall through to the generic record push via ts_import_decl_shape.
 * NOTE (pre-split ordering): the declaration arms must precede the JS
 * @ist bind arm -- the capture name is shared, and the JS clause walk
 * pushes nothing for these declarations.
 *   - Scala (SPRINT-24): scala_import_expand pushes ONE import + one
 *     bind per leaf (the Rust use-tree / PHP use-declaration precedent;
 *     the selector group expands to one record per selector).
 *     docs/LANGUAGES.md Scala section 5.
 *   - PHP (SPRINT-19): docs/LANGUAGES.md PHP section 5.
 *   - C (SPRINT-20) / C++ (SPRINT-21): docs/LANGUAGES.md C++ section 5. */
static int ts_import_spec_decl(struct ts_parse_ctx *cx, struct ts_import_rec *r) {
    struct oc_lang_entry *e = cx->e;
    if (e->family == OC_LANG_SCALA) {
        int oom = 0;
        scala_import_expand(cx->p->arena, r->ist, cx->in->source, cx->in->path, cx->out->imports,
                            cx->out->binds, e->family, &oom);
        if (oom) {
            oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording import records");
            return TS_IMP_FAIL;
        }
        return TS_IMP_DONE;
    }
    if (e->family == OC_LANG_PHP)
        return ts_import_php(cx, r);
    if (e->family == OC_LANG_C || e->family == OC_LANG_CPP)
        return ts_import_c_include(cx, r);
    ts_import_decl_shape(cx, r);
    return TS_IMP_NEXT;
}

/* (SPRINT-26) the spec-resolution else-if chain over the captures
 * (isrc / iname / imod / per-language ist), preserving the pre-split
 * arm order; arms that did not finish the match fall through. */
static int ts_import_spec_chain(struct ts_parse_ctx *cx, struct ts_import_rec *r) {
    if (!ts_node_is_null(r->isrc))
        return ts_import_spec_string(cx, r);
    if (!ts_node_is_null(r->iname)) {
        r->spec = node_text(cx->p->arena, r->iname, cx->in->source);
        return TS_IMP_NEXT;
    }
    if (!ts_node_is_null(r->imod)) {
        r->spec = node_text(cx->p->arena, r->imod, cx->in->source);
        return TS_IMP_NEXT;
    }
    if (!ts_node_is_null(r->ist))
        return ts_import_spec_decl(cx, r);
    return TS_IMP_NEXT;
}

/* (SPRINT-26) spec resolution for one match: the capture chain first,
 * then the two Rust channels (SPRINT-15) that only run when the chain
 * fell through -- the mod-tree channel and the use-tree channel. */
static int ts_import_spec(struct ts_parse_ctx *cx, struct ts_import_rec *r) {
    int state = ts_import_spec_chain(cx, r);
    if (state != TS_IMP_NEXT)
        return state;
    if (!ts_node_is_null(r->imod) && cx->e->family == OC_LANG_RUST)
        return ts_import_rust_mod(cx, r);
    if (!ts_node_is_null(r->ist) && cx->e->family == OC_LANG_RUST)
        return ts_import_rust_use(cx, r);
    return TS_IMP_NEXT;
}

/* (SPRINT-26) the shared bind_fail epilogue for the module-surface
 * binding pass. */
static oc_code ts_bind_fail(struct ts_parse_ctx *cx) {
    oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording import bindings");
    return OC_ERR_ALLOC;
}

/* (SPRINT-26) JS named_imports children: one bind per import spec
 * name. An unreadable name FAILS the whole binding pass (the pre-split
 * `!n2 || !push` discipline -- never a guessed bind). */
static oc_code ts_import_binds_named(struct ts_parse_ctx *cx, struct ts_import_rec *r, TSNode b) {
    uint32_t q = ts_node_child_count(b);
    for (uint32_t q2 = 0; q2 < q; q2++) {
        TSNode sp = ts_node_child(b, q2);
        if (!ts_node_is_named(sp))
            continue;
        TSNode nm = ts_node_child_by_field_name(sp, "name", 4);
        if (ts_node_is_null(nm))
            continue;
        char *n2 = node_text(cx->p->arena, nm, cx->in->source);
        if (!n2 || !oc_surface_bind_push(cx->out->binds, cx->p->arena, cx->in->path, r->spec, n2,
                                         cx->e->family))
            return ts_bind_fail(cx);
    }
    return OC_OK;
}

/* (SPRINT-26) JS import_clause children: default / namespace / named
 * binds; a clause with no recognizable child is the side-effect import
 * (fail-open wildcard). */
static oc_code ts_import_binds_clause(struct ts_parse_ctx *cx, struct ts_import_rec *r, TSNode c) {
    uint32_t k = ts_node_child_count(c);
    int any = 0;
    for (uint32_t j = 0; j < k; j++) {
        TSNode b = ts_node_child(c, j);
        if (!ts_node_is_named(b))
            continue;
        const char *bt = ts_node_type(b);
        if (strcmp(bt, "identifier") == 0) {
            any = 1;
            if (!oc_surface_bind_push(cx->out->binds, cx->p->arena, cx->in->path, r->spec,
                                      "default", cx->e->family))
                return ts_bind_fail(cx);
        } else if (strcmp(bt, "namespace_import") == 0) {
            any = 1;
            if (!oc_surface_bind_push(cx->out->binds, cx->p->arena, cx->in->path, r->spec, NULL,
                                      cx->e->family))
                return ts_bind_fail(cx);
        } else if (strcmp(bt, "named_imports") == 0) {
            any = 1;
            oc_code rc = ts_import_binds_named(cx, r, b);
            if (rc != OC_OK)
                return rc;
        }
    }
    if (!any && !oc_surface_bind_push(cx->out->binds, cx->p->arena, cx->in->path, r->spec, NULL,
                                      cx->e->family))
        return ts_bind_fail(cx); /* side-effect import: fail-open wildcard */
    return OC_OK;
}

/* (SPRINT-26) JS import statement binds: default / named / namespace
 * via the import_clause walk. */
static oc_code ts_import_binds_js(struct ts_parse_ctx *cx, struct ts_import_rec *r) {
    uint32_t nc = ts_node_child_count(r->ist);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(r->ist, i);
        if (!ts_node_is_named(c))
            continue;
        if (strcmp(ts_node_type(c), "import_clause") != 0)
            continue;
        oc_code rc = ts_import_binds_clause(cx, r, c);
        if (rc != OC_OK)
            return rc;
    }
    return OC_OK;
}

/* (SPRINT-26) JS re-export binds: `export {a, b as c} from './y'` or
 * `export * from './y'` -- marks SOURCE file usage; the bare form is
 * the fail-open wildcard. */
static oc_code ts_import_binds_reexport(struct ts_parse_ctx *cx, struct ts_import_rec *r) {
    uint32_t nc = ts_node_child_count(r->est);
    int any = 0;
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(r->est, i);
        if (!ts_node_is_named(c) || strcmp(ts_node_type(c), KIND_EXPORT_CLAUSE) != 0)
            continue;
        uint32_t k = ts_node_child_count(c);
        for (uint32_t j = 0; j < k; j++) {
            TSNode sp = ts_node_child(c, j);
            if (!ts_node_is_named(sp))
                continue;
            TSNode nm = ts_node_child_by_field_name(sp, "name", 4);
            if (ts_node_is_null(nm))
                continue;
            char *n2 = node_text(cx->p->arena, nm, cx->in->source);
            if (!n2)
                continue;
            any = 1;
            if (!oc_surface_bind_push(cx->out->binds, cx->p->arena, cx->in->path, r->spec, n2,
                                      cx->e->family))
                return ts_bind_fail(cx);
        }
    }
    if (!any && !oc_surface_bind_push(cx->out->binds, cx->p->arena, cx->in->path, r->spec, NULL,
                                      cx->e->family))
        return ts_bind_fail(cx); /* export * from: wildcard */
    return OC_OK;
}

/* (SPRINT-26) Python from-import name push; *any tracks whether at
 * least one name was recognized (for the fail-open wildcard tail). */
static oc_code ts_pyfrom_push_ident(struct ts_parse_ctx *cx, struct ts_import_rec *r, TSNode nm,
                                    int *any) {
    char *n2 = node_text(cx->p->arena, nm, cx->in->source);
    if (!n2)
        return OC_OK;
    *any = 1;
    if (!oc_surface_bind_push(cx->out->binds, cx->p->arena, cx->in->path, r->spec, n2,
                              cx->e->family))
        return ts_bind_fail(cx);
    return OC_OK;
}

/* (SPRINT-26) Python from-import binds: names are the non-module
 * children (dotted, aliased, wildcard); a form with no recognized name
 * falls open to the wildcard. */
static oc_code ts_import_binds_pyfrom(struct ts_parse_ctx *cx, struct ts_import_rec *r) {
    TSNode modnode = ts_node_child_by_field_name(r->ifs, "module_name", 11);
    uint32_t nc = ts_node_child_count(r->ifs);
    int any = 0;
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(r->ifs, i);
        if (!ts_node_is_named(c))
            continue;
        const char *t = ts_node_type(c);
        if (strcmp(t, "dotted_name") == 0) {
            if (!ts_node_is_null(modnode) && ts_node_eq(c, modnode))
                continue; /* the module itself, not a name */
            oc_code rc = ts_pyfrom_push_ident(cx, r, c, &any);
            if (rc != OC_OK)
                return rc;
        } else if (strcmp(t, "aliased_import") == 0) {
            TSNode nm = ts_node_child_by_field_name(c, "name", 4);
            if (ts_node_is_null(nm))
                continue;
            oc_code rc = ts_pyfrom_push_ident(cx, r, nm, &any);
            if (rc != OC_OK)
                return rc;
        } else if (strcmp(t, "wildcard_import") == 0) {
            any = 1;
            if (!oc_surface_bind_push(cx->out->binds, cx->p->arena, cx->in->path, r->spec, NULL,
                                      cx->e->family))
                return ts_bind_fail(cx);
        }
    }
    if (!any && !oc_surface_bind_push(cx->out->binds, cx->p->arena, cx->in->path, r->spec, NULL,
                                      cx->e->family))
        return ts_bind_fail(cx); /* `from . import pkg` or bare: fail-open */
    return OC_OK;
}

/* (SPRINT-26) Go (SPRINT-26) import binds: the binding is the alias
 * when aliased, NULL otherwise (plain, blank `_`, dot `.`). Marking
 * stays package-wide fail-open by contract; the alias is surface data,
 * never a narrowing predicate (docs/LANGUAGES.md §Go.5). */
static oc_code ts_import_binds_go(struct ts_parse_ctx *cx, struct ts_import_rec *r) {
    TSNode nm = ts_node_child_by_field_name(r->ispec, "name", 4);
    char *bname = NULL;
    if (!ts_node_is_null(nm) && strcmp(ts_node_type(nm), "package_identifier") == 0)
        bname = node_text(cx->p->arena, nm, cx->in->source);
    if (!oc_surface_bind_push(cx->out->binds, cx->p->arena, cx->in->path, r->spec, bname,
                              cx->e->family))
        return ts_bind_fail(cx);
    return OC_OK;
}

/* (SPRINT-26) binds for the per-language @ist declaration arms. Every
 * family-specific bind decision is summarized in ts_import_decl_shape;
 * the push here is family-generic (the pre-split repeated push blocks,
 * one shared call now):
 *   - C# (SPRINT-13): the STATIC form binds the type simple name; the
 *     rest bind NULL (fail-open; docs/LANGUAGES.md C# section 5/6).
 *   - Java (SPRINT-12): the class simple name (single-type and static;
 *     package wildcards bind NULL, docs/LANGUAGES.md Java section).
 *   - Kotlin (SPRINT-22): the ORIGINAL last segment for the
 *     two-segment single shape; wildcard / ambiguous member bind NULL.
 *   - Swift (SPRINT-23): the kind-scoped member claim binds the LAST
 *     segment; whole-module / submodule bind NULL.
 *   - Ruby (SPRINT-16): a require is a WHOLE-FILE claim -- bind NULL.
 *   - JS (no family match): the import_clause walk. */
static oc_code ts_import_binds_decl(struct ts_parse_ctx *cx, struct ts_import_rec *r) {
    struct oc_lang_entry *e = cx->e;
    const char *bind = NULL;
    if (e->family == OC_LANG_CSHARP)
        bind = r->csharp_bind;
    else if (e->family == OC_LANG_JAVA)
        bind = r->java_bind;
    else if (e->family == OC_LANG_KOTLIN || e->family == OC_LANG_SWIFT)
        bind = r->kt_bind;
    else if (e->family == OC_LANG_RUBY)
        bind = NULL;
    else
        return ts_import_binds_js(cx, r);
    if (!oc_surface_bind_push(cx->out->binds, cx->p->arena, cx->in->path, r->spec, bind, e->family))
        return ts_bind_fail(cx);
    return OC_OK;
}

/* (SPRINT-26) the named-binding pass for one import record, dispatched
 * on the same capture priority as the pre-split chain (ist / est / ifs
 * / ical / Go ispec). */
static oc_code ts_import_binds(struct ts_parse_ctx *cx, struct ts_import_rec *r) {
    if (!ts_node_is_null(r->ist))
        return ts_import_binds_decl(cx, r);
    if (!ts_node_is_null(r->est))
        return ts_import_binds_reexport(cx, r);
    if (!ts_node_is_null(r->ifs))
        return ts_import_binds_pyfrom(cx, r);
    if (!ts_node_is_null(r->ical)) {
        /* require()/dynamic import(): names unknown at parse time --
         * fail-open wildcard. */
        if (!oc_surface_bind_push(cx->out->binds, cx->p->arena, cx->in->path, r->spec, NULL,
                                  cx->e->family))
            return ts_bind_fail(cx);
        return OC_OK;
    }
    if (!ts_node_is_null(r->ispec) && cx->e->family == OC_LANG_GO)
        return ts_import_binds_go(cx, r);
    return OC_OK;
}

/* (SPRINT-26) one q_imports match: spec resolution (per-language
 * channels), then the generic record push + named bindings for the
 * module surface (OC005/OC006 usage marking). Raw records are resolved
 * into edges after ALL files are parsed (imports.c), so edges only
 * point at files inside this analysis. */
static oc_code ts_import_match(struct ts_parse_ctx *cx, TSQueryMatch *m) {
    struct ts_import_rec r;
    ts_import_captures(cx, m, &r);
    int state = ts_import_spec(cx, &r);
    if (state == TS_IMP_FAIL)
        return OC_ERR_ALLOC; /* status already set by the channel helper */
    if (state == TS_IMP_STCODE)
        return cx->st->code; /* Rust depth-budget: status already carries the message */
    if (state == TS_IMP_DONE)
        return OC_OK;
    if (!r.spec || r.spec[0] == '\0')
        return OC_OK;
    if (cx->out->imports &&
        !oc_imports_push(cx->out->imports, cx->p->arena, cx->in->path, r.spec, cx->e->family)) {
        oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording imports");
        return OC_ERR_ALLOC;
    }
    /* ---- named bindings for the module surface ---- */
    if (cx->out->binds)
        return ts_import_binds(cx, &r);
    return OC_OK;
}

/* (SPRINT-26) IMPORTS phase driver: raw import records resolved per
 * language + named BINDINGS for the module surface. */
static oc_code ts_scan_imports(struct ts_parse_ctx *cx) {
    if (!(cx->out && (cx->out->imports || cx->out->binds)))
        return OC_OK;
    TSQueryCursor *icur = ts_query_cursor_new();
    ts_query_cursor_exec(icur, cx->e->q_imports, cx->root);
    TSQueryMatch m;
    oc_code rc = OC_OK;
    while (rc == OC_OK && ts_query_cursor_next_match(icur, &m))
        rc = ts_import_match(cx, &m);
    ts_query_cursor_delete(icur);
    return rc;
}

/* (SPRINT-26) the sticky export-fail epilogue: converts the flag to the
 * alloc failure with the generic exports message. */
static oc_code ts_surface_check_fail(struct ts_parse_ctx *cx, int export_fail) {
    if (!export_fail)
        return OC_OK;
    oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording exports");
    return OC_ERR_ALLOC;
}

/* (SPRINT-26) the export_clause child of a JS export_statement (the
 * `export {a, b as c}` shape), or a null node. */
static TSNode ts_export_clause(TSNode es) {
    TSNode clause = null_tsnode();
    uint32_t nc = ts_node_child_count(es);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(es, i);
        if (ts_node_is_named(c) && strcmp(ts_node_type(c), KIND_EXPORT_CLAUSE) == 0) {
            clause = c;
            break;
        }
    }
    return clause;
}

/* (SPRINT-26) the export_clause arm: one export per specifier (the
 * alias is the public name when present), and a re-export marks the
 * SOURCE file's export used via a bind record. */
static int ts_surface_js_clause(struct ts_parse_ctx *cx, TSNode clause, size_t line, TSNode src) {
    int export_fail = 0;
    uint32_t k = ts_node_child_count(clause);
    for (uint32_t j = 0; j < k && !export_fail; j++) {
        TSNode sp = ts_node_child(clause, j);
        if (!ts_node_is_named(sp))
            continue;
        TSNode nm = ts_node_child_by_field_name(sp, "name", 4);
        if (ts_node_is_null(nm))
            continue;
        char *local = node_text(cx->p->arena, nm, cx->in->source);
        if (!local)
            continue;
        TSNode alias = ts_node_child_by_field_name(sp, "alias", 5);
        char *pub = ts_node_is_null(alias) ? local : node_text(cx->p->arena, alias, cx->in->source);
        if (!pub)
            continue;
        if (!oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, pub, line, 0))
            export_fail = 1;
        if (!ts_node_is_null(src)) {
            /* re-export marks the SOURCE file's export used */
            char *yspec = string_payload(cx->p->arena, src, cx->in->source);
            if (yspec && cx->out->binds &&
                !oc_surface_bind_push(cx->out->binds, cx->p->arena, cx->in->path, yspec, local,
                                      cx->e->family))
                export_fail = 1;
        }
    }
    return export_fail;
}

/* (SPRINT-26) the declarator walk of a lexical/variable declaration
 * child of `export <declaration>`: every `name`-field declarator is
 * surface. A failed push sets the flag but never stops the walk (the
 * pre-split loop kept recording the remaining declarators). */
static int ts_surface_js_declarators(struct ts_parse_ctx *cx, TSNode decl, size_t line, int *any) {
    int export_fail = 0;
    uint32_t q = ts_node_child_count(decl);
    for (uint32_t q2 = 0; q2 < q; q2++) {
        TSNode d2 = ts_node_child(decl, q2);
        if (!ts_node_is_named(d2))
            continue;
        TSNode nm = ts_node_child_by_field_name(d2, "name", 4);
        if (ts_node_is_null(nm))
            continue;
        char *n2 = node_text(cx->p->arena, nm, cx->in->source);
        if (!n2)
            continue;
        *any = 1;
        if (!oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, n2, line, 0))
            export_fail = 1;
    }
    return export_fail;
}

/* (SPRINT-26) the `export <declaration>` arm: every declared name is
 * surface; an anonymous default or opaque export keeps honest with the
 * pseudo-name only when default-marked. */
static int ts_surface_js_decl(struct ts_parse_ctx *cx, TSNode es, size_t line, int is_default,
                              TSNode src) {
    int export_fail = 0;
    int any = 0;
    uint32_t k = ts_node_child_count(es);
    for (uint32_t j = 0; j < k && !export_fail; j++) {
        TSNode c = ts_node_child(es, j);
        if (!ts_node_is_named(c))
            continue;
        const char *t = ts_node_type(c);
        if (strcmp(t, KIND_EXPORT_CLAUSE) == 0)
            continue;
        /* declaration/value child: pull its declared names */
        TSNode direct = ts_node_child_by_field_name(c, "name", 4);
        if (!ts_node_is_null(direct)) {
            char *n2 = node_text(cx->p->arena, direct, cx->in->source);
            if (n2) {
                any = 1;
                if (!oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, n2, line,
                                            0))
                    export_fail = 1;
            }
            continue;
        }
        /* lexical/variable declaration: all declarators */
        if (ts_surface_js_declarators(cx, c, line, &any))
            export_fail = 1;
    }
    if (!export_fail && !any && ts_node_is_null(src)) {
        if (is_default && !oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path,
                                                  "default", line, 0))
            export_fail = 1;
    }
    return export_fail;
}

/* (SPRINT-26) the JS ESM channel: every export_statement match, arms in
 * the pre-split order (clause, default, declaration). */
static oc_code ts_surface_js_esm(struct ts_parse_ctx *cx, int *export_fail) {
    TSQueryCursor *xcur = ts_query_cursor_new();
    ts_query_cursor_exec(xcur, cx->e->q_exports, cx->root);
    TSQueryMatch m;
    while (ts_query_cursor_next_match(xcur, &m) && !*export_fail) {
        TSNode es = match_capture(cx->e->q_exports, &m, "es");
        if (ts_node_is_null(es))
            continue;
        size_t line = (size_t)ts_node_start_point(es).row + 1;
        int is_default = node_has_anon_child_text(es, cx->in->source, "default");
        TSNode src = ts_node_child_by_field_name(es, "source", 6);
        TSNode clause = ts_export_clause(es);
        if (!ts_node_is_null(clause)) {
            /* export {a, b as c} [from './y'] */
            if (ts_surface_js_clause(cx, clause, line, src))
                *export_fail = 1;
        } else if (is_default) {
            if (!oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, "default",
                                        line, 0))
                *export_fail = 1;
        } else if (ts_surface_js_decl(cx, es, line, is_default, src)) {
            /* export <declaration>: every declared name is surface. */
            *export_fail = 1;
        }
    }
    ts_query_cursor_delete(xcur);
    return OC_OK;
}

/* (SPRINT-26) the CommonJS whole-module RHS shape decision: an object
 * literal records its keys (an honestly EMPTY literal is final; a
 * spread-only literal is an unknowable wholesale change), an
 * Object.assign merge records its keys; anything else is unhandled
 * (opaque wholesale reassignment). Returns 0 ok, 1 push failure. */
static int ts_surface_cjs_rhs(struct ts_parse_ctx *cx, TSNode cjsrhs, size_t line, char ***seen,
                              size_t *n_seen, size_t *cap_seen, int *seen_oom, int *handled) {
    cjs_export cxs = {cx->p->arena, cx->in->source, cx->in->path, line,    cx->out->exports,
                      seen,         n_seen,         cap_seen,     seen_oom};
    if (strcmp(ts_node_type(cjsrhs), "object") == 0) {
        int np = 0, opq = 0;
        if (!cjs_push_object_keys(&cxs, cjsrhs, &np, &opq))
            return 1;
        *handled = (np > 0 || !opq);
        return 0;
    }
    if (strcmp(ts_node_type(cjsrhs), KIND_CALL_EXPRESSION) == 0) {
        int rr = cjs_push_object_assign(&cxs, cjsrhs, 0);
        if (rr == 0)
            return 1;
        *handled = (rr == 1); /* -1: not Object.assign at all */
    }
    return 0;
}

/* (SPRINT-26) one `module.exports...` / `exports.x = ...` match: the
 * member form records the member name, the whole-module form defers to
 * the RHS shape or records the "default" pseudo-name. Returns 1 when
 * the caller must stop the channel loop (push failure or seen-oom). */
static int ts_surface_cjs_assign(struct ts_parse_ctx *cx, TSQueryMatch *m, TSNode cjasg,
                                 char ***seen, size_t *n_seen, size_t *cap_seen, int *seen_oom) {
    TSNode cjsleft = match_capture(cx->e->q_exports_cjs, m, "cjsleft");
    TSNode cjsrhs = match_capture(cx->e->q_exports_cjs, m, "cjsrhs");
    if (ts_node_is_null(cjsleft) || ts_node_is_null(cjsrhs))
        return 0;
    size_t line = (size_t)ts_node_start_point(cjasg).row + 1;
    char *lname = NULL;
    cjs_target_kind kind = cjs_classify_left(cjsleft, cx->in->source, &lname, cx->p->arena);
    if (kind == CJS_TARGET_NONE)
        return 0; /* foreign member chain: not an export */
    if (kind == CJS_TARGET_MEMBER && lname) {
        if (!cjs_seen_push(seen, n_seen, cap_seen, lname)) {
            *seen_oom = 1;
            return 1;
        }
        if (!oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, lname, line, 0))
            return 1;
        return 0;
    }
    /* whole-module form: the RHS shape decides what is honestly
     * recordable */
    int handled = 0;
    if (ts_surface_cjs_rhs(cx, cjsrhs, line, seen, n_seen, cap_seen, seen_oom, &handled))
        return 1;
    if (!handled) {
        /* opaque wholesale reassignment (identifier, function, class,
         * require(...), non-assign call, spread-only literal): the
         * module surface is the module object itself */
        if (!cjs_seen_push(seen, n_seen, cap_seen, "default")) {
            *seen_oom = 1;
            return 1;
        }
        if (!oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, "default", line,
                                    0))
            return 1;
    }
    return 0;
}

/* (SPRINT-26) one q_exports_cjs match: the cjasg assignment channel or
 * the bare Object.assign(exports, ...) call channel. Returns 1 when the
 * caller must stop the channel loop. */
static int ts_surface_cjs_match(struct ts_parse_ctx *cx, TSQueryMatch *m, char ***seen,
                                size_t *n_seen, size_t *cap_seen, int *seen_oom) {
    TSNode cjasg = match_capture(cx->e->q_exports_cjs, m, "cjasg");
    if (!ts_node_is_null(cjasg))
        return ts_surface_cjs_assign(cx, m, cjasg, seen, n_seen, cap_seen, seen_oom);
    TSNode oacall = match_capture(cx->e->q_exports_cjs, m, "oacall");
    if (!ts_node_is_null(oacall)) {
        size_t line = (size_t)ts_node_start_point(oacall).row + 1;
        cjs_export cxs = {cx->p->arena, cx->in->source, cx->in->path, line,    cx->out->exports,
                          seen,         n_seen,         cap_seen,     seen_oom};
        if (!cjs_push_object_assign(&cxs, oacall, 1))
            return 1;
    }
    return 0;
}

/* (SPRINT-26) the CommonJS channel (BUGFIX N-3): module.exports /
 * exports assignments and Object.assign export merges, on a second
 * cursor pass AFTER the ESM pass so the two channels never interleave.
 * The ESM pass only sees export_statement nodes, so without this
 * channel every CommonJS module exported NOTHING (the v25.0.0 -> HEAD
 * lib/ compat gate reported SAFE while functions were disappearing
 * from lib/). Recorded names: object-literal keys (quoted keys
 * unquoted), the member name of `exports.x = ...` /
 * `module.exports.x = ...`, the keys of Object.assign export merges,
 * and the pseudo-name "default" for an opaque wholesale reassignment.
 * Never guessed: computed keys, spreads, nested member chains and
 * opaque RHS shapes are recorded as NOTHING. */
static oc_code ts_surface_js_cjs(struct ts_parse_ctx *cx, int *export_fail) {
    if (*export_fail || !cx->e->q_exports_cjs)
        return OC_OK;
    TSQueryCursor *ccur = ts_query_cursor_new();
    if (!ccur) {
        oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory creating query cursor");
        return OC_ERR_ALLOC;
    }
    ts_query_cursor_exec(ccur, cx->e->q_exports_cjs, cx->root);
    char **seen = NULL; /* per-file CJS dedup (arena-owned names) */
    size_t n_seen = 0, cap_seen = 0;
    int seen_oom = 0;
    TSQueryMatch m;
    while (ts_query_cursor_next_match(ccur, &m) && !*export_fail) {
        if (ts_surface_cjs_match(cx, &m, &seen, &n_seen, &cap_seen, &seen_oom))
            *export_fail = 1;
    }
    ts_query_cursor_delete(ccur);
    free(seen);
    if (*export_fail || seen_oom) {
        oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory recording CommonJS exports");
        return OC_ERR_ALLOC;
    }
    return OC_OK;
}

/* (SPRINT-26) the JS surface family: the ESM channel first, then the
 * CommonJS channel (BUGFIX N-3) on a second cursor pass AFTER the ESM
 * pass so the two channels never interleave. */
static oc_code ts_surface_js(struct ts_parse_ctx *cx) {
    int export_fail = 0;
    oc_code rc = ts_surface_js_esm(cx, &export_fail);
    if (rc != OC_OK)
        return rc;
    return ts_surface_js_cjs(cx, &export_fail);
}

/* (SPRINT-26) Go surface: package-level declarations with an exported
 * (upper-case first rune) name; the query constrains every capture to
 * direct source_file children, so no parent check here
 * (docs/LANGUAGES.md Go section 6). Usage marking cannot happen this
 * sprint (no import bindings until resolver v1-go), which is why OC005
 * is disabled at pack level. */
static oc_code ts_surface_go(struct ts_parse_ctx *cx) {
    static const char *const GO_EXPORT_CAPS[] = {"fname", "tname", "cname", "vname"};
    TSQueryCursor *xcur = ts_query_cursor_new();
    ts_query_cursor_exec(xcur, cx->e->q_exports, cx->root);
    TSQueryMatch m;
    int export_fail = 0;
    while (!export_fail && ts_query_cursor_next_match(xcur, &m)) {
        for (size_t ci = 0; ci < 4 && !export_fail; ci++) {
            TSNode nm = match_capture(cx->e->q_exports, &m, GO_EXPORT_CAPS[ci]);
            if (ts_node_is_null(nm))
                continue;
            char *name = node_text(cx->p->arena, nm, cx->in->source);
            if (!name || name[0] == '\0')
                continue;
            if (name[0] < 'A' || name[0] > 'Z')
                continue; /* unexported: not package surface */
            size_t line = (size_t)ts_node_start_point(nm).row + 1;
            if (!oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, name, line,
                                        0))
                export_fail = 1;
        }
    }
    ts_query_cursor_delete(xcur);
    return ts_surface_check_fail(cx, export_fail);
}

/* (SPRINT-26) the shared per-capture push of the simple surface
 * families (Go/Java/Rust/Ruby/PHP/C#): text the capture, skip silently
 * when unreadable, push the export. Returns 1 when the sticky
 * export-fail flag must be set. */
static int ts_surface_push_capture(struct ts_parse_ctx *cx, TSNode nm) {
    char *name = node_text(cx->p->arena, nm, cx->in->source);
    if (!name || name[0] == '\0')
        return 0;
    size_t line = (size_t)ts_node_start_point(nm).row + 1;
    return oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, name, line, 0) ? 0
                                                                                               : 1;
}

/* (SPRINT-26) the shared named-declaration push tail (Kotlin/Scala/
 * Swift): the export push plus the top-level-symbol parse hint (the
 * C# namespace-hint channel: the resolver keys the declared-fact
 * import matching on it). Returns 1 when the sticky export-fail flag
 * must be set. */
static int ts_surface_push_symbol(struct ts_parse_ctx *cx, TSNode id) {
    if (ts_node_is_null(id))
        return 0;
    char *name = node_text(cx->p->arena, id, cx->in->source);
    if (!name || name[0] == '\0')
        return 0;
    size_t line = (size_t)ts_node_start_point(id).row + 1;
    if (!oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, name, line, 0))
        return 1;
    if (cx->out->hints &&
        !oc_surface_hint_push_symbol(cx->out->hints, cx->p->arena, cx->in->path, name))
        return 1;
    return 0;
}

/* (SPRINT-26) Java surface: top-level type declarations (the query
 * constrains every capture to direct program children); the `public`
 * modifier decides exportedness (docs/LANGUAGES.md Java section).
 * Members are not module surface v1. */
static oc_code ts_surface_java(struct ts_parse_ctx *cx) {
    TSQueryCursor *xcur = ts_query_cursor_new();
    ts_query_cursor_exec(xcur, cx->e->q_exports, cx->root);
    TSQueryMatch m;
    int export_fail = 0;
    while (!export_fail && ts_query_cursor_next_match(xcur, &m)) {
        TSNode jmods = match_capture(cx->e->q_exports, &m, "jmods");
        TSNode tname = match_capture(cx->e->q_exports, &m, "tname");
        if (ts_node_is_null(jmods) || ts_node_is_null(tname))
            continue;
        if (!node_has_anon_child_text(jmods, cx->in->source, "public"))
            continue; /* package-private: not module surface */
        if (ts_surface_push_capture(cx, tname))
            export_fail = 1;
    }
    ts_query_cursor_delete(xcur);
    return ts_surface_check_fail(cx, export_fail);
}

/* (SPRINT-26) Rust surface (SPRINT-15): top-level source_file items
 * with PLAIN `pub` visibility (the modifier node's exact text decides:
 * pub(crate)/pub(super)/pub(in path) carry extra tokens and are NOT
 * module surface -- restricted visibility does not cross the crate
 * boundary, Rust's own rule). The query anchors every capture to
 * direct source_file children, so nested items never become
 * candidates. docs/LANGUAGES.md Rust section 6. */
static oc_code ts_surface_rust(struct ts_parse_ctx *cx) {
    TSQueryCursor *xcur = ts_query_cursor_new();
    ts_query_cursor_exec(xcur, cx->e->q_exports, cx->root);
    TSQueryMatch m;
    int export_fail = 0;
    while (!export_fail && ts_query_cursor_next_match(xcur, &m)) {
        TSNode rvis = match_capture(cx->e->q_exports, &m, "rvis");
        TSNode rname = match_capture(cx->e->q_exports, &m, "rname");
        if (ts_node_is_null(rvis) || ts_node_is_null(rname))
            continue;
        char *vis = node_text(cx->p->arena, rvis, cx->in->source);
        if (!vis || strcmp(vis, "pub") != 0)
            continue; /* restricted visibility: not module surface */
        if (ts_surface_push_capture(cx, rname))
            export_fail = 1;
    }
    ts_query_cursor_delete(xcur);
    return ts_surface_check_fail(cx, export_fail);
}

/* (SPRINT-26) Ruby (SPRINT-16) and PHP (SPRINT-19) surface: top-level
 * named declarations AS WRITTEN (Ruby class/module/constant
 * assignments; PHP class/interface/trait/enum, functions, enum cases
 * and const_element names). Ruby has no file-scope visibility
 * modifier and PHP namespace members are all public surface (NO
 * exportedness filter in either). The queries anchor every capture to
 * a direct `program` child (or a braced namespace's body), so nested
 * classes and members never become candidates.
 * docs/LANGUAGES.md Ruby/PHP section 6. */
static oc_code ts_surface_named_toplevel(struct ts_parse_ctx *cx) {
    TSQueryCursor *xcur = ts_query_cursor_new();
    ts_query_cursor_exec(xcur, cx->e->q_exports, cx->root);
    TSQueryMatch m;
    int export_fail = 0;
    while (!export_fail && ts_query_cursor_next_match(xcur, &m)) {
        TSNode cname = match_capture(cx->e->q_exports, &m, "cname");
        if (ts_node_is_null(cname))
            continue;
        if (ts_surface_push_capture(cx, cname))
            export_fail = 1;
    }
    ts_query_cursor_delete(xcur);
    return ts_surface_check_fail(cx, export_fail);
}

/* (SPRINT-26) C# surface (SPRINT-13): top-level type declarations; the
 * modifier set carrying `public` decides exportedness (individual
 * named `modifier` children -- verified). The top-level walk climbs
 * namespace (block or file-scoped) and preprocessor wrappers; type
 * nesting is not module surface. Every public top-level type of a file
 * is a candidate (C# has no one-public-type-per-file rule).
 * docs/LANGUAGES.md C# section 6. */
static oc_code ts_surface_csharp(struct ts_parse_ctx *cx) {
    TSQueryCursor *xcur = ts_query_cursor_new();
    ts_query_cursor_exec(xcur, cx->e->q_exports, cx->root);
    TSQueryMatch m;
    int export_fail = 0;
    while (!export_fail && ts_query_cursor_next_match(xcur, &m)) {
        TSNode tdecl = match_capture(cx->e->q_exports, &m, "tdecl");
        TSNode tname = match_capture(cx->e->q_exports, &m, "tname");
        if (ts_node_is_null(tdecl) || ts_node_is_null(tname))
            continue;
        if (!node_has_modifier_text(tdecl, cx->in->source, "public"))
            continue; /* internal/package-private: not module surface */
        if (!csharp_type_is_toplevel(tdecl))
            continue; /* nested in a type: not module surface */
        if (ts_surface_push_capture(cx, tname))
            export_fail = 1;
    }
    ts_query_cursor_delete(xcur);
    return ts_surface_check_fail(cx, export_fail);
}

/* (SPRINT-26) the shared C-family fdef/tdef arm: the internal-linkage
 * `static` filter, then the declarator-chain identifier is surface
 * (a prototype is a declaration capture, not a symbol). */
static int ts_surface_c_decl_ident(struct ts_parse_ctx *cx, TSNode cand) {
    if (c_has_static(cand, cx->in->source))
        return 0; /* internal linkage: not module surface */
    TSNode dn = ts_node_child_by_field_name(cand, "declarator", 10);
    TSNode id = ts_node_is_null(dn) ? dn : c_declarator_ident(dn);
    if (ts_node_is_null(id))
        return 0;
    char *name = node_text(cx->p->arena, id, cx->in->source);
    if (!name || name[0] == '\0')
        return 0;
    size_t line = (size_t)ts_node_start_point(id).row + 1;
    return oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, name, line, 0) ? 0
                                                                                               : 1;
}

/* (SPRINT-26) the shared C-family decl arm: the tag of a DEFINED
 * struct/union/enum in the type field, then EVERY declarator-field
 * child separately (`int a, b = 2, c[4];` is three names -- the probe
 * verified the multi-declarator shape). */
static int ts_surface_c_decl(struct ts_parse_ctx *cx, TSNode cand) {
    int export_fail = 0;
    if (c_has_static(cand, cx->in->source))
        return 0;
    /* the tag of a defined specifier in the type field */
    TSNode ty = ts_node_child_by_field_name(cand, "type", 4);
    if (c_specifier_defines_named(ty)) {
        TSNode tag = ts_node_child_by_field_name(ty, "name", 4);
        char *name = node_text(cx->p->arena, tag, cx->in->source);
        if (name && name[0] != '\0' &&
            !oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, name,
                                    (size_t)ts_node_start_point(tag).row + 1, 0))
            export_fail = 1;
    }
    /* every declarator separately (multi-declarator lines) */
    uint32_t dc = ts_node_child_count(cand);
    for (uint32_t di = 0; di < dc && !export_fail; di++) {
        TSNode d = ts_node_child(cand, di);
        if (!ts_node_is_named(d))
            continue;
        const char *fname = ts_node_field_name_for_child(cand, di);
        if (!fname || strcmp(fname, "declarator") != 0)
            continue;
        TSNode id = c_declarator_ident(d);
        if (ts_node_is_null(id))
            continue;
        char *name = node_text(cx->p->arena, id, cx->in->source);
        if (!name || name[0] == '\0')
            continue;
        size_t line = (size_t)ts_node_start_point(id).row + 1;
        if (!oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, name, line, 0))
            export_fail = 1;
    }
    return export_fail;
}

/* (SPRINT-26) the shared C-family spec arm: a direct
 * translation_unit tag definition (c_specifier_defines_named covers
 * class_specifier for the C++ family). */
static int ts_surface_c_spec(struct ts_parse_ctx *cx, TSNode cand) {
    if (!c_specifier_defines_named(cand))
        return 0;
    TSNode tag = ts_node_child_by_field_name(cand, "name", 4);
    char *name = node_text(cx->p->arena, tag, cx->in->source);
    if (!name || name[0] == '\0')
        return 0;
    size_t line = (size_t)ts_node_start_point(tag).row + 1;
    return oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, name, line, 0) ? 0
                                                                                               : 1;
}

/* (SPRINT-26) the shared C-family name-field arm: adef (`using X =
 * Y;` -- the alias name is the surface name, the typedef discipline;
 * the RHS type is not module surface) and pdef (an object-like or
 * function-like macro's name field) share the exact shape. */
static int ts_surface_c_name_field(struct ts_parse_ctx *cx, TSNode cand) {
    TSNode name_node = ts_node_child_by_field_name(cand, "name", 4);
    if (ts_node_is_null(name_node))
        return 0;
    char *name = node_text(cx->p->arena, name_node, cx->in->source);
    if (!name || name[0] == '\0')
        return 0;
    size_t line = (size_t)ts_node_start_point(name_node).row + 1;
    return oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, name, line, 0) ? 0
                                                                                               : 1;
}

/* (SPRINT-26) one C-family candidate: the toplevel climb first, then
 * the per-kind arm (the arms are shared verbatim between the C and C++
 * families). Returns 1 when the sticky export-fail flag must be set. */
static int ts_surface_c_push_kind(struct ts_parse_ctx *cx, TSNode cand, const char *kind) {
    if (!c_is_toplevel(cand))
        return 0;
    if (strcmp(kind, "fdef") == 0 || strcmp(kind, "tdef") == 0)
        return ts_surface_c_decl_ident(cx, cand);
    if (strcmp(kind, "decl") == 0)
        return ts_surface_c_decl(cx, cand);
    if (strcmp(kind, "spec") == 0)
        return ts_surface_c_spec(cx, cand);
    return ts_surface_c_name_field(cx, cand); /* adef / pdef */
}

/* (SPRINT-26) C-family candidate selection over the q_exports captures
 * (first non-null capture wins). The C++ family additionally carries
 * the cspec alias of the spec captures and the adef alias arm; the C
 * query has neither capture, so the lookups stay family-gated (never
 * guessed). Returns 0 when the match has no candidate. */
static int ts_surface_c_pick(struct ts_parse_ctx *cx, TSQueryMatch *m, TSNode *cand,
                             const char **kind) {
    TSNode fdef = match_capture(cx->e->q_exports, m, "fdef");
    TSNode decl = match_capture(cx->e->q_exports, m, "decl");
    TSNode tdef = match_capture(cx->e->q_exports, m, "tdef");
    TSNode sspec = match_capture(cx->e->q_exports, m, "sspec");
    TSNode uspec = match_capture(cx->e->q_exports, m, "uspec");
    TSNode espec = match_capture(cx->e->q_exports, m, "espec");
    TSNode cspec = null_tsnode();
    TSNode adef = null_tsnode();
    if (cx->e->family == OC_LANG_CPP) {
        cspec = match_capture(cx->e->q_exports, m, "cspec");
        adef = match_capture(cx->e->q_exports, m, "adef");
    }
    TSNode pdef = match_capture(cx->e->q_exports, m, "pdef");
    TSNode pfdef = match_capture(cx->e->q_exports, m, "pfdef");
    if (!ts_node_is_null(fdef)) {
        *cand = fdef;
        *kind = "fdef";
        return 1;
    }
    if (!ts_node_is_null(decl)) {
        *cand = decl;
        *kind = "decl";
        return 1;
    }
    if (!ts_node_is_null(tdef)) {
        *cand = tdef;
        *kind = "tdef";
        return 1;
    }
    if (!ts_node_is_null(sspec) || !ts_node_is_null(uspec) || !ts_node_is_null(espec) ||
        !ts_node_is_null(cspec)) {
        *cand = !ts_node_is_null(sspec)
                    ? sspec
                    : (!ts_node_is_null(uspec) ? uspec : (!ts_node_is_null(espec) ? espec : cspec));
        *kind = "spec";
        return 1;
    }
    if (!ts_node_is_null(adef)) {
        *cand = adef;
        *kind = "adef";
        return 1;
    }
    if (!ts_node_is_null(pdef)) {
        *cand = pdef;
        *kind = "pdef";
        return 1;
    }
    if (!ts_node_is_null(pfdef)) {
        *cand = pfdef;
        *kind = "pdef";
        return 1;
    }
    return 0;
}

/* (SPRINT-26) the C (SPRINT-20) / C++ (SPRINT-21) surface driver:
 * top-level declarations with the family's own internal-linkage
 * exportedness filter -- a `static` storage class specifier narrows to
 * the file, everything else (including `extern`) is external; C++
 * adds the anonymous-namespace rule via the extended climb (cpp
 * candidates inside an anonymous namespace are internal linkage and
 * never surface). The toplevel check (c_is_toplevel, extended
 * SPRINT-21) climbs preprocessor guards, `extern "C"` blocks (both
 * forms), NAMED namespace bodies and template_declaration wrappers;
 * class/field bodies are never top level. Per capture kind:
 *   - fdef: the declarator-chain identifier (a prototype is a
 *     declaration capture, not a symbol; inline methods are fdef
 *     captures but their climb FAILS inside the class body -- the
 *     class is the surface unit, the C# type-nesting precedent);
 *   - decl: the tag of a DEFINED struct/union/enum in the type field,
 *     then EVERY declarator-field child separately (`int a, b = 2,
 *     c[4];` is three names -- the probe verified the multi-declarator
 *     shape);
 *   - tdef: the declarator-chain name (type_identifier or deeper for
 *     function-pointer typedefs);
 *   - sspec/uspec/espec/cspec: direct-child tag definitions;
 *   - adef (C++ only): the alias_declaration's name field (`using X =
 *     Y;` -- C++'s typedef spelling);
 *   - pdef/pfdef: the macro's name field.
 * using_declaration/using_directive/namespace_alias are not captures
 * (never surface); enumerator constants are NOT surface v1 (the
 * documented boundary). docs/LANGUAGES.md C/C++ section 6. */
static oc_code ts_surface_c_family(struct ts_parse_ctx *cx) {
    TSQueryCursor *xcur = ts_query_cursor_new();
    ts_query_cursor_exec(xcur, cx->e->q_exports, cx->root);
    TSQueryMatch m;
    int export_fail = 0;
    while (!export_fail && ts_query_cursor_next_match(xcur, &m)) {
        TSNode cand;
        const char *kind;
        if (ts_surface_c_pick(cx, &m, &cand, &kind))
            export_fail |= ts_surface_c_push_kind(cx, cand, kind);
    }
    ts_query_cursor_delete(xcur);
    return ts_surface_check_fail(cx, export_fail);
}

/* (SPRINT-26) the Kotlin declaration's name: the first direct
 * simple_identifier / type_identifier child; the property shape keeps
 * it one level down (inside the variable_declaration). */
static TSNode ts_surface_kotlin_name(TSNode cand) {
    uint32_t nc = ts_node_child_count(cand);
    for (uint32_t i = 0; i < nc; i++) {
        TSNode c = ts_node_child(cand, i);
        if (!ts_node_is_named(c))
            continue;
        const char *t = ts_node_type(c);
        if (strcmp(t, KIND_SIMPLE_IDENTIFIER) == 0 || strcmp(t, KIND_TYPE_IDENTIFIER) == 0)
            return c;
        if (strcmp(t, "variable_declaration") == 0) {
            uint32_t vc = ts_node_child_count(c);
            for (uint32_t j = 0; j < vc; j++) {
                TSNode v = ts_node_child(c, j);
                if (ts_node_is_named(v) && (strcmp(ts_node_type(v), KIND_SIMPLE_IDENTIFIER) == 0 ||
                                            strcmp(ts_node_type(v), KIND_TYPE_IDENTIFIER) == 0))
                    return v;
            }
        }
    }
    return null_tsnode();
}

/* (SPRINT-26) one Kotlin export candidate: the DIRECT source_file
 * parent (Kotlin has no wrapper nodes -- no climb needed; class
 * members and nested declarations fail it -- the type-nesting
 * precedent), the `private` filter, then the push + the top-level
 * symbol parse hint (the C# namespace-hint channel: the resolver
 * v1-kotlin keys the declared-fact import matching on it,
 * docs/LANGUAGES.md Kotlin section 5/6). */
static int ts_surface_kotlin_push(struct ts_parse_ctx *cx, TSNode cand) {
    TSNode par = ts_node_parent(cand);
    if (ts_node_is_null(par) || strcmp(ts_node_type(par), "source_file") != 0)
        return 0; /* class members / nested declarations */
    if (kt_is_private(cand, cx->in->source))
        return 0; /* file-private: not module surface */
    return ts_surface_push_symbol(cx, ts_surface_kotlin_name(cand));
}

/* (SPRINT-26) Kotlin surface (SPRINT-22): the named top-level
 * declarations. Kotlin has NO internal-linkage filter beyond `private`
 * -- a private top-level declaration is file-visible only and never
 * surface (the C `static` rule's Kotlin spelling); public (the
 * default) and internal (module-visible) surface. Per capture kind:
 *   - fdef: the direct simple_identifier (a top-level function always
 *     has a body; extensions included -- the receiver lives inside the
 *     receiver type);
 *   - cdecl: the direct type_identifier (class, interface AND enum
 *     class are ALL class_declaration nodes in the pinned grammar --
 *     probed);
 *   - odecl: the direct type_identifier (named objects; the anonymous
 *     companion object carries no name and never matches);
 *   - pdecl: the variable_declaration's simple_identifier (the val/var
 *     member shape);
 *   - talias: the direct type_identifier.
 * Enum entries and class members are not module surface (the
 * type-nesting precedent). docs/LANGUAGES.md Kotlin section 6. */
static oc_code ts_surface_kotlin(struct ts_parse_ctx *cx) {
    TSQueryCursor *xcur = ts_query_cursor_new();
    ts_query_cursor_exec(xcur, cx->e->q_exports, cx->root);
    TSQueryMatch m;
    int export_fail = 0;
    while (!export_fail && ts_query_cursor_next_match(xcur, &m)) {
        TSNode fdef = match_capture(cx->e->q_exports, &m, "fdef");
        TSNode cdecl_ = match_capture(cx->e->q_exports, &m, "cdecl");
        TSNode odecl = match_capture(cx->e->q_exports, &m, "odecl");
        TSNode pdecl = match_capture(cx->e->q_exports, &m, "pdecl");
        TSNode talias = match_capture(cx->e->q_exports, &m, "talias");
        TSNode cand = null_tsnode();
        if (!ts_node_is_null(fdef))
            cand = fdef;
        else if (!ts_node_is_null(cdecl_))
            cand = cdecl_;
        else if (!ts_node_is_null(odecl))
            cand = odecl;
        else if (!ts_node_is_null(pdecl))
            cand = pdecl;
        else if (!ts_node_is_null(talias))
            cand = talias;
        else
            continue;
        if (ts_surface_kotlin_push(cx, cand))
            export_fail = 1;
    }
    ts_query_cursor_delete(xcur);
    return ts_surface_check_fail(cx, export_fail);
}

/* (SPRINT-26) the Scala declaration's name: the `name` field
 * identifier; the property shape keeps it in the `pattern` field (the
 * simple `val x` / `var x` shape; a tuple pattern like `val (a, b) =
 * ...` records NOTHING -- the honest simple-name shape, never
 * guessed). */
static TSNode ts_surface_scala_name(TSNode cand, TSNode pdecl) {
    if (!ts_node_is_null(pdecl)) {
        TSNode pat = ts_node_child_by_field_name(pdecl, "pattern", 7);
        if (!ts_node_is_null(pat) && strcmp(ts_node_type(pat), "identifier") == 0)
            return pat;
    }
    return ts_node_child_by_field_name(cand, "name", 4);
}

/* (SPRINT-26) one Scala export candidate: the DIRECT compilation_unit
 * parent (Scala has no wrapper node; class members and nested
 * declarations fail it -- the type-nesting precedent), the `private`
 * filter, then the push + the top-level symbol parse hint (the C#
 * namespace-hint channel: the resolver v1-scala keys the declared-fact
 * import matching on it, docs/LANGUAGES.md Scala section 5/6). */
static int ts_surface_scala_push(struct ts_parse_ctx *cx, TSNode cand, TSNode pdecl) {
    TSNode par = ts_node_parent(cand);
    if (ts_node_is_null(par) || strcmp(ts_node_type(par), KIND_COMPILATION_UNIT) != 0)
        return 0; /* class members / nested declarations */
    if (scala_is_private(cand, cx->in->source))
        return 0; /* package-private: not module surface v1 */
    return ts_surface_push_symbol(cx, ts_surface_scala_name(cand, pdecl));
}

/* (SPRINT-26) Scala surface (SPRINT-24): the named top-level
 * declarations. Scala has NO internal-linkage filter beyond `private`
 * -- a private top-level declaration is package-scoped and never
 * surface v1 (the C `static` rule's Kotlin spelling; the package-scope
 * nuance is the recorded boundary); public (the default) and protected
 * (package/superclass-visible, the Kotlin treatment of `internal`)
 * surface. Per capture kind (ALL name-field identifiers):
 *   - fdef (a top-level `def` always has a body), cdecl (class; the
 *     case/sealed/abstract spellings are anonymous modifier tokens on
 *     the SAME class_definition -- probed), odecl (named objects; the
 *     anonymous companion/case object carries no name field and never
 *     matches), tdef (trait), edef (Scala 3 enum), talias
 *     (`type X = ...`);
 *   - pdecl: the pattern-field identifier (the simple `val x`/`var x`
 *     shape).
 * given/extension definitions are NOT surface (unnamed by construction
 * or container nodes whose member defs are the surface -- the Swift
 * extension precedent). Enum cases and class members are not module
 * surface (the type-nesting precedent). docs/LANGUAGES.md Scala
 * section 6. */
static oc_code ts_surface_scala(struct ts_parse_ctx *cx) {
    TSQueryCursor *xcur = ts_query_cursor_new();
    ts_query_cursor_exec(xcur, cx->e->q_exports, cx->root);
    TSQueryMatch m;
    int export_fail = 0;
    while (!export_fail && ts_query_cursor_next_match(xcur, &m)) {
        TSNode fdef = match_capture(cx->e->q_exports, &m, "fdef");
        TSNode cdecl_ = match_capture(cx->e->q_exports, &m, "cdecl");
        TSNode odecl = match_capture(cx->e->q_exports, &m, "odecl");
        TSNode tdef = match_capture(cx->e->q_exports, &m, "tdef");
        TSNode edef = match_capture(cx->e->q_exports, &m, "edef");
        TSNode talias = match_capture(cx->e->q_exports, &m, "talias");
        TSNode pdecl = match_capture(cx->e->q_exports, &m, "pdecl");
        TSNode cand = null_tsnode();
        if (!ts_node_is_null(fdef))
            cand = fdef;
        else if (!ts_node_is_null(cdecl_))
            cand = cdecl_;
        else if (!ts_node_is_null(odecl))
            cand = odecl;
        else if (!ts_node_is_null(tdef))
            cand = tdef;
        else if (!ts_node_is_null(edef))
            cand = edef;
        else if (!ts_node_is_null(talias))
            cand = talias;
        else if (!ts_node_is_null(pdecl))
            cand = pdecl;
        else
            continue;
        if (ts_surface_scala_push(cx, cand, pdecl))
            export_fail = 1;
    }
    ts_query_cursor_delete(xcur);
    return ts_surface_check_fail(cx, export_fail);
}

/* (SPRINT-26) the Swift declaration's name: the `name`-field child
 * (the FIRST `name`-field match is the declaration's name -- the
 * return-type field reuses the label in the generated parser, a quirk
 * the probe caught and the first-match rule disarms); the property
 * shape keeps it in the pattern (both wrapper shapes probed). */
static TSNode ts_surface_swift_name(TSNode cand) {
    if (strcmp(ts_node_type(cand), KIND_PROPERTY_DECLARATION) == 0) {
        TSNode pat = ts_node_child_by_field_name(cand, "name", 4);
        return swift_pattern_ident(pat);
    }
    return ts_node_child_by_field_name(cand, "name", 4);
}

/* (SPRINT-26) one Swift export candidate: the DIRECT source_file
 * parent (Swift code files keep every declaration flat -- probed; type
 * members and nested declarations fail it -- the type-nesting
 * precedent), the `private`/`fileprivate` filter, then the push + the
 * top-level symbol parse hint (the C# namespace-hint channel: the
 * resolver v1-swift keys the declared-fact import matching on it,
 * docs/LANGUAGES.md Swift section 5/6). */
static int ts_surface_swift_push(struct ts_parse_ctx *cx, TSNode cand) {
    TSNode par = ts_node_parent(cand);
    if (ts_node_is_null(par) || strcmp(ts_node_type(par), "source_file") != 0)
        return 0; /* type members / nested declarations */
    if (swift_is_private(cand, cx->in->source))
        return 0; /* file-private: not module surface */
    return ts_surface_push_symbol(cx, ts_surface_swift_name(cand));
}

/* (SPRINT-26) Swift surface (SPRINT-23): the named top-level
 * declarations. Swift has NO internal-linkage filter below
 * `private`/`fileprivate` -- a private or fileprivate top-level
 * declaration is file-visible only and never surface (the C `static`
 * rule's Swift spelling); public/open and internal (the DEFAULT)
 * surface. Per capture kind:
 *   - fdef: the `name`-field simple_identifier (a top-level function
 *     always has a body; extensions included -- the receiver is the
 *     extension declaration, not part of the function);
 *   - cdecl: the `name`-field child (class, struct, enum, extension
 *     AND actor are ALL class_declaration nodes in the pinned grammar
 *     -- the anonymous declaration_kind token carries the keyword; the
 *     extension's name field is a user_type and its TEXT is the
 *     extended type name as written);
 *   - pdecl: the `name`-field type_identifier (protocols);
 *   - prop: the pattern's bound_identifier (the let/var shape, one
 *     level down -- the Kotlin variable_declaration shape);
 *   - talias: the `name`-field type_identifier.
 * Enum entries and type members are not module surface (the
 * type-nesting precedent). docs/LANGUAGES.md Swift section 6. */
static oc_code ts_surface_swift(struct ts_parse_ctx *cx) {
    TSQueryCursor *xcur = ts_query_cursor_new();
    ts_query_cursor_exec(xcur, cx->e->q_exports, cx->root);
    TSQueryMatch m;
    int export_fail = 0;
    while (!export_fail && ts_query_cursor_next_match(xcur, &m)) {
        TSNode fdef = match_capture(cx->e->q_exports, &m, "fdef");
        TSNode cdecl_ = match_capture(cx->e->q_exports, &m, "cdecl");
        TSNode pdecl = match_capture(cx->e->q_exports, &m, "pdecl");
        TSNode prop = match_capture(cx->e->q_exports, &m, "prop");
        TSNode talias = match_capture(cx->e->q_exports, &m, "talias");
        TSNode cand = null_tsnode();
        if (!ts_node_is_null(fdef))
            cand = fdef;
        else if (!ts_node_is_null(cdecl_))
            cand = cdecl_;
        else if (!ts_node_is_null(pdecl))
            cand = pdecl;
        else if (!ts_node_is_null(prop))
            cand = prop;
        else if (!ts_node_is_null(talias))
            cand = talias;
        else
            continue;
        if (ts_surface_swift_push(cx, cand))
            export_fail = 1;
    }
    ts_query_cursor_delete(xcur);
    return ts_surface_check_fail(cx, export_fail);
}

/* (SPRINT-26) the Python class arm: the class name when it is public
 * (no leading underscore) and the class is top level. */
static int ts_surface_python_class(struct ts_parse_ctx *cx, TSNode cdef, TSNode cname) {
    char *name = node_text(cx->p->arena, cname, cx->in->source);
    if (name && name[0] != '_' && py_is_top_level(cdef)) {
        size_t line = (size_t)ts_node_start_point(cdef).row + 1;
        if (!oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, name, line, 0))
            return 1;
    }
    return 0;
}

/* (SPRINT-26) the Python __all__ arm: a top-level `__all__ = [...]`
 * assignment records every string element (the explicit public-surface
 * claim; the list carries the export kind flag). */
static int ts_surface_python_all(struct ts_parse_ctx *cx, TSNode asg, TSNode alname) {
    char *left = node_text(cx->p->arena, alname, cx->in->source);
    if (!left || strcmp(left, "__all__") != 0 || !py_is_top_level(asg))
        return 0;
    TSNode val = ts_node_child_by_field_name(asg, "value", 5);
    if (ts_node_is_null(val) || strcmp(ts_node_type(val), "list") != 0)
        return 0;
    size_t line = (size_t)ts_node_start_point(asg).row + 1;
    uint32_t q = ts_node_child_count(val);
    int export_fail = 0;
    for (uint32_t q2 = 0; q2 < q; q2++) {
        TSNode el = ts_node_child(val, q2);
        if (!ts_node_is_named(el) || strcmp(ts_node_type(el), "string") != 0)
            continue;
        char *n2 = string_payload(cx->p->arena, el, cx->in->source);
        if (!n2 || n2[0] == '\0')
            continue;
        if (!oc_surface_export_push(cx->out->exports, cx->p->arena, cx->in->path, n2, line, 1))
            export_fail = 1;
    }
    return export_fail;
}

/* (SPRINT-26) Python surface: classes + __all__ lists (functions were
 * recorded in the function loop). */
static oc_code ts_surface_python(struct ts_parse_ctx *cx) {
    TSQueryCursor *xcur = ts_query_cursor_new();
    ts_query_cursor_exec(xcur, cx->e->q_exports, cx->root);
    TSQueryMatch m;
    int export_fail = 0;
    while (!export_fail && ts_query_cursor_next_match(xcur, &m)) {
        TSNode cdef = match_capture(cx->e->q_exports, &m, "cdef");
        TSNode cname = match_capture(cx->e->q_exports, &m, "cname");
        TSNode asg = match_capture(cx->e->q_exports, &m, "asg");
        TSNode alname = match_capture(cx->e->q_exports, &m, "alname");
        if (!ts_node_is_null(cdef))
            export_fail |= ts_surface_python_class(cx, cdef, cname);
        else if (!ts_node_is_null(asg))
            export_fail |= ts_surface_python_all(cx, asg, alname);
    }
    ts_query_cursor_delete(xcur);
    return ts_surface_check_fail(cx, export_fail);
}

/* (SPRINT-26) module-surface dispatcher: one helper per family,
 * preserving the pre-split dispatch order and per-family channels. */
static oc_code ts_surface_scan(struct ts_parse_ctx *cx) {
    struct oc_lang_entry *e = cx->e;
    if (e->family == OC_LANG_JS)
        return ts_surface_js(cx);
    if (e->family == OC_LANG_GO)
        return ts_surface_go(cx);
    if (e->family == OC_LANG_JAVA)
        return ts_surface_java(cx);
    if (e->family == OC_LANG_RUST)
        return ts_surface_rust(cx);
    if (e->family == OC_LANG_RUBY || e->family == OC_LANG_PHP)
        return ts_surface_named_toplevel(cx);
    if (e->family == OC_LANG_CSHARP)
        return ts_surface_csharp(cx);
    if (e->family == OC_LANG_CPP || e->family == OC_LANG_C)
        return ts_surface_c_family(cx);
    if (e->family == OC_LANG_KOTLIN)
        return ts_surface_kotlin(cx);
    if (e->family == OC_LANG_SCALA)
        return ts_surface_scala(cx);
    if (e->family == OC_LANG_SWIFT)
        return ts_surface_swift(cx);
    return ts_surface_python(cx);
}

/* (SPRINT-26) SURFACE phase driver: exports per language. JS: every
 * export_statement node (default, clauses, re-exports, declarations)
 * handled in C. Python: classes + __all__ lists (functions were
 * recorded in the function loop). */
static oc_code ts_scan_surface(struct ts_parse_ctx *cx) {
    if (!(cx->out && cx->out->exports))
        return OC_OK;
    return ts_surface_scan(cx);
}

/* (SPRINT-26) the parse head: grammar selection for THIS file (the
 * parser is shared across languages -- it was last set during backend
 * init), then the linkage-normalized parse. Returns the parse tree
 * through *tree; the caller owns it.
 *
 * Linkage normalization (SPRINT-26): parse a space-preserved scratch
 * copy with `extern "C"` wrappers blanked (see oc_strip_c_linkage).
 * Gated on the c grammar ALWAYS (the wrapper is not valid C, so
 * stripping can never lose a real C construct) and on the cpp grammar
 * for routed HEADERS only, where the #ifdef-split guard shape errors
 * under both grammars as-written. The tree's byte offsets are
 * identical to the original source's, so every consumer keeps reading
 * the untouched bytes via in->source. OOM is fail-loud per the H-5
 * discipline, never a silent unstripped parse. */
static oc_code ts_parse_tree(oc_parser *p, const oc_parser_input *in, oc_status *st,
                             struct oc_lang_entry *e, TSTree **tree) {
    ts_parser_reset(p->parser);
    if (!ts_parser_set_language(p->parser, e->lang)) {
        oc_status_set(st, OC_ERR_INTERNAL, "grammar ABI mismatch for '%s' on parse", in->grammar);
        return OC_ERR_INTERNAL;
    }
    char *linkage_scratch = NULL;
    if (in->grammar && (strcmp(in->grammar, "c") == 0 ||
                        (strcmp(in->grammar, "cpp") == 0 && oc_path_is_c_header(in->path)))) {
        linkage_scratch = malloc(in->len ? in->len : 1);
        if (!linkage_scratch) {
            oc_status_set(st, OC_ERR_ALLOC,
                          "out of memory preparing linkage-normalized parse of '%s'", in->path);
            return OC_ERR_ALLOC;
        }
        memcpy(linkage_scratch, in->source, in->len);
        oc_strip_c_linkage(linkage_scratch, in->len);
    }
    *tree = ts_parser_parse_string(p->parser, NULL, linkage_scratch ? linkage_scratch : in->source,
                                   (uint32_t)in->len);
    free(linkage_scratch);
    if (!*tree) {
        oc_status_set(st, OC_ERR_PARSE, "tree-sitter failed on '%s'", in->path);
        return OC_ERR_PARSE;
    }
    return OC_OK;
}

/* (SPRINT-26) the H-5 guard: measure the tree depth BEFORE any query
 * cursor runs (diagnose, functions, imports, exports, surface...). One
 * linear pass; OOM fails loud, never fails open. The caller owns the
 * tree and frees it when the guard rejects. */
static oc_code ts_depth_guard(oc_parser *p, TSNode root, const oc_parser_input *in, oc_status *st) {
    uint32_t tree_depth = ts_max_depth(p->arena, root);
    if (tree_depth == 0) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory measuring syntax-tree depth of '%s'",
                      in->path);
        return OC_ERR_ALLOC;
    }
    if (tree_depth > OC_TS_MAX_TREE_DEPTH) {
        oc_status_set(st, OC_ERR_PARSE,
                      "syntax tree of '%s' nests %u levels deep -- over the %d-level "
                      "analysis budget; refusing to scan (query evaluation is quadratic "
                      "on such trees)",
                      in->path, tree_depth, OC_TS_MAX_TREE_DEPTH);
        return OC_ERR_PARSE;
    }
    return OC_OK;
}

/* (SPRINT-26) COMMENTS phase driver: attach every q_comments capture to
 * the file's doc (consumed by cheap passes such as OC002). */
/* --------------------------------------------------- trial parse -----
 * SPRINT-27 (OC019): the per-grammar statement/declaration kind
 * tables of the trial-parse verdict (fixed data beside the grammar
 * descriptors, verified against the vendored node-types.json by
 * scripts/verify_syn_tables.py -- the TRIAL suffix marks this block).
 * The thresholds and the finding live in the pass; the seam only
 * counts parse facts. */
#define OC_TRIAL_MAX_KINDS 16

typedef struct trial_lang {
    const char *grammar;
    const char *stmt_kinds[OC_TRIAL_MAX_KINDS];
    const char *decl_kinds[OC_TRIAL_MAX_KINDS];
    /* c/cpp: the grammar's implicit-int recovery parses ANY word
     * sequence as bare declarations ("memory consulted" -> declaration
     * with no ';' and no missing-node report). A declaration counts
     * ONLY when its span carries ';', '=', '(' or '{' -- the
     * terminator, initializer, call or body shape real commented-out
     * code has (the implicit-int prose killer, pinned by the fixture). */
    int strict_decl;
    /* the brace languages: real commented-out code ends with ';' or
     * '}' (prose ends with words -- the discriminator that keeps the
     * implicit-int quirk from firing on punctuation-bearing prose) */
    int body_end_term;
} trial_lang;

static const trial_lang TRIAL_TABLES[] = {
    {.grammar = "c",
     .body_end_term = 1,
     .stmt_kinds = {"expression_statement", "if_statement", "for_statement", "while_statement",
                    "do_statement", "switch_statement", "return_statement", "break_statement",
                    "continue_statement", "goto_statement", NULL},
     .decl_kinds = {"declaration", "function_definition", "struct_specifier", "enum_specifier",
                    "type_definition", NULL},
     .strict_decl = 1},
    {.grammar = "cpp",
     .body_end_term = 1,
     .stmt_kinds = {"expression_statement", "if_statement", "for_statement", "while_statement",
                    "do_statement", "switch_statement", "return_statement", "break_statement",
                    "continue_statement", "goto_statement", "throw_statement", NULL},
     .decl_kinds = {"declaration", "function_definition", "struct_specifier", "enum_specifier",
                    "type_definition", "alias_declaration", "namespace_definition", NULL},
     .strict_decl = 1},
    {.grammar = "javascript",
     .stmt_kinds = {"expression_statement", "if_statement", "for_statement", "for_in_statement",
                    "while_statement", "do_statement", "switch_statement", "return_statement",
                    "throw_statement", NULL},
     .decl_kinds = {"variable_declaration", "lexical_declaration", "function_declaration",
                    "generator_function_declaration", "class_declaration", "import_statement",
                    "export_statement", NULL}},
    {.grammar = "typescript",
     .stmt_kinds = {"expression_statement", "if_statement", "for_statement", "for_in_statement",
                    "while_statement", "do_statement", "switch_statement", "return_statement",
                    "throw_statement", NULL},
     .decl_kinds = {"variable_declaration", "lexical_declaration", "function_declaration",
                    "class_declaration", "abstract_class_declaration", "import_statement",
                    "export_statement", "enum_declaration", "interface_declaration",
                    "type_alias_declaration", NULL}},
    {.grammar = "tsx",
     .stmt_kinds = {"expression_statement", "if_statement", "for_statement", "for_in_statement",
                    "while_statement", "do_statement", "switch_statement", "return_statement",
                    "throw_statement", NULL},
     .decl_kinds = {"variable_declaration", "lexical_declaration", "function_declaration",
                    "class_declaration", "abstract_class_declaration", "import_statement",
                    "export_statement", "enum_declaration", "interface_declaration",
                    "type_alias_declaration", NULL}},
    {.grammar = "go",
     .body_end_term = 1,
     .stmt_kinds = {"expression_statement", "if_statement", "for_statement", "switch_statement",
                    "return_statement", "short_var_declaration", "assignment_statement",
                    "send_statement", "go_statement", "defer_statement", NULL},
     .decl_kinds = {"function_declaration", "method_declaration", "type_declaration",
                    "var_declaration", "const_declaration", "import_declaration", NULL}},
    {.grammar = "java",
     .body_end_term = 1,
     .stmt_kinds = {"expression_statement", "if_statement", "for_statement",
                    "enhanced_for_statement", "while_statement", "do_statement", "switch_statement",
                    "return_statement", "throw_statement", "try_statement", NULL},
     .decl_kinds = {"local_variable_declaration", "class_declaration", "interface_declaration",
                    "enum_declaration", NULL}},
    {.grammar = "php",
     .stmt_kinds = {"expression_statement", "if_statement", "for_statement", "while_statement",
                    "do_statement", "switch_statement", "return_statement", "foreach_statement",
                    "try_statement", NULL},
     .decl_kinds = {"function_definition", "class_declaration", "interface_declaration",
                    "trait_declaration", NULL}},
    {.grammar = "c-sharp",
     .body_end_term = 1,
     .stmt_kinds = {"expression_statement", "if_statement", "for_statement", "foreach_statement",
                    "while_statement", "do_statement", "switch_statement", "return_statement",
                    "throw_statement", "try_statement", "lock_statement", NULL},
     .decl_kinds = {"local_declaration_statement", "class_declaration", "struct_declaration",
                    "interface_declaration", "enum_declaration", NULL}},
    {.grammar = "python",
     .stmt_kinds = {"expression_statement", "if_statement", "for_statement", "while_statement",
                    "return_statement", "raise_statement", "with_statement", "assignment",
                    "augmented_assignment", NULL},
     .decl_kinds = {"function_definition", "class_definition", NULL}},
    {.grammar = "ruby",
     .stmt_kinds = {"assignment", "call", "if", "unless", "while", "until", "return", "break",
                    "next", NULL},
     .decl_kinds = {"def", "module", "class", "singleton_method", NULL}},
    {.grammar = "rust",
     .body_end_term = 1,
     .stmt_kinds = {"expression_statement", "if_expression", "match_expression", "while_expression",
                    "while_let_expression", "for_expression", "loop_expression",
                    "return_expression", "break_expression", NULL},
     .decl_kinds = {"let_declaration", "function_item", "struct_item", "enum_item", "impl_item",
                    "const_item", "static_item", "use_declaration", NULL}},
    {.grammar = "kotlin",
     .stmt_kinds = {"if_expression", "when_expression", "for_statement", "while_statement",
                    "do_while_expression", "jump_expression", NULL},
     .decl_kinds = {KIND_PROPERTY_DECLARATION, "function_declaration", "class_declaration",
                    "object_declaration", NULL}},
    {.grammar = "swift",
     .stmt_kinds = {"expression_statement", "if_statement", "for_statement", "for_in_statement",
                    "while_statement", "repeat_while_statement", "switch_statement",
                    "control_transfer_statement", NULL},
     .decl_kinds = {"function_declaration", "class_declaration", "struct_declaration",
                    "protocol_declaration", "enum_declaration", NULL}},
    {.grammar = "scala",
     .stmt_kinds = {"if_expression", "while_expression", "do_while_expression", "for_expression",
                    "match_expression", "return_expression", "throw_expression", NULL},
     .decl_kinds = {"val_definition", "var_definition", "function_definition", "class_definition",
                    "object_definition", NULL}},
};

static const trial_lang *trial_lang_for(const char *grammar) {
    for (size_t i = 0; i < sizeof(TRIAL_TABLES) / sizeof(TRIAL_TABLES[0]); i++)
        if (strcmp(TRIAL_TABLES[i].grammar, grammar) == 0)
            return &TRIAL_TABLES[i];
    return NULL;
}

static int trial_kind_in(const char *kind, const char *const *set) {
    for (size_t i = 0; i < OC_TRIAL_MAX_KINDS && set[i]; i++)
        if (strcmp(kind, set[i]) == 0)
            return 1;
    return 0;
}

/* The bounded verdict walk: ERROR/MISSING nodes dirty the verdict;
 * statement/declaration kinds count toward the pass's thresholds. */
static void trial_walk(TSNode n, const trial_lang *L, const char *src, size_t len,
                       oc_trial_verdict *v) {
    /* a MISSING node's TYPE is the expected token (";", "identifier"),
     * never the string "MISSING" -- the API predicate is the only
     * honest detector (the prose-as-clean bug the W4 gate caught) */
    if (ts_node_is_error(n) || ts_node_is_missing(n))
        v->clean = 0;
    const char *k = ts_node_type(n);
    if (trial_kind_in(k, L->stmt_kinds))
        v->stmt_nodes++;
    if (trial_kind_in(k, L->decl_kinds)) {
        int counts = 1;
        if (L->strict_decl) {
            uint32_t s = ts_node_start_byte(n), e = ts_node_end_byte(n);
            if (e <= len) {
                counts = 0;
                for (uint32_t b = s; b < e; b++) {
                    if (src[b] == ';' || src[b] == '=' || src[b] == '(' || src[b] == '{') {
                        counts = 1;
                        break;
                    }
                }
            }
        }
        if (counts)
            v->decl_nodes++;
    }
    uint32_t nc = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < nc; i++)
        trial_walk(ts_node_named_child(n, i), L, src, len, v);
}

/* Trial-parses a comment body under a standalone parser (the sniff sibling): the verdict records
 * cleanness and the statement/declaration counts; an untabled grammar answers nothing. */
oc_code oc_parser_trial_parse(const char *src, size_t len, const char *grammar,
                              oc_trial_verdict *out, oc_status *st) {
    memset(out, 0, sizeof(*out));
    out->clean = 0;
    if (!src || len == 0 || !grammar) {
        oc_status_clear(st);
        return OC_OK; /* no input, no guess */
    }
    const trial_lang *L = trial_lang_for(grammar);
    if (!L) {
        oc_status_clear(st);
        return OC_OK; /* an untabled grammar: never guessed */
    }
    const TSLanguage *lang = oc_ts_language_for(grammar);
    if (!lang) {
        oc_status_set(st, OC_ERR_INTERNAL, "no grammar '%s' for the trial parse", grammar);
        return OC_ERR_INTERNAL;
    }
    TSParser *tp = ts_parser_new();
    if (!tp) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory creating the trial parser");
        return OC_ERR_ALLOC;
    }
    oc_code rc = OC_OK;
    if (!ts_parser_set_language(tp, lang)) {
        oc_status_set(st, OC_ERR_INTERNAL, "grammar ABI mismatch for the trial parse of '%s'",
                      grammar);
        rc = OC_ERR_INTERNAL;
        goto done;
    }
    TSTree *t = ts_parser_parse_string(tp, NULL, src, (uint32_t)len);
    if (!t) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory in the trial parse of '%s'", grammar);
        rc = OC_ERR_ALLOC;
        goto done;
    }
    memset(out, 0, sizeof(*out));
    out->clean = 1;
    trial_walk(ts_tree_root_node(t), L, src, len, out);
    ts_tree_delete(t);
done:
    ts_parser_delete(tp);
    if (rc == OC_OK)
        oc_status_clear(st);
    return rc;
}

/* (SPRINT-27) the comment-body stripper of the trial channel: the
 * delimiters and line prefixes stripped, whitespace trimmed, blank
 * lines dropped. Generic over the marker styles (block, line, hash);
 * the grammar only decides WHICH comments reach the channel. */
static int trial_at_marker(const char *s, size_t rest) {
    if (rest >= 2 && s[0] == '*' && s[1] == '/')
        return 1; /* the closing block delimiter */
    if (rest >= 2 && s[0] == '/' && s[1] == '/')
        return 1; /* an embedded line marker */
    return rest >= 1 && s[0] == '#';
}

static size_t trial_trim_markers(const char *s, size_t len) {
    size_t i = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\t'))
        i++;
    while (i < len && (s[i] == '/' || s[i] == '*' || s[i] == '#'))
        i++;
    while (i < len && (s[i] == ' ' || s[i] == '\t'))
        i++;
    return i;
}

static size_t trial_strip_line(const char *s, size_t len, char *out, size_t cap) {
    size_t i = trial_trim_markers(s, len);
    size_t w = 0;
    while (i < len && w + 1 < cap && !trial_at_marker(s + i, len - i))
        out[w++] = s[i++];
    while (w > 0 && (out[w - 1] == ' ' || out[w - 1] == '\t' || out[w - 1] == '\r'))
        w--;
    out[w] = '\0';
    return w;
}

#define OC019_MAX_COMMENT_CHARS   8192
#define OC019_MAX_TRIALS_PER_FILE 128

/* The comment-accumulation entry of the trial channel (bounded): the
 * q_comments matches collected before the trial phase runs. */
#define OC019_MAX_COMMENTS 512

typedef struct ts_comment_rec {
    uint32_t start, end;
    size_t line, col;
} ts_comment_rec;

/* One trial verdict for one comment unit (a single comment, or one
 * MERGED run of consecutive line comments -- python's '# def f():'
 * blocks are per-line comment nodes, and the merged body is what a
 * human reads as commented-out code). The verdict attaches to the
 * run's FIRST comment; the rest carry the honest not-clean so the
 * pass fires once per block. Returns 0 ok, -1 on the trial failure
 * (status set), 1 when the budget ran out (the caller stops). */
/* The merged body of one comment unit (the stripped lines joined).
   Returns the body length (0 = nothing to trial). */
static size_t ts_comment_merge(struct ts_parse_ctx *cx, const ts_comment_rec *recs, size_t n,
                               char *merged, size_t cap) {
    size_t w = 0;
    for (size_t i = 0; i < n; i++) {
        size_t len = (size_t)(recs[i].end - recs[i].start);
        if (len > cap - w)
            break; /* the merged body stays bounded */
        char line[512];
        size_t ll = trial_strip_line(cx->in->source + recs[i].start, len, line, sizeof(line));
        if (ll == 0)
            continue;
        if (w + ll + 2 >= cap)
            break;
        memcpy(merged + w, line, ll);
        w += ll;
        merged[w++] = '\n';
    }
    if (w && merged[w - 1] == '\n')
        w--; /* the payload excludes the trailing newline */
    merged[w] = '\0';
    return w;
}

/* The body-end terminator check of the brace languages (see
   trial_lang.body_end_term): prose ends with words, code with ';' or
   '}'. */
static void trial_apply_end_term(const char *grammar, const char *merged, size_t w,
                                 oc_trial_verdict *v) {
    if (!v->clean)
        return;
    const trial_lang *L = trial_lang_for(grammar);
    if (!L || !L->body_end_term)
        return;
    size_t e = w;
    while (e > 0 && (merged[e - 1] == '\n' || merged[e - 1] == ' ' || merged[e - 1] == '\t'))
        e--;
    if (e == 0 || (merged[e - 1] != ';' && merged[e - 1] != '}'))
        v->clean = 0;
}

static int ts_comment_unit_trial(struct ts_parse_ctx *cx, const ts_comment_rec *recs, size_t n,
                                 size_t *trials, oc_trial_verdict *v) {
    memset(v, 0, sizeof(*v));
    if (*trials >= OC019_MAX_TRIALS_PER_FILE)
        return 1;
    char merged[OC019_MAX_COMMENT_CHARS];
    size_t w = ts_comment_merge(cx, recs, n, merged, sizeof(merged));
    (*trials)++;
    if (w == 0)
        return 0;
    if (oc_parser_trial_parse(merged, w, cx->in->grammar, v, cx->st) != OC_OK)
        return -1;
    trial_apply_end_term(cx->in->grammar, merged, w, v);
    return 0;
}

/* The run length of one comment unit starting at `i`: a block
 * comment is one; a line-style comment extends over CONSECUTIVE
 * lines (the merged body is the trial input). */
static size_t ts_comment_run_len(struct ts_parse_ctx *cx, const ts_comment_rec *recs, size_t n,
                                 size_t i) {
    size_t run = 1;
    const char *t0 = cx->in->source + recs[i].start;
    int line_style = (recs[i].end - recs[i].start >= 2 && t0[0] == '/' && t0[1] == '/') ||
                     (recs[i].end - recs[i].start >= 1 && t0[0] == '#');
    if (!line_style)
        return 1;
    while (i + run < n && recs[i + run].line == recs[i + run - 1].line + 1)
        run++; /* contiguity extends the run; the style is the opener's */
    return run;
}

/* One unit: the trial verdict on the unit's FIRST comment, the rest
   carrying the honest not-clean (the pass fires once per block).
   Returns OC_OK or the pipeline failure (status set). */
static oc_code ts_comment_emit_unit(struct ts_parse_ctx *cx, oc_doc *doc,
                                    const ts_comment_rec *recs, size_t run, size_t *trials) {
    oc_trial_verdict verdict;
    int trc = ts_comment_unit_trial(cx, recs, run, trials, &verdict);
    if (trc < 0)
        return cx->st->code; /* the trial failed loud */
    for (size_t k = 0; k < run; k++) {
        if (!oc_doc_add_comment(doc, cx->p->arena, recs[k].line, recs[k].col,
                                cx->in->source + recs[k].start,
                                (size_t)(recs[k].end - recs[k].start))) {
            oc_status_set(cx->st, OC_ERR_ALLOC, "out of memory storing comments");
            return OC_ERR_ALLOC;
        }
        oc_comment *cm = &doc->comments[doc->n_comments - 1];
        cm->trial_clean = (k == 0) ? verdict.clean : 0;
        cm->trial_stmt = (k == 0) ? verdict.stmt_nodes : 0;
        cm->trial_decl = (k == 0) ? verdict.decl_nodes : 0;
    }
    (void)trc;
    return OC_OK;
}

/* (SPRINT-27) the comment scan: collect the q_comments matches, then
 * trial the comment units (single comments and consecutive
 * line-comment runs) and store each verdict on the unit's first
 * comment. The parse loop owns the parse work; the OC019 pass owns
 * the decision. */
static oc_code ts_scan_comments(struct ts_parse_ctx *cx) {
    TSQueryCursor *ccur = ts_query_cursor_new();
    ts_query_cursor_exec(ccur, cx->e->q_comments, cx->root);
    oc_doc *doc = oc_graph_doc(cx->g, cx->file_id);
    TSQueryMatch m;
    ts_comment_rec recs[OC019_MAX_COMMENTS];
    size_t n = 0;
    while (ts_query_cursor_next_match(ccur, &m) && n < OC019_MAX_COMMENTS) {
        TSNode cnode = match_capture(cx->e->q_comments, &m, "comment");
        if (ts_node_is_null(cnode))
            continue;
        recs[n].start = ts_node_start_byte(cnode);
        recs[n].end = ts_node_end_byte(cnode);
        recs[n].line = (size_t)ts_node_start_point(cnode).row + 1;
        recs[n].col = (size_t)ts_node_start_point(cnode).column + 1;
        n++;
    }
    ts_query_cursor_delete(ccur);
    if (!doc)
        return OC_OK;
    size_t trials = 0;
    size_t i = 0;
    while (i < n) {
        size_t run = ts_comment_run_len(cx, recs, n, i);
        if (ts_comment_emit_unit(cx, doc, &recs[i], run, &trials) != OC_OK)
            return cx->st->code;
        i += run;
    }
    return OC_OK;
}

/* (SPRINT-27) the scan-phase tail of the parse: the six fact scans in
 * pipeline order, each fail-loud. Returns OC_OK or the failing code
 * (status set). Extracted from oc_parser_ts_parse -- the function had
 * drifted over the 60-line / comp-15 discipline when the syn channel
 * landed. */
static oc_code ts_run_fact_scans(struct ts_parse_ctx *ctx) {
    oc_code rc = ts_record_hints(ctx);
    if (rc != OC_OK)
        return rc;
    rc = ts_scan_functions(ctx);
    if (rc != OC_OK)
        return rc;
    rc = ts_scan_bodyless(ctx);
    if (rc != OC_OK)
        return rc;
    rc = ts_scan_accessors(ctx);
    if (rc != OC_OK)
        return rc;
    rc = ts_scan_imports(ctx);
    if (rc != OC_OK)
        return rc;
    rc = ts_scan_surface(ctx);
    if (rc != OC_OK)
        return rc;
    return ts_scan_comments(ctx);
}

/* The tree-sitter parse of one file: tree, depth guard, the fact scans (hints, functions, bodyless,
 * accessors, imports, surface, comments), then the kept-tree handoff. */
oc_code oc_parser_ts_parse(oc_parser *p, const oc_parser_input *in, oc_graph *g, oc_parse_out *out,
                           oc_status *st) {
    struct oc_lang_entry *e = find_lang(p, in->grammar);
    if (!e) {
        oc_status_set(st, OC_ERR_PARSE,
                      "no grammar '%s' compiled into this binary (pack "
                      "references an unsupported language)",
                      in->grammar);
        return OC_ERR_PARSE;
    }
    struct ts_parse_ctx ctx = {p, in, g, out, st, e, NULL, null_tsnode(), OC_NODE_INVALID, 0};
    TSTree *tree = NULL;
    oc_code rc = ts_parse_tree(p, in, st, e, &tree);
    if (rc != OC_OK)
        return rc;
    ctx.root = ts_tree_root_node(tree);
    rc = ts_depth_guard(p, ctx.root, in, st);
    if (rc != OC_OK)
        goto fail;
    if (out)
        diagnose_tree(p->arena, ctx.root, &out->diag);
    oc_node_id file_id = oc_graph_add_file(g, in->path);
    if (file_id == OC_NODE_INVALID) {
        oc_status_set(st, OC_ERR_ALLOC, MSG_OUT_MEMORY_BUILDING_GRAPH);
        rc = OC_ERR_ALLOC;
        goto fail;
    }
    ctx.file_id = file_id;
    rc = ts_run_fact_scans(&ctx);
    if (rc != OC_OK)
        goto fail;
    /* SPRINT-27: keep the tree for the syntax-fact channel when the
     * caller asked AND the parse is clean (a recovered tree is never
     * shape-analyzed; the parse errors are reported instead). */
    if (out && out->keep_tree_out && !out->diag.had_error)
        *out->keep_tree_out = tree;
    else
        ts_tree_delete(tree);
    oc_status_clear(st);
    return OC_OK;
fail:
    ts_tree_delete(tree);
    return rc;
}

/* Mutation engine seam (WBS 4.5): the TSLanguage* behind a grammar id,
 * so operator-set queries can be compiled against the same pinned
 * grammars the analysis pipeline uses. NULL for unknown ids. */
const TSLanguage *oc_ts_language_for(const char *grammar) {
    for (size_t i = 0; i < sizeof(LANG_DESCRIPTORS) / sizeof(LANG_DESCRIPTORS[0]); i++) {
        if (strcmp(LANG_DESCRIPTORS[i].grammar, grammar) == 0)
            return LANG_DESCRIPTORS[i].lang_fn();
    }
    return NULL;
}

/* ------------------------------------------------------------- syn ----
 * SPRINT-27 W2: the syntax-fact channel. The scan keeps the tree of
 * every CLEANLY parsed file and hands it to the shape passes through
 * oc/pass.h's opaque `syn` field; the walk below is the only surface
 * (tree-sitter types never leave this file). The static asserts pin
 * the by-value TSNode copy into oc_syn_node's opaque storage. */
_Static_assert(sizeof(TSNode) <= sizeof(((oc_syn_node *)0)->raw),
               "oc_syn_node must hold tree-sitter's TSNode by value");

static TSNode syn_ts(oc_syn_node n) {
    TSNode t;
    memcpy(&t, n.raw, sizeof(t));
    return t;
}

static oc_syn_node syn_wrap(TSNode t) {
    oc_syn_node n;
    memset(&n, 0, sizeof(n));
    memcpy(n.raw, &t, sizeof(t));
    return n;
}

/* The kept tree's root (the invalid node for a NULL tree). */
oc_syn_node oc_syn_root(const void *syn) {
    if (!syn)
        return syn_wrap(null_tsnode());
    return syn_wrap(ts_tree_root_node((TSTree *)syn));
}

/* Frees a tree handed out through the parse output's keep_tree_out. */
void oc_syn_tree_free(void *syn) {
    if (syn)
        ts_tree_delete((TSTree *)syn);
}

/* Whether the node is the invalid node. */
int oc_syn_is_null(oc_syn_node n) {
    return ts_node_is_null(syn_ts(n));
}

/* The explicit not-a-node answer of the syn lookups. */
oc_syn_node oc_syn_node_invalid(void) {
    return syn_wrap(null_tsnode());
}

/* The node's tree-sitter type string. */
const char *oc_syn_kind(oc_syn_node n) {
    return ts_node_type(syn_ts(n));
}

/* The named-child count (anonymous tokens invisible). */
uint32_t oc_syn_children(oc_syn_node n) {
    return ts_node_named_child_count(syn_ts(n));
}

/* The i-th named child. */
oc_syn_node oc_syn_child(oc_syn_node n, uint32_t i) {
    return syn_wrap(ts_node_named_child(syn_ts(n), i));
}

/* The grammar field name of named child i (the named index mapped through the full child run), or
 * NULL. */
const char *oc_syn_field(oc_syn_node parent, uint32_t i) {
    /* ts_node_field_name_for_child indexes ALL children (anonymous
     * tokens included), while `i` here is the NAMED-child index used
     * by oc_syn_child -- walk the full child run to map the named
     * index onto the field lookup (the mixed-index bug fired the W2
     * gate: the field lookup was answering for the wrong child). */
    TSNode p = syn_ts(parent);
    uint32_t total = ts_node_child_count(p);
    uint32_t named_seen = 0;
    for (uint32_t ci = 0; ci < total; ci++) {
        TSNode c = ts_node_child(p, ci);
        if (!ts_node_is_named(c))
            continue;
        if (named_seen == i)
            return ts_node_field_name_for_child(p, ci);
        named_seen++;
    }
    return NULL;
}

/* The node's 0-based start row. */
uint32_t oc_syn_line(oc_syn_node n) {
    return ts_node_start_point(syn_ts(n)).row;
}

/* The node's 0-based start byte column. */
uint32_t oc_syn_col(oc_syn_node n) {
    return ts_node_start_point(syn_ts(n)).column;
}

/* The node's 1-based start line (the finding convention). */
uint32_t oc_syn_finding_line(oc_syn_node n) {
    return ts_node_start_point(syn_ts(n)).row + 1;
}

/* The node's start byte in the raw source. */
uint32_t oc_syn_start_byte(oc_syn_node n) {
    return ts_node_start_byte(syn_ts(n));
}

/* The node's end byte in the raw source. */
uint32_t oc_syn_end_byte(oc_syn_node n) {
    return ts_node_end_byte(syn_ts(n));
}

/* The node's source text as an arena-owned NUL-terminated copy (NULL for empty or out-of-bounds
 * spans). */
char *oc_syn_text(oc_syn_node n, void *arena, const char *src, size_t len) {
    uint32_t s = oc_syn_start_byte(n), e = oc_syn_end_byte(n);
    if (!arena || !src || s > e || e > len || s == e)
        return NULL;
    size_t tlen = (size_t)(e - s);
    char *out = oc_arena_alloc((oc_arena *)arena, tlen + 1);
    if (!out)
        return NULL;
    memcpy(out, src + s, tlen);
    out[tlen] = '\0';
    return out;
}

/* SPRINT-21: the C/C++ header-routing sniff (the approved architecture
 * decision; contract in include/oc/parser.h and docs/LANGUAGES.md C++
 * section 9). Two real parses, parse facts only, never guessed:
 *   1. the cpp parse: has_error -> the content is NOT C++ (go to 2);
 *      clean -> walk the tree for ONE C++-distinctive node kind
 *      (namespace_definition, class_specifier, template_declaration,
 *      alias_declaration, using_declaration, concept_definition,
 *      catch_clause, for_range_loop -- shapes a C header cannot carry);
 *      found -> OC_SNIFF_CPP_POSITIVE, none -> inconclusive (a
 *      C-compatible header: the project-root default decides);
 *   2. the C parse: clean -> OC_SNIFF_C_POSITIVE (positively C: it fails
 *      as C++), errors -> inconclusive (broken under both; the root
 *      default claims it and the parse errors surface in the report).
 * The C-positive class is the K&R old-style definition (probed at
 * adoption: the cpp grammar ERRORS on it, the C grammar parses it
 * clean) -- keyword identifiers do NOT work: tree-sitter's error
 * recovery parses `int class = 3;` clean under cpp. */
static int sniff_has_distinctive(TSNode root) {
    static const char *const kinds[] = {
        "namespace_definition", "class_specifier",   "template_declaration",
        "alias_declaration",    "using_declaration", "concept_definition",
        "catch_clause",         "for_range_loop",    NULL};
    /* bounded iterative DFS over an arena stack (the count_complexity
     * err_frame pattern); arena exhaustion falls back to 0 -- the root
     * default then decides, never a fabricated positive */
    oc_arena a;
    oc_arena_init(&a);
    typedef struct frame {
        TSNode node;
        struct frame *next;
    } frame;
    frame *stack; /* assigned from f0 before any read (the OC038 gate) */
    int found = 0;
    frame *f0 = (frame *)oc_arena_alloc(&a, sizeof(*f0));
    if (!f0) {
        oc_arena_destroy(&a);
        return 0;
    }
    f0->node = root;
    f0->next = NULL;
    stack = f0;
    while (stack && !found) {
        frame *fr = stack;
        stack = fr->next;
        TSNode n = fr->node;
        const char *t = ts_node_type(n);
        for (size_t i = 0; kinds[i]; i++) {
            if (strcmp(t, kinds[i]) == 0) {
                found = 1;
                break;
            }
        }
        uint32_t nc = ts_node_child_count(n);
        for (uint32_t i = 0; i < nc && !found; i++) {
            TSNode c = ts_node_child(n, i);
            if (!ts_node_is_named(c))
                continue;
            frame *nf = (frame *)oc_arena_alloc(&a, sizeof(*nf));
            if (!nf)
                break;
            nf->node = c;
            nf->next = stack;
            stack = nf;
        }
    }
    oc_arena_destroy(&a);
    return found;
}

/* The C/C++ header-routing sniff: a standalone cpp parse answers C++-distinctive, C-only or
 * inconclusive (the SPRINT-21 architecture decision). */
oc_sniff_verdict oc_parser_sniff_header(const char *src, size_t len) {
    TSParser *p = ts_parser_new();
    if (!p || !ts_parser_set_language(p, tree_sitter_cpp())) {
        ts_parser_delete(p);
        return OC_SNIFF_INCONCLUSIVE;
    }
    TSTree *t = ts_parser_parse_string(p, NULL, src, (uint32_t)len);
    if (!t) {
        ts_parser_delete(p);
        return OC_SNIFF_INCONCLUSIVE;
    }
    int cpp_err = ts_node_has_error(ts_tree_root_node(t));
    int cpp_positive = 0;
    if (!cpp_err)
        cpp_positive = sniff_has_distinctive(ts_tree_root_node(t));
    ts_tree_delete(t);
    ts_parser_delete(p);
    if (cpp_positive)
        return OC_SNIFF_CPP_POSITIVE;
    if (cpp_err) {
        /* the cpp grammar rejected it: is it positively C? */
        TSParser *p2 = ts_parser_new();
        if (p2 && ts_parser_set_language(p2, tree_sitter_c())) {
            TSTree *t2 = ts_parser_parse_string(p2, NULL, src, (uint32_t)len);
            if (t2) {
                int c_clean = !ts_node_has_error(ts_tree_root_node(t2));
                ts_tree_delete(t2);
                ts_parser_delete(p2);
                return c_clean ? OC_SNIFF_C_POSITIVE : OC_SNIFF_INCONCLUSIVE;
            }
        }
        ts_parser_delete(p2);
    }
    return OC_SNIFF_INCONCLUSIVE;
}
