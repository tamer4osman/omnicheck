# SPRINT-30 — the improvement loop opens: rule breadth, tier 1 (OC025–OC036)

The adoption surface shipped (SPRINT-29); what limits adoption now is **rule
breadth** — SonarQube/cppcheck/clang-tidy ship hundreds of checks, OmniCheck
24. This sprint opens the loop that closes that gap, without ever leaving the
project's category of one: **every finding is a provable syntax fact**.

The thesis of the sprint is the kernel moat. Competitors can copy a rule
list; they cannot copy what every OmniCheck rule inherits **by construction**:

1. **Fingerprint identity** — every finding carries `omniCheckFingerprint/v1`
   into SARIF `partialFingerprints`, the baseline ratchet, and the spine.
2. **The baseline ratchet** — `oc check --baseline` annotates, gate check #5
   fails on any NEW finding beyond the pinned set.
3. **Dismissal receipts** — `oc suppress add` pins a receipt; `oc gate`
   verifies, pin replay (`--all`) re-proves it byte-stably.
4. **The brain advisory** — dual-granularity (message-keyed + fingerprint-keyed)
   classification rides any finding automatically.
5. **Roadmap fusion** — severity × churn × brain over any finding.
6. **The gate evidence ledger** — `omnicheck.evidence/v0` self-attests the
   double-run determinism that covers every rule in the registry.

SonarQube, cppcheck and clang-tidy offer none of these for ANY of their
rules. That asymmetry is the sprint's product: **rule breadth rides the
channels competitors do not have.**

## Non-negotiable guardrails (inherited, restated per wave)

- **Fact-only findings.** A rule may fire only where the parse tree itself
  proves the claim (identical operand text, a literal in a condition, a
  declaration whose name is never mentioned again). No dataflow
  speculation, no "possible null dereference", no statistical or entropy
  heuristics, no regex matching. The deferred dataflow tier is spec'd, not
  guessed (see "the deferred tier").
- No wall-clock anywhere; byte-deterministic double-run proof is a per-wave
  gate.
- Without the new rules the engine's output is unchanged — the oracle
  (OC001–OC024) must stay byte-identical; new ids append OC025–OC036 in
  registry order.
