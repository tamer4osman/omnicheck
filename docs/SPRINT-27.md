# SPRINT-27 — the deterministic thirteen (OC012–OC024): the engine goes 11 → 24

Series state at open: SPRINT-26 closed with the self-scan gate GREEN
(zero errors, zero warnings, zero parse errors; 46 info triage
candidates) and wired into CI as a required job. This sprint is the
project's upgrade wave: **thirteen new deterministic analyses**, all
built on facts the engine already produces or stores in existing
seams (the vendored tree-sitter ASTs for all 15 languages, the raw
import-record channel, the supply manifest readers, the in-memory path
index, the per-language comment extraction that already lands in the
graph doc). No new dependencies, no nondeterminism. Builder-check
verdict: READY-WITH-FIXES — every correction below is folded in
(docs/SPRINT-27.md is the corrected revision).

## 1. Intent and the why

The tool's trust contract is determinism: every finding is
reproducible byte-for-byte, every verdict is a parse fact or a fixed
table, nothing is guessed. The eleven shipped rules cover size,
complexity, duplication, structure, surface, coverage and the supply
tier. The space left open — and demanded by every developer adopting a
linter — is the bug-shape and hygiene tier: the dead dependency in the
manifest, the statement after `return`, the disabled TLS check, the
commented-out code, the doc comment that lies about its own signature.
All of it is deterministic by construction. The sprint adds that tier
under one discipline: **the engine ships every rule it enforces on
itself — all thirteen run on OmniCheck's own tree, at full severity,
with the gate green** (the adopter decision: everything warn/error,
self-scan cleaned under all of them, all 15 packs).

## 2. Goals, non-goals, anti-goals

**Goals:** thirteen new rules (OC012–OC024); every pack enabled per the
matrix below; the self-scan gate green under the full 24-rule set; the
regression oracle maintained for the existing eleven; tests and
fixtures for every rule; docs swept (README, ARCHITECTURE, LANGUAGES,
pack notes).

**Non-goals:** no dataflow/taint analysis (path-sensitivity is not
deterministic enough to pin byte-for-byte); no regex or entropy
heuristics (the OC011 boundary holds); no statistical or majority-vote
rules (naming-style detection stays out); no new CLI subcommands; no
grammar re-vendoring; no version bump (release decision stays with the
maintainer).

**Anti-goals (failure modes this sprint must not create):** a rule that
fires on OmniCheck's own tree at the close (the gate would go red —
every rule lands cleaned); a rule whose findings differ between two
runs of the same input (determinism is the product); a rule whose
severity is softened to keep the gate green instead of cleaning the
tree (the honesty contract).

## 3. The thirteen (the contract table)

| ID | Name | Severity | Fires when | Languages |
| --- | --- | --- | --- | --- |
| OC012 | unused-dependency | warn | a manifest declares a dependency and ZERO import records in the analyzed set name its root (the per-ecosystem matching policy, section 4) | ts-js, rust, ruby, php (the four packs with an honest mapping) |
| OC013 | missing-dependency | warn | an import record's root names a package that is neither declared in the ecosystem's manifest, nor on the language's fixed stdlib table, nor relative, nor the project's own name (read from package.json/composer.json `name`) | the same four |
| OC014 | unreachable-statement | warn | a statement in a block follows a terminator (`return`/`break`/`continue`/`throw`/`panic`/`exit`) in the same block | all 15 |
| OC015 | self-reference | warn | `x = x` self-assignment (normalized operand text); self-`==` comparison (`x == x`, always true, pointless). `x != x` is EXCLUDED — the C NaN idiom is documented as the boundary | all 15 with assignment/comparison nodes |
| OC016 | duplicate-condition | warn | an `else if` chain repeats a syntactically identical condition text; two `case` labels with identical literal values in one switch | all 15 |
| OC017 | unparenthesized-assignment-condition | warn | an `if`/`while` condition contains an assignment node NOT wrapped in parentheses (the gcc -Wparentheses discipline: parenthesized assignment is the declared intent and never fires) | c, cpp, javascript, typescript, tsx, go, java, php, csharp (nine packs); python (walrus is intentional), ruby (idiomatic), rust/kotlin/swift/scala (the construct is a compile error there) excluded |
| OC018 | insecure-api-call | error | a call name on the language's fixed table (`eval`, `new Function`, weak digests by string argument) or a fixed literal pair (`rejectUnauthorized: false`, `InsecureSkipVerify: true`, `verify=False`) | all 15 with applicable entries |
| OC019 | commented-out-code | warn | a comment's text — delimiters and line prefixes stripped — trial-parses under the pack grammar with ZERO error/missing nodes AND the tree carries >= 2 statement-kind nodes or >= 1 declaration-kind node (the declaration-kind table is per language, fixed in the pass) | all 15 |
| OC020 | stale-doc-param | warn | a doc block directly above a function names a parameter (`@param X`, `:param X:`, `\param X`) that the signature does not declare | js/ts/tsx, java, php, python, c/cpp |
| OC021 | missing-doc-export | warn | an exported (surface) function or method carries no comment in the gap above its definition | all 15 |
| OC022 | deep-nesting | warn | control-flow nesting depth exceeds `OC022.max_depth` (default 4) inside one function | all 15 |
| OC023 | long-parameter-list | warn | a function/method declares more than `OC023.max_params` parameters (default 5) | all 15 |
| OC024 | cognitive-complexity | warn | a function's cognitive complexity (Sonar increments: +1 base, +nesting for nested control flow, +1 per `else`/`elif`/`catch`/`else if`/`||`/`&&` chain break) exceeds `OC024.max_complexity` (default 15, the OC004 symmetry) | all 15 |

