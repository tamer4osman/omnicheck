# Rule registry (OC001–OC041)

This is the reader-facing registry: every shipped rule, the structural fact
it raises, the boundary that keeps it honest, and the fix it points at. The
machine-readable source of truth is still the code — `src/passes/*.c` — and
`scripts/audit_docs.py` derives the shipped set from the `oc_pass`
registrations on every gate run. The M5 docs gate fails if a registered rule
disappears from `README.md` or `docs/ARCHITECTURE.md`.

Quick index: [size and shape](#size-and-shape) · [comments and docs](#comments-and-docs) ·
[modules and dependencies](#modules-and-dependencies) · [duplication](#duplication) ·
[supply chain and security](#supply-chain-and-security) ·
[correctness and control flow](#correctness-and-control-flow) ·
[naming and conventions](#naming-and-conventions) ·
[configuration](#configuration-keys) · [pack availability](#pack-availability).

## The contract in one paragraph

Every rule is **intent-blind** and **deterministic**: it fires on a
structurally true statement ("this function spans 74 lines", "this pinned
dependency is in the OSV snapshot") or it does not fire. There are no
heuristics, entropy guesses, regex free-styling, or model calls in the
judgment path. Severities are fixed by the registry — a rule never upgrades
or downgrades itself based on "context". The optional OmniDecide sidecar may
reorder attention, but it cannot delete, invent, re-severitize or redefine a
finding ([docs/OMNIDECIDE.md](OMNIDECIDE.md)).

Two fact channels feed the rules:

- **The kept parse tree** of every cleanly parsed file (`oc/syn.h`). The
  SPRINT-27 rules read syntax facts from this channel; a file with parse
  errors is never shape-analyzed.
- **The comment channel** for OC002, OC019 and the doc rules. Comments are
  read verbatim; commented-out code is trial-parsed, never guessed.

Supply-chain rules (OC009–OC011) run on manifests and raw sources through
the same registry — there is no second judgment path.

## Registry table

| Rule | Name | Severity | The fact it raises |
| --- | --- | --- | --- |
| OC001 | `long-function` | warn | A function definition spans more than its line budget. |
| OC002 | `todo-comment` | info | A comment carries an open TODO / FIXME / HACK marker. |
| OC003 | `import-cycle` | warn | A strongly connected component of import edges spans more than one file. |
| OC004 | `complex-function` | warn | Cyclomatic complexity exceeds its budget; doubles as the no-coverage CRAP proxy. |
| OC005 | `unused-export` | warn | An export is never referenced by an analyzed import binding. |
| OC006 | `unreferenced-module` | info | An analyzed file has no inbound import edges and no entry-point claim. |
| OC007 | `crap-hotspot` | warn | CRAP(m) exceeds its budget with coverage composed. |
| OC008 | `duplicate-code` | warn | A normalized block appears verbatim in two or more locations. |
| OC009 | `dep-vuln` | error | A pinned dependency matches the vendored OSV snapshot. |
| OC010 | `licence` | warn | A manifest declares no licence. |
| OC011 | `secret-pattern` | error | A credential-shaped pattern appears in source. |
| OC012 | `unused-dependency` | warn | A manifest declares a dependency no import record uses. |
| OC013 | `missing-dependency` | warn | An import names a package neither declared nor on the fixed stdlib table. |
| OC014 | `unreachable-statement` | warn | A statement follows a terminator in the same block. |
| OC015 | `self-reference` | warn | A self-assignment or self-equality. |
| OC016 | `duplicate-condition` | warn | An `else if` chain repeats a condition, or two `case` labels carry the same literal. |
| OC017 | `unparenthesized-assignment-condition` | warn | An `if`/`while` condition carries an unparenthesized assignment. |
| OC018 | `insecure-api-call` | error | A call on the fixed per-language insecure-API table. |
| OC019 | `commented-out-code` | warn | A comment's stripped body trial-parses clean and carries code-shaped nodes. |
| OC020 | `stale-doc-param` | warn | A doc block names a parameter the signature does not declare. |
| OC021 | `missing-doc-export` | warn | An exported function or method carries no comment in the gap above it. |
| OC022 | `deep-nesting` | warn | Control-flow nesting depth exceeds its budget inside one function. |
| OC023 | `long-parameter-list` | warn | A function or method declares more parameters than its budget. |
| OC024 | `cognitive-complexity` | warn | Cognitive complexity exceeds its budget. |
| OC025 | `identical-operands` | warn | A relational/logical operator carries identical normalized operands. |
| OC026 | `boolean-ternary` | warn | A ternary returns boolean literals on both branches. |
| OC027 | `literal-condition` | warn | An `if`/`elif` condition is a bare literal. |
| OC028 | `boolean-literal-comparison` | warn | A comparison tests against the `true`/`false` literal. |
| OC029 | `float-equality` | warn | An equality test compares against a float literal. |
| OC030 | `empty-block` | warn | A control-construct body holds no statement and no comment. |
| OC031 | `identical-branches` | warn | An `if` and its `else` branch carry identical body text. |
| OC032 | `switch-default-missing` | warn | A `switch` carries no `default` arm. |
| OC033 | `unused-local` | warn | A local declaration is never mentioned again inside its enclosing definition. |
| OC034 | `shadowed-local` | warn | A nested block declares a name already declared in a strictly-enclosing block. |
| OC035 | `duplicate-import` | warn | The same import/include record appears twice in one file. |
| OC036 | `duplicate-string-literal` | warn | The same literal appears at least `min_count` times at `min_length` chars. |
| OC037 | `proven-null-deref` | warn | A dereference of a local whose last straight-line write is the null fact. |
| OC038 | `dead-store` | warn | A stored value is overwritten before any read. |
| OC039 | `switch-fallthrough` | warn | A switch arm's plain-statement tail lets control reach the next arm. |
| OC040 | `assignment-in-call-arg` | warn | A plain assignment is nested in a call's argument subtree. |
| OC041 | `identifier-convention` | warn | A function name's character shape contradicts the grammar's declared convention. |

## Size and shape

### OC001 · long-function (warn)

**Fact.** The function's canonical definition extent (one span per symbol,
the OBS-2 contract) spans more than `OC001.max_lines` lines (default 60).
The same span feeds OC004, OC007 and coverage composition, so the rules can
never disagree about what "the function" is.

**Boundary.** Prototypes and body-less declarations are surface, not symbols;
they are not measured. Nesting closures count as their own definitions.

**Fix.** Extract cohesive steps into named helpers, or record an explicit
budget in `.omnicheck.json` when the length is intentional.

### OC004 · complex-function (warn)

**Fact.** Cyclomatic complexity — the decision-point count shipped with the
grammar descriptor, plus operator tokens inside binary-expression-shaped
nodes — is above `OC004.max_complexity` (default 15). Without coverage this
is the CRAP proxy; with coverage, OC007 becomes the precision rule.

**Boundary.** The decision-kind table is per grammar and verified against
the vendored `node-types.json`; a construct the grammar does not expose is
not guessed.

**Fix.** Split decision-heavy branches, or raise the budget for generated
code with a comment that explains why.

### OC022 · deep-nesting (warn)

**Fact.** Control-flow nesting depth inside one function exceeds
`OC022.max_depth` (default 4).

**Boundary.** Only control-flow constructs count; closures are their own
function scope. The engine's own dogfood gate holds the legacy budget of 6.

**Fix.** Use guard clauses and early returns; flatten the deepest branch
first.

### OC023 · long-parameter-list (warn)

**Fact.** A function or method declares more than `OC023.max_params`
parameters (default 5).

**Boundary.** Parameters are OC033's neighbor, not its target: OC023 counts
the declaration, OC033 counts later use. The engine's own gate holds 9 under
the legacy preset.

**Fix.** Introduce a parameter object or split the responsibility.

### OC024 · cognitive-complexity (warn)

**Fact.** Cognitive complexity above `OC024.max_complexity` (default 15):
the Sonar increments — +1 base, +nesting for nested control flow, +1 per
`else`/`elif`/`catch`/`||`/`&&` chain break.

**Boundary.** This is the OC004 symmetry, not a duplicate: cyclomatic
complexity counts paths; cognitive complexity counts the reader's nesting
cost.

**Fix.** Prefer early exits and named predicates over nested conditions.

## Comments and docs

### OC002 · todo-comment (info)

**Fact.** A comment carries an open `TODO`, `FIXME` or `HACK` marker.

**Boundary.** Marker detection is comment-text based and case-sensitive to
the documented marker spellings; it does not interpret the surrounding code.

**Fix.** Resolve the marker, or replace it with a tracked issue reference.

### OC019 · commented-out-code (warn)

**Fact.** A comment's stripped body trial-parses clean **and** carries
code-shaped nodes (at least 2 statements or at least 1 declaration).

**Boundary.** The trial parse is the honesty mechanism: prose that happens to
look like code does not fire, and a block that fails to parse is not
classified as code.

**Fix.** Delete the dead code; version control is the archive.

### OC020 · stale-doc-param (warn)

**Fact.** A doc block directly above a function names a parameter the
signature does not declare (`@param`, `:param`, `\param`; Python reads the
docstring).

**Boundary.** Only doc blocks in the gap above the definition are read. The
pack list that ships the rule is in [Pack availability](#pack-availability).

**Fix.** Update or remove the stale parameter entry.

### OC021 · missing-doc-export (warn)

**Fact.** An exported (surface) function or method carries no comment in the
gap above its definition. For Python, the docstring is the doc claim.

**Boundary.** Only surface exports are checked; private/local helpers are
not required to carry public documentation.

**Fix.** Add a short doc comment that states the contract, not the syntax.

## Modules and dependencies

### OC003 · import-cycle (warn)

**Fact.** A strongly connected component of import edges spans more than one
file.

**Boundary.** Only resolved edges inside the analyzed set participate.
External or unresolved specifiers cannot create a cycle claim.

**Fix.** Break the cycle by extracting the shared contract into a third
module.

### OC005 · unused-export (warn)

**Fact.** An export is never referenced by any analyzed import binding.

**Boundary.** Ambiguous import forms fail open (wildcard, dynamic require,
re-export shapes). Go's name-level usage is not modeled, so the verdict set
is honestly empty there. Only imported files are considered.

**Fix.** Remove the export, or add the missing consumer.

### OC006 · unreferenced-module (info)

**Fact.** An analyzed file has no inbound import edges and is claimed by no
entry-point rule.

**Boundary.** Entry claims are pack data: globs plus parse facts such as
`package main`, `fn main`, static `Main`, `main`-definition, top-level
`main`, `@main` and Package.swift targets. A claimed entry point never
fires.

**Fix.** Wire the module into the graph, or delete it if it is dead.

### OC012 · unused-dependency (warn)

**Fact.** A manifest declares a dependency no import record uses.

**Boundary.** Per-ecosystem matching policy: npm `@scope/name` roots, Rust
crate anchors, Ruby require normalization, the PHP PSR-4 bridge. Lock files
never count as declarations. The rule ships only where an honest manifest
mapping exists — ts-js, Rust, Ruby and PHP.

**Fix.** Remove the dependency, or add the import that justifies it.

### OC013 · missing-dependency (warn)

**Fact.** An import names a package neither declared in the manifest nor on
the fixed stdlib table.

**Boundary.** Relative, internal and project-self imports are exempt. The
stdlib table is fixed and shipped; unknown names are not guessed. Same pack
coverage as OC012.

**Fix.** Declare the dependency at a pinned version, or correct the import.

## Duplication

### OC008 · duplicate-code (warn)

**Fact.** A normalized line block (`OC008.min_block`, default 10) appears
verbatim in two or more locations.

**Boundary.** Normalization removes whitespace-only differences; the
lockstep extension is text-verified, so near-matches are not reported as
exact duplicates.

**Fix.** Extract the shared block into one named function.

### OC036 · duplicate-string-literal (warn)

**Fact.** The same string literal appears `OC036.min_count` (default 3) or
more times, each occurrence at least `OC036.min_length` (default 15)
characters.

**Boundary.** Initializer-table elements and concatenation fragments are the
documented data-table boundary; the rule targets repeated prose-like
literals, not table data.

**Fix.** Extract a named constant, unless the repetition is table data.

## Supply chain and security

### OC009 · dep-vuln (error)

**Fact.** A pinned dependency matches the vendored OSV snapshot. Unpinned
requirements are reported at warn; ranges are never guessed.

**Boundary.** The snapshot date is echoed into the report meta. A package
without an exact pin cannot produce an error-severity match.

**Fix.** Upgrade past the affected range, or pin the version explicitly.

### OC010 · licence (warn)

**Fact.** A manifest declares no licence.

**Boundary.** The rule reads the canonical manifest field only; it does not
infer a licence from file headers or repository metadata.

**Fix.** Add the licence field to the manifest.

### OC011 · secret-pattern (error)

**Fact.** A credential-shaped pattern appears in source: AWS `AKIA`, PEM
private keys, GitHub `ghp_`, Slack `xox`; generic secret-name assignments
are warn.

**Boundary.** The pattern table is deterministic and fixed. The rule reports
the shape, not the value; reports never echo the secret.

**Fix.** Revoke the credential and move it to a secret store.

### OC018 · insecure-api-call (error)

**Fact.** A call on the fixed per-language table: `eval`, `new Function`,
weak digests, disabled TLS verification.

**Boundary.** Aliased imports evade the table — the documented absence.
The table is per-language and shipped as data.

**Fix.** Replace the call with a safe API, or document the reviewed
exception.

## Correctness and control flow

### OC014 · unreachable-statement (warn)

**Fact.** A statement follows a terminator (`return`, `break`, `continue`,
`throw`, `goto`, `exit`) in the same block.

**Boundary.** A jump-target label reopens reachability. Nested blocks are
analyzed in their own scope.

**Fix.** Delete the unreachable code, or move it behind the correct control
flow.

### OC015 · self-reference (warn)

**Fact.** A self-assignment (`x = x`) or self-equality (`x == x`).

**Boundary.** The `x != x` NaN idiom is the documented boundary and stays
silent. Equality spellings that are OC025's fact stay out.

**Fix.** Remove the no-op, or use the intended second operand.

### OC016 · duplicate-condition (warn)

**Fact.** An `else if` chain repeats a condition text, or two `case` labels
carry the same literal.

**Boundary.** Comparison is normalized condition text; side-effecting
conditions with different text are not merged.

**Fix.** Merge the branches, or correct the repeated condition.

### OC017 · unparenthesized-assignment-condition (warn)

**Fact.** An `if`/`while` condition carries an unparenthesized assignment.

**Boundary.** Nine packs enable it. Python's walrus, Ruby's idiom and the
compile-error packs are exempt; the pack list is
[below](#pack-availability).

**Fix.** Add the comparison parentheses, or split the assignment out of the
condition.

### OC025 · identical-operands (warn)

**Fact.** A relational/logical operator (`<`, `<=`, `>`, `>=`, `&&`, `||`)
carries identical normalized operands on both sides (`x < x`).

**Boundary.** Equality spellings are OC015's fact. The rule follows
cppcheck's `sameExpressionOnBothSides` and Sonar S1764 lineage.

**Fix.** Correct the operand, or simplify the expression.

### OC026 · boolean-ternary (warn)

**Fact.** A ternary returns boolean literals on both branches
(`c ? true : false`) — the expression IS the condition.

**Boundary.** The `1`/`0` idiom and if-expression languages (Go, Rust,
Ruby, Kotlin, Scala) stay out. ESLint's no-unneeded-ternary is the
reference.

**Fix.** Use the condition directly.

### OC027 · literal-condition (warn)

**Fact.** An `if`/`elif` condition is a bare literal (`if (1)`, `if (true)`) —
the branch is decided at parse time.

**Boundary.** `while (true)` and the C `do-while(0)` macro discipline never
fire. Sonar S2529 is the reference.

**Fix.** Remove the dead branch, or restore the intended condition.

### OC028 · boolean-literal-comparison (warn)

**Fact.** A comparison tests against the `true`/`false` literal (`x == true`) —
the literal side decides nothing.

**Boundary.** `0`/`1` and the identical-operand case stay out. Sonar S1125
is the reference.

**Fix.** Use the expression directly.

### OC029 · float-equality (warn)

**Fact.** An equality test compares against a float literal (`d == 1.5`) —
binary floating point rounds.

**Boundary.** The text shape (`.`/exponent/`f` suffix) is the fact; integers
never fire. Sonar S1244 is the reference.

**Fix.** Compare within an explicit tolerance.

### OC030 · empty-block (warn)

**Fact.** A control-construct body (`if`/`else`/`while`/`for`/`catch`) holds
no statement and no comment.

**Boundary.** A container whose span carries a comment is the declared
intent and stays silent. Switch arms are the fallthrough idiom, not an
empty block.

**Fix.** Add the missing body, or delete the construct.

### OC031 · identical-branches (warn)

**Fact.** An `if` and its `else` branch carry identical body text — the
condition selects nothing.

**Boundary.** The `else if` chain is OC016's fact; Kotlin and Swift name no
alternative field and stay out. Sonar S1871 is the reference.

**Fix.** Collapse the branches, or correct the condition.

### OC032 · switch-default-missing (warn)

**Fact.** A `switch` statement carries no `default` arm.

**Boundary.** Per-grammar default classification: value-field absence, the
`default_case`/`switch_default`/`default_statement` kinds, the childless
Java label, the expression-less C# section. `match`/`case` wildcards and
compiler-exhaustive grammars stay out. Sonar S131 and
`gcc -Wswitch-default` are the references.

**Fix.** Add a `default`, or use an exhaustive construct.

### OC033 · unused-local (warn)

**Fact.** A local declaration's name is never mentioned again inside its
enclosing definition — zero later occurrences, the strongest form of the
fact.

**Boundary.** Parameters are OC023's neighbor, not this rule's target.
Overflow functions skip whole rather than producing a partial claim. Sonar
S1481 is the reference.

**Fix.** Remove the local, or use it.

### OC034 · shadowed-local (warn)

**Fact.** A name declared in a nested block is already declared in a
strictly-enclosing block of the same definition.

**Boundary.** C/C++ disable it (the reused loop-index idiom); Python, Ruby
and PHP disable it because their nested-block assignment rebinds and they
have no block scoping. Sonar S1117 is the reference.

**Fix.** Rename the inner binding.

### OC035 · duplicate-import (warn)

**Fact.** The same import/include record appears twice in one file,
whitespace-normalized, anchored at the second occurrence.

**Boundary.** The C/C++ packs disable it (the X-macro re-include boundary);
Ruby's `require` is a call and has no named import kind.

**Fix.** Remove the duplicate record.

### OC037 · proven-null-deref (warn)

**Fact.** A dereference of a local whose last straight-line write is the
null fact (the Infer null-deref family).

**Boundary.** The proof survives reads and dies on any other write, `&addr`
or `x++`; `sizeof` operands are unevaluated (ISO C 6.5.3.4). Alternative
arms, loop entries and jump targets void the proof conservatively.

**Fix.** Guard the dereference, or assign a non-null value on every path.

### OC038 · dead-store (warn)

**Fact.** A stored value (plain assignment or declaration initializer) is
overwritten before any read.

**Boundary.** Reads include compound assignments and increments. Alternative
arms, loop entries, jump targets and undeclared (global/param) targets stay
out of the proof — a missed finding, never a wrong one. Sonar S1854 is the
reference.

**Fix.** Remove the dead store, or use the value.

### OC039 · switch-fallthrough (warn)

**Fact.** A switch arm whose last statement is a plain statement — control
provably reaches the next arm.

**Boundary.** The stacked-case idiom, the fallthrough doc-comment and
control-construct tails stay silent. The suppression window spans the arm
through the next label, the conventional comment placement. Sonar S131 is
the reference.

**Fix.** Add a terminator, or document the intentional fallthrough.

### OC040 · assignment-in-call-arg (warn)

**Fact.** A plain assignment is nested in a call's argument subtree
(MISRA C 2012 Rule 13.4, Sonar S1121).

**Boundary.** Python's kwarg/walrus shapes are the documented absence; the
Ruby pack disables the rule.

**Fix.** Split the assignment out of the call.

## Naming and conventions

### OC041 · identifier-convention (warn)

**Fact.** A function name's character shape contradicts the grammar's
declared convention — the char-class classifier, with the accepted set
carrying the constructor/export idioms.

**Boundary.** `OC041.function_shape` overrides the accepted shape. The
classifier is lexical, not a style opinion; it does not rename anything.

**Fix.** Rename to the project's declared convention, or set the explicit
shape budget.

## Configuration keys

| Key | Default | Rule | Meaning |
| --- | ---: | --- | --- |
| `OC001.max_lines` | `60` | OC001 | long-function span threshold |
| `OC004.max_complexity` | `15` | OC004 | cyclomatic-complexity threshold |
| `OC007.max_crap` | `30` | OC007 | CRAP hotspot threshold (coverage-sensitive) |
| `OC008.min_block` | `10` | OC008 | minimum normalized block for duplicate-code |
| `OC022.max_depth` | `4` | OC022 | control-flow nesting-depth threshold |
| `OC023.max_params` | `5` | OC023 | parameter-list threshold |
| `OC024.max_complexity` | `15` | OC024 | cognitive-complexity threshold |
| `OC036.min_count` | `3` | OC036 | minimum occurrences of a duplicated literal |
| `OC036.min_length` | `15` | OC036 | minimum length of a duplicated literal |
| `OC041.function_shape` | pack shape | OC041 | accepted function-name character shape |

Set keys with `--config K=V` (repeatable) or in `.omnicheck.json`. The
explicit command line always wins over the project config. `oc init` writes
the pinned preset budgets:

| Preset | OC001 | OC022 | OC023 | OC024 | Intent |
| --- | ---: | ---: | ---: | ---: | --- |
| `strict` | 30 | 3 | 4 | 10 | tightest budget for new code |
| `balanced` | 80 | 4 | 5 | 15 | the shipped starting point |
| `legacy` | default | 6 | 9 | 32 | the engine's own dogfood policies |

## Pack availability

Every pack enables the OC001–OC011 core set. The rules with documented
per-pack exclusions are listed here; the authoritative machine-readable list
is each `packs/<id>/pack.json` `enabled_passes` array.

| Rule | Packs where it is disabled | Why (documented boundary) |
| --- | --- | --- |
| OC012 / OC013 | c, cpp, csharp, go, java, kotlin, python, scala, swift, tsx, typescript | No honest manifest mapping in v1 (the dependency pair ships only for ts-js, rust, ruby, php) |
| OC017 | kotlin, python, ruby, rust, scala, swift | Walrus/idiom/compile-error shapes cannot express the construct safely |
| OC020 | csharp, go, kotlin, ruby, rust, scala, swift | The pack's syntax table carries no `paramlist` kind; the table absence is the contract |
| OC031 | kotlin, swift | The grammar names no alternative field |
| OC032 | kotlin, python, ruby, rust, scala, swift | `match`/`case`/`when` default semantics differ from the C-family switch; deferred, not guessed |
| OC034 | c, cpp, php, python, ruby | Reused loop-index idiom (c/cpp); nested-block assignment rebinds, no block scoping (php/python/ruby) |
| OC035 | c, cpp, ruby | X-macro re-include boundary (c/cpp); require is a call, no named import kind (ruby) |
| OC039 | go, kotlin, python, ruby, rust, scala, swift | Explicit `fallthrough` statement (go); match/case/when/switch-entry defaults differ (the other six) |
| OC040 | python, ruby | Python kwarg/walrus shapes are the documented absence; ruby disables the rule |

The remaining rules run on all fifteen packs. The pack data also carries the
enabled-pass count per language; see
[docs/LANGUAGE_PACKS.md](LANGUAGE_PACKS.md#enabled-passes-per-pack).

## References

- `docs/ARCHITECTURE.md` — the engineering contract and the derived rule
  table used by the docs gate.
- [docs/LANGUAGE_PACKS.md](LANGUAGE_PACKS.md) — the 15-language capability
  matrix and per-language contracts.
- [docs/OMNIDECIDE.md](OMNIDECIDE.md) — the rank-only triage sidecar and the
  decision ledger.
- `oc explain <ID>` — the pinned rule card (what / why / how to fix), also
  available as JSON.