- Self-scan stays 0 error / 0 warning / 0 parse error at the recorded
  policies; where a new rule honestly fires on the engine itself, the engine
  is fixed (the dogfood loop is the sprint's own medicine) — never a
  finding-fudge.
- Functions ≤60 lines, complexity/cognitive at the recorded budgets; the
  gate polices every new pass file.
- Every grammar-table entry is verified against the vendored
  `node-types.json` (`scripts/verify_syn_tables.py` — extended with the new
  columns); a kind a grammar cannot express is a documented table ABSENCE,
  never a guess.

## The 12 rules (OC025–OC036), tiered

Registry order = id order; severity = warn (the shape-pass convention;
`syn_finding` pins it); budgets are engine-wide config keys with
registry defaults.

### Tier C — comparison / identity facts (W3)

- **OC025 identical-operands** (`identical-operands`): a binary comparison
  or logical operator (`==`, `!=`, `<`, `<=`, `>`, `>=`, `&&`, `||`) whose
  two operands carry identical normalized text. Grounded in cppcheck
  `sameExpressionOnBothSides`, clang-tidy `misc-redundant-expression`,
  Sonar RSPEC-1764 (S1764 identical operands). Boundaries: operands are
  paren-stripped, whitespace-normalized; `a[i] == a[i]` fires (the
  duplicate evaluation is itself the fact); one-operand forms (`-x`) and
  arithmetic operators never fire (doubling is meaningful).
- **OC026 self-assignment** (`self-assignment`): a plain `=` whose LHS and
  RHS normalized text are identical (`x = x`). cppcheck `selfAssignment`,
  Sonar S1656. Compound forms (`x += x`) never fire (doubling), `x == x`
  belongs to OC025.
- **OC027 literal-condition** (`literal-condition`): an `if` (and
  `elif`/`elseif` link) whose condition is a bare literal (`true`, `false`,
  `0`, `1`, a string) — the branch is decided at parse time. Sonar S2529 /
  cppcheck `sameConditionIfAlwaysTrueFalse`. Boundaries: `while`
  conditions NEVER fire (`while (true)` is the idiom, `do…while(0)` is THE
  C macro discipline); ternaries never fire (macro parameter spelling);
  paren-stripped before classification.
- **OC028 boolean-literal-comparison** (`boolean-literal-comparison`): a
  comparison whose one side is the literal `true`/`false` (`x == true`,
  `x != false`, `===`/`!==` too). Sonar S1125, ESLint `no-bool-compare`.
  Boundaries: the `true`/`false`/`TRUE`/`FALSE` spellings per grammar's
  literal set; `0`/`1` stay out (C pointer/bitmap idiom).
- **OC029 float-equality** (`float-equality`): a comparison (`==`, `!=`)
  whose one side is a float literal (the literal TEXT contains `.`
  or an exponent). Sonar S1244 (floating point equality). Boundaries:
  integer literals never fire; the fact is the literal's shape — the
  message quotes the exact text.

### Tier S — structure facts (W4)

- **OC030 empty-block** (`empty-block`): a `then`/`else`/loop body/catch
  body whose statement block holds no statement AND no comment (the
  comment-awareness is the `ctx->doc` channel — a documented-empty block is
  a declared intent, cppcheck-style `// empty` stays silent). Sonar S108,
  cppcheck `elseBranchEmpty`. Boundaries: switch arms are excluded
  (fallthrough idiom), `for(;;)` init/update slots are not bodies.
- **OC031 identical-branches** (`identical-branches`): an `if`/`else` pair
  whose two body blocks carry identical normalized source text. Sonar
  S1871 / clang-tidy's duplicate-branch family. Boundaries: text compared
  whitespace-trimmed after paren-stripping of the whole block span;
  single-statement (no-brace) branches compare their statement text.
- **OC032 switch-default-missing** (`switch-default-missing`): a switch
  statement with no default arm. Sonar S131 (`switch` should end with
  `default`), gcc `-Wswitch-default`. Boundaries: per-grammar switch/arm
  table rows (C `case_statement` with/without value; Go/Java/C#/TS/JS/PHP
  `switch_case`/`default` shapes); a grammar without a switch node kind is
  a table absence.

### Tier F — scope and file facts (W5)

- **OC033 unused-local** (`unused-local`): a local declaration whose name
  is never mentioned again inside its enclosing definition (the strongest
  form: zero later occurrences — never a guess about reads vs writes).
  Sonar S1481 / cppcheck `unusedVariable`. Boundaries: the enclosing
  definition's own subtree only (nested named definitions are separate
  scopes, the `syn_walk_depth` boundary); parameters are out of scope
  (OC023's neighbor, not this rule); declaration kinds per grammar
  (`declaration`, `variable_declarator`, python assignment targets).
- **OC034 shadowed-local** (`shadowed-local`): a name declared inside a
  nested block of a definition that is already declared in the same
  definition's outer scope. Sonar S1117, tslint `no-shadowed-variable`,
  cppcheck `shadowVariable`. Boundaries: same-definition only (a parameter
  shadowing a global is the caller's idiom, not this rule); the innermost
  duplicate fires, anchored at the inner declaration.
- **OC035 duplicate-import** (`duplicate-import`): the same import/include
  text recorded twice in one file (normalized: the import node's text
  trimmed). Sonar S1123/`no-duplicate-imports` family, cppcheck
  `duplicateInclude`. Boundaries: **c and cpp packs disable this rule** —
  the C re-include idiom (X-macros, guard hygiene) is a recorded pack
  boundary; every other pack enables it.
- **OC036 duplicate-string-literal** (`duplicate-string-literal`): the same
  string literal (text-normalized) appearing `OC036.min_count` (default 3)
  or more times in one file, each occurrence at least `OC036.min_length`
  (default 15) chars. Sonar S1192 (published thresholds: min chars 5,
  threshold 3 — the engine defaults to the noise-safe 15/3; the budgets
  are the same knobs). Boundaries: fire ONCE per file per literal, anchored
  at the second occurrence (the point where deduplication becomes
  actionable); docstrings/comments are invisible (they are not string
  nodes in the syn walk).

## The kernel proof (a wave gate, not prose)

W3 ships a kernel-proof fixture: a planted OC025 finding in a scratch scan
must (a) carry a stable fingerprint across two runs, (b) pin a dismissal
receipt via `oc suppress add` and replay byte-stably (`oc spine replay
--all`), (c) annotate `baseline:true` through `oc check --baseline` and gate
through check #5 as NEW when unpinned, (d) appear as a roadmap fused row
(`oc roadmap --report`), and (e) carry `partialFingerprints` in the SARIF
render. Every later rule inherits all five by construction — the proof runs
once against the generic channels, and the registry-level determinism gate
re-proves it for every wave.

## Waves and gates

- **W1** — this spec (committed first; the loop's charter).
- **W2** — Tier C: OC025–OC029 passes + `binops`/`literals` table columns +
  verifier extension + 15-pack enablement + 12 cards (Tier C first) +
  fixtures + tests + kernel proof + dogfood fixes; full gate; commit.
- **W3** — Tier S: OC030–OC032 + `blocks2`/`switches` table columns +
  fixtures + tests + dogfood; full gate; commit.
- **W4** — Tier F: OC033–OC036 + `decls`/`idents`/`imports2`/`strings`
  columns + OC036 budgets (registry defaults + config plumbing) + fixtures +
  tests + dogfood; full gate; commit.
- **W5** — the release ritual: remaining 12 cards complete, README rules
  table + command docs, ARCHITECTURE rows, docs audit extension, version
  0.4.0 → 0.5.0, CHANGELOG.md; full gate; commit.
- **W6** — final gate + sprint archive (tar.gz + sha256 + bundle), verified.

Per-wave gate (all green before any commit): build + ctest (all tests) +
double-run byte self-scan at the recorded policies + `oc gate` exit 0 with
`omnicheck.evidence/v0` + docs audit + `verify_syn_tables.py`.

## The deferred tier (spec'd, not shipped — the loop's next sprints)

These competitor capabilities are real and named, and they are NOT here
because fact-only rules cannot prove them without a new engine tier:

- **Dataflow / proven-state tier (SPRINT-31 candidates)**: proven-null
  straight-line dereference (a local's last same-block write is the null
  literal, then a member access — provable within one statement list, the
  Infer/null-deref family), dead stores (written-then-overwritten without
  read in straight-line scope), switch fallthrough with doc-comment
  suppression (`/* fall through */`), assignment-in-call-argument.
- **Naming/config tier (SPRINT-32 candidates)**: convention packs
  (deterministic identifier-shape checks per named convention), per-pack
  naming budgets.
- **Not ever**: autofix engines, incremental caching, ML/statistical
  classifiers, regex/entropy security heuristics. The category of one is
  the point.