Thresholds follow the existing `oc_config_get_int` pattern
(`OC001.max_lines` precedent); each pass carries its own fallback.
Severity is fixed by the registry (the adopter decision: everything
warn/error — no info tier in this wave).

## 4. Approaches considered (and the picks)

**Rule granularity.** (a) Thirteen granular rule IDs, one pass file
each — per-rule severity, config key, triage fingerprint and pack
enablement. (b) Six family-mega-rules with a kind label folded into the
fingerprint. PICKED (a): the repo's contract granularity (OC001 vs
OC004 are separate for exactly this reason), and pack enablement needs
per-rule rows anyway.

**Where OC019 parses comments.** (a) Parser-seam trial parse, a sibling
of `oc_parser_sniff_header`: fresh standalone parser +
`oc_ts_language_for(grammar)` + parse-string into a scratch tree + a
bounded walk for error/missing nodes and the stmt/decl count — the
graph is never touched. (b) The pass calls the parser itself — breaks
the pass-purity contract. (c) Token-shape heuristics on comment text —
violates the determinism discipline. PICKED (a); the per-file
(comment, clean-parse?, stmt/decl count) facts are recorded in the
parse loop and attached to `oc_pass_ctx` like `ctx.dup`/`ctx.surface`
(an established pattern; a new ctx field + scan wiring — named here as
real work, not "nothing new").

**The dependency-name matching policy (the W1 keystone).** A manifest
dependency is USED when an import record names it under the
ecosystem's deterministic rule: npm — exact root match with the
`@scope/name` two-segment rule (deep imports `'pkg/sub'` root `pkg`);
rust — exact crate anchor from the use-tree; ruby — require root with
dash/underscore normalization; php — the PSR-4 prefix bridge recorded
in the SAME composer.json (the v1-php use-channel already reads it).
Python and java are EXCLUDED: the PyPI distribution name has no
deterministic import mapping (`PyYAML` imports as `yaml`,
`opencv-python` as `cv2` — a fixed rename table cannot be complete)
and pom.xml's reversed-domain import space has no honest bridge. Both
keep OC009/OC010 and carry the documented boundary in the pack notes
(the Gemfile-decoy discipline: no fabricated matching). Lock files
(`Cargo.lock`, `Gemfile.lock`, `composer.lock`) never contribute
declarations — transitive by definition.

**The declared-name widening (OC009 output stays identical).** The npm
and composer readers today record only exact-pin specs
(`supply.c:189`, `supply.c:2360`): a `"lodash": "^4.17.0"` declaration
is invisible, which would make OC012/OC013 lie both ways. PICKED: the
readers widen to record every dependency NAME with a `pinned` flag;
OC009's matcher keeps its exact-pin filter (its findings are
oracle-covered, see section 7) and OC010 is untouched; package.json
and composer.json gain a `name`-field read for the project-self
exemption.

**OC013's "not declared" boundary.** Fixed per-language
stdlib/builtin tables (node:fs, os.path, java.lang, fmt, ...) —
without them every `import os` becomes a false missing-dependency; the
fixed-table discipline is the project's own (OC011 precedent).

## 5. The pack matrix

- OC012/OC013: **four packs** — ts-js (package.json; the manifest-pass
  owner of the npm ecosystem — typescript/tsx stay grammar-variant
  packs whose import records feed the used-check without owning
  findings), rust (Cargo.toml), ruby (Gemfile), php (composer.json).
  java/python/c/go/csharp/kotlin/swift/scala: disabled in v1 with the
  documented boundary.
- OC017: the nine packs named in the table.
- OC018: table entries per language; a pack with an empty table runs
  nothing (the honest empty tier) — C/C++ carry the weak-digest and
  `CURLOPT_SSL_VERIFYPEER, 0` entries only.
- OC014/OC015/OC016/OC019/OC020/OC021/OC022/OC023/OC024: all 15 packs.
- The go pack has a real supply tier (go.mod, OC009/OC010) but the
  resolver contract "go.mod is never read" means no import mapping —
  OC012/13 disabled for go with THAT reason stated.
- Every pack's `notes` line updates from "all eleven passes" to the
  honest count; `enabled_passes` carries exactly the matrix above.

## 6. The per-language table policy

Each pass carries per-language node-name tables (terminator nodes,
assignment nodes, condition fields, parameter fields, declaration
kinds, doc-comment shapes). Every table entry is verified against the
vendored grammar's `node-types.json` at implementation time — the
grammar pin is the source of truth, never memory. A language whose
grammar cannot express a shape gets a documented table absence, never a
guess. The comment-node input is already wired: `oc_lang_desc.q_comments`
extracts comments per file into the graph doc (the shared
`(comment) @comment` query with the java/rust/kotlin/swift/scala
overrides); the OC019–21 comment set is EXACTLY that query's output —
`html_comment` (js/ts/tsx) and rust's doc-marker kinds are outside it
by construction, stated here as the deliberate boundary. The
doc-comment conventions for OC020/21 (JSDoc `/** */`, Javadoc, `///`
doc lines, Python docstring statements, `=begin`, `<summary>` XML docs)
are fixed per language in the same tables.

## 7. The oracle, modified

SPRINT-26's oracle (examples output byte-identical) deliberately breaks
this sprint: new rules CHANGE output. The replacement protocol, per
batch: (1) the examples corpus scan filtered to OC001–OC011 is
byte-identical pre/post batch (the eleven existing rules never move —
including OC009 after the declared-name widening); (2) new-rule
findings appear only under the new IDs; (3) `ctest` green after every
batch; (4) the self-scan double-run byte-identical (determinism); (5)
at the close, the full self-scan — now 24 rules — is clean: zero
errors, zero warnings, zero parse errors, exit 0 under
`--fail-on warn`.

## 8. The waves (each lands green before the next)

| Wave | Scope | Self-scan cleanup expected |
| --- | --- | --- |
| W1 | registry plumbing (13 pass skeletons, `OC_PASS_COUNT` 11→24, severities, config keys) + the W1 keystone: manifest-pass routing extension (crates→rust, packagist→php; npm stays ts-js) + the OC009/OC010 ID-filter opening in `scan.c` + the raw-import-record channel into the pass ctx + the declared-name widening + the four-pack OC012/OC013 passes + stdlib tables | npm/ wrapper manifest audit (likely zero or a removed dep) |
| W2 | OC014 + OC015 + OC016 + OC017 (the bug shapes) | near zero (the tree is gcc -Wall clean); the parenthesization boundary keeps the C idioms safe |
| W3 | OC018 (the insecure tables) | zero expected |
| W4 | OC019 (the trial-parse seam + fact channel) | unknown until first scan — prose comments error under parse and pass; risk: code-shaped prose in scratch comments; cleaned by rewording, never by deleting history |
| W5 | OC020 + OC021 (doc facts) + the doc sweep — the bulk of the sprint's cleanup, split W5a/W5b if needed; the gate goes green only when the last doc comment lands | **197 exported functions without doc comments** (of 221 exports, measured) — all of it genuine documentation work |
| W6 | OC022 + OC023 + OC024 (design size) | threshold-driven refactors (nesting ladders, long parameter lists, high-cognitive functions the OC004 discipline could not see) |
| W7 | docs sweep (README rule table + badges, ARCHITECTURE registry + module rows, LANGUAGES adoption rows, pack notes), final gate, archives re-exported | — |

## 9. The fixture matrix (honest sizing)

Every new rule pins at least three languages (one C-family, one
brace-curly script, one indent or exotic pack) with positive AND
negative fixtures (the negative proves the boundary: parenthesized
assignment, `x != x`, stdlib import, prose comment, documented export).
OC012/OC013 pin every enabled pack (four, used / unused / missing /
stdlib-exempt four ways) plus the routing table pins (a Cargo.toml
finds the rust pack; a composer.json finds the php pack). OC020 pins
the stale and the honest doc; OC021 pins the missing and the present
doc. Fixtures follow the existing per-language fixture layout and the
count-pinning gate convention.

## 10. What's left to the builder (the full seam list)

The per-language table entries (verified against node-types.json per
language, per rule); the exact cleanup wording for the 197 doc
comments; any threshold refactors W6 uncovers. The named seams a
builder touches, all existing: `src/pass.c` `BUILTIN_PASSES[]` +
`src/passes/passes.h` externs + `OC_PASS_COUNT` (pass.h:68, keyed by
tests/test_passes.c); the manifest-pass routing table and the
OC009/OC010 ID filter (`scan.c:527-538`) opened to OC012/OC013 with the
new eco routes; the raw-import-record channel
(`oc_pass_ctx` field, fed from the records collected in `scan.c`,
per-ecosystem filtered); the npm/composer reader widening
(`supply.c:189`, `supply.c:2360`) + the `name` field; the trial-parse
seam beside `oc_parser_sniff_header` (`parser_ts.c:7066-7100`, via
`oc_ts_language_for`); `oc_config_get_int` thresholds; the
comment-fact channel (`ctx` field from the q_comments extraction).
Report/JSON/diff/triage/fingerprint machinery is fully generic over
rule IDs (builder-checked) — nothing new is invented there. The CI job
stays as SPRINT-26 wired it: the gate tightens automatically because
the scan now carries 24 rules.
