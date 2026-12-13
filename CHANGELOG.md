# Changelog

All notable changes to OmniCheck are documented here. The format follows
Keep a Changelog; the project does not do silent releases — every entry
below corresponds to committed, gated waves (see `docs/SPRINT-*.md`).

## [0.7.0] — the naming tier (the loop's third sprint)

The registry reaches 41 rules. OC041 identifier-convention brings
Sonar S100's surface into the deterministic camp: the shape is a
five-test char-class function of the name text (never a regex engine),
the convention is the grammar row's accepted shape set — a table fact
carrying the ecosystem norm with its idioms (the go exported symbol is
upper-first, the java/c-sharp constructor rides the class name, the
React function component is the js pascal idiom) — and the
`OC041.function_shape` budget is the named-convention override the
fail-loud validator knows. The anchor rides the pack's own symbol
discipline (the graph's function nodes): zero new grammar extraction.

### Changed — the dogfood ledger

- The first shape_accepted read past the row's NULL terminator (a
  segfault the naming fixture caught immediately); the go_resolver
  corpus's single-letter exports (`A`, `B`, `L`, `U`) caught the go
  row missing the upper shape — both fixed before any gate run.
- The dogfood gate caught the tier's own code twice: name_shape at
  complexity 21 / cognitive 35 (split into name_flags + the class
  ladder) and run_ident_convention at 18 (split into
  check_function_name + read_shape_budget).
- The examples corpus scans clean under OC041 (the shipped demos
  already comply); the grammar tables grew the fncshapes column
  (926 entries verified).

## [0.6.0] — the proven-state tier (the loop's second sprint)

The state machine joins the registry. Four rules (OC037–OC040) fire on
facts the parse tree proves about ORDER — a straight-line walk per
function whose every transition is a node the tree shows — plus the
fail-loud fix the SPRINT-29 re-verification reported as the engine's
one rough edge.

### Added — the proven-state tier (SPRINT-31)

- **OC037 proven-null-deref**: a dereference of a local whose last
  straight-line write is the null fact (the Infer null-deref family,
  cppcheck nullPointer). The proof survives reads (they never change
  the value) and dies on any other write, compound assignment,
  `&addr` or `x++`; the C family accepts the NULL/nullptr spellings
  (ISO C 7.19); `sizeof` operands are unevaluated (ISO C 6.5.3.4);
  alternative arms and loop entries void the proof conservatively.
- **OC038 dead-store**: a stored value overwritten before any read
  (Sonar S1854, clang dead-stores). The v1 proof covers declared
  locals only — the fail-safe direction for globals and parameters
  the tree cannot attribute; arms, loop entries and jump targets
  stay out of the fire.
- **OC039 switch-fallthrough**: a switch arm whose plain-statement
  tail lets control provably reach the next arm (Sonar S131, cppcheck
  switchCaseFallthrough, clang -Wimplicit-fallthrough). The
  suppression window spans the arm through the next label (the
  conventional comment placement); stacked cases, terminator tails
  and control-construct tails stay silent.
- **OC040 assignment-in-call-arg**: a plain assignment nested in a
  call's argument subtree (MISRA C 2012 Rule 13.4, Sonar S1121); the
  python kwarg/walrus shapes are the documented absence and the ruby
  pack disables the rule (the recorded idiom boundary).

### Changed — the honest opener + the dogfood ledger

- **The fail-loud config validator** (the sprint's opening wave): the
  registry now owns a budget table and `oc_config_validate` refuses
  loud (exit 2, the key named) any `--config` or `.omnicheck.json`
  policy entry whose rule prefix is not a registered id or whose
  suffix is not one of that pass's budgets — the OC999.x rough edge
  the SPRINT-29 re-verification reported is closed.
- The gate caught the engine itself across the sprint: the if/else-if
  ALTERNATIVE chains that read like straight-line overwrites (the
  machine grew arm frames, the arms column, the loop-entry contract
  and the jump-target reset from every false positive), the six
  err-frame/stack `= NULL` initializers overwritten before any read,
  compat's and mutate's dead `rc` inits, dup's dead `off` init, and
  the dangling stack-buffer symbol the first dead-store callback
  passed to its finding (the arena owns it now). The machine's own
  helpers were caught four times by the size gates (complexity 44,
  27, 21, 20) and landed as the per-family write-fact helpers, the
  shared recorder and the gate/descend split.
- The grammar tables grew the flow columns (members/nulls/loops/arms/
  fallarms/trycatch/calls/arglists — 884 entries verified); the
  verifier parses the identifier-spelling text facts (ISO C 7.19's
  NULL/nullptr) separately from the kinds.

## [0.5.0] — the rule-breadth tier (the improvement loop opens)

The kernel is the moat; this release closes the rule-count gap that kept
it from mattering day one. Twelve new fact-only rules (OC025–OC036) join
the registry in three tiers, every one grounded in a named competitor
check (Sonar RSPEC, cppcheck, clang-tidy, ESLint) and every one firing
only where the parse tree itself proves the claim. Every new rule
inherits the full kernel contract by construction — fingerprint identity,
the baseline ratchet, dismissal receipts, the brain advisory, roadmap
fusion, the gate evidence ledger — and the sprint's wave gate PROVED it
observably on a planted finding (the five-channel kernel proof in
test_sprint30).

### Added — the comparison tier (OC025–OC029)

- **OC025 identical-operands**: `x < x`, `x && x` — the relational and
  logical operators carry identical normalized operands (cppcheck
  sameExpressionOnBothSides, Sonar S1764); the equality spellings stay
  OC015's.
- **OC026 boolean-ternary**: `c ? true : false` — the expression IS the
  condition (ESLint no-unneeded-ternary); the `1`/`0` idiom stays out.
- **OC027 literal-condition**: `if (1)` — the branch is decided at parse
  time (Sonar S2529); `while (true)` and the C `do-while(0)` macro
  discipline never fire.
- **OC028 boolean-literal-comparison**: `x == true` — the literal side
  decides nothing (Sonar S1125); `0`/`1` stays out.
- **OC029 float-equality**: `d == 1.5` — binary floating point rounds
  (Sonar S1244); the literal's text shape is the fact, integers never
  fire.

### Added — the structure tier (OC030–OC032)

- **OC030 empty-block**: an if/else/loop/catch body with no statement
  and no comment (Sonar S108); the declared-empty comment keeps it
  silent, switch arms are the fallthrough idiom.
- **OC031 identical-branches**: an if and its else carry identical body
  text (Sonar S1871); the else-if chain is OC016's fact.
- **OC032 switch-default-missing**: no default arm (Sonar S131, gcc
  -Wswitch-default); per-grammar default classification, and the
  match/case wildcard or compiler-exhaustive grammars stay out.

### Added — the scope and file tier (OC033–OC036)

- **OC033 unused-local**: a local declaration whose name is never
  mentioned again — zero later occurrences, the strongest form (Sonar
  S1481); overflow functions skip whole (the fail-safe direction).
- **OC034 shadowed-local**: a name redeclared in a strictly-enclosing
  block of the same definition (Sonar S1117) — with the recorded pack
  boundaries: c/cpp disable the reused loop-index idiom; python/ruby/php
  disable it because their nested-block assignment REBINDS (the grammar
  expresses no block scoping, so the block model can only produce false
  positives there).
- **OC035 duplicate-import**: the same import record twice per file —
  the c/cpp packs disable it (the X-macro re-include boundary); ruby's
  require is a call, not a named import kind.
- **OC036 duplicate-string-literal**: the same literal `min_count` (3)+
  times at `min_length` (15)+ chars — Sonar S1192's published knobs as
  budgets; initializer-table elements and adjacent-concat fragments are
  the data-table boundary.

### Changed — the dogfood ledger

- The gate caught the engine itself 292 times across the sprint: the
  seven enum-spelling switches without a default arm (W3), the two real
  identical-branch duplications in imports.c and parser_ts.c (W3), the
  212 reused loop-index shadows and 70 repeated literals (W4) — every
  repeated literal now named (MSG_*/KIND_* constants, string bytes
  preserved), and the shipped examples are clean again. The W6 final
  gate added the 292nd: OC004 named `run_duplicate_import` at
  complexity 17 against the 15 threshold — refactored into the
  `has_earlier`/`second_anchor` helpers (the fire-once discipline and
  the second-occurrence anchor became named functions) with the
  finding set unchanged. The gate runs green on the tree it ships in.
- The grammar tables grew to five new verified columns per language
  (binops/bools/literals/floats/ternaries + bodied/bodies/switches/
  decls/idents/importkinds/strings); scripts/verify_syn_tables.py now
  checks 722 entries against the vendored node-types.json.

## [0.4.0] — the decision ledger + the adoption surface

The OmniDecide kernel became the product thesis: rules are commodities,
the closed, replayable, explainable decision loop is the moat. Then the
adoption surface caught up to the kernel so a first-time contributor can
actually use it.

### Added — the decision tier (SPRINT-28)

- **Dual-grain brain**: `oc brain record` writes one human verdict into
  two kernel entries (message grain + sibling-identity fingerprint
  grain); `oc brain advise` blends them with the published fixed weights
  0.6 fp / 0.4 msg; legacy message-only stores load unchanged.
- **`oc brain merge --left A --right B --out C`**: deterministic memory
  federation — the kernel's own count replay in insertion order, the EMA
  re-derived by replay (never copied), links honestly not transferred.
- **`oc suppress add` + `oc check --spine-gate`**: every silence carries
  a replayable dismissal receipt pinned through the real spine; the
  opt-in exit-code policy skips only VERIFIED receipts; suppression is
  an annotation, never deletion; fail-open with named reasons.
- **`oc gate [paths...] [check flags]`**: the decision ledger
  (`omnicheck.evidence/v0`) — double-scan byte determinism, the full
  spine replay, receipt verification, advisory determinism with the
  store hash. Exit 0 iff every check passes; a FAILURE is an honest
  exit-1 ledger.
- **`oc roadmap`**: a read-only fusion VIEW over a report —
  0.5·sev + 0.3·churn + 0.2·brain with the constants published in the
  document itself; the engine never runs git (the churn snapshot is a
  pinned artifact from `scripts/gen_churn.py`).
- **`oc pin replay --all`**: the upgrade non-betrayal ritual — every pin
  replays under the running build (`omnicheck.spine.replayall/v0`),
  exit 1 on any mismatch.

### Added — the adoption surface (SPRINT-29)

- **`oc explain <ID> | --list`**: the rule cards — pinned WHAT / WHY /
  HOW-TO-FIX prose for all 24 rules (`omnicheck.rulecard/v0`), human and
  JSON renders, byte-deterministic.
- **`.omnicheck.json` + `oc init`**: configure once, run bare. Three
  pinned presets (strict / balanced / legacy); discovery walks the CWD
  upward; unknown keys, corrupt JSON and wrong schemas refuse loud; the
  explicit command line always wins (`omnicheck.config/v0`).
- **`oc check --format sarif`**: SARIF 2.1.0 for GitHub Code Scanning,
  the VS Code SARIF viewer and GitLab — the reproducible SARIF: no
  timestamps, no absolute paths, registry-order rules, canonical-order
  results, the fingerprint as `partialFingerprints`.
- **The baseline ratchet**: `oc baseline [paths...] --out FILE` writes
  the pinned sorted fingerprint artifact (`omnicheck.baseline/v0`);
  `oc check --baseline F` annotates and excludes baselined findings from
  the exit policy (adopt without drowning — only NEW findings gate);
  `oc gate --baseline F` fails honestly when anything lies beyond the
  set. Fail-closed on a missing or corrupt artifact.
- **Community hygiene**: CONTRIBUTING.md (the determinism contract for
  contributors), SECURITY.md (determinism breaks are security-relevant),
  CODE_OF_CONDUCT.md.

### Changed

- The docs audit grew from 54 to 62 items and now counts what ships: the
  decision-tier commands derive from the usage string, the new schema
  names are required in README and ARCHITECTURE, and the first-party LOC
  row re-derives from the tree on every run.

### Fixed

- SPRINT-28 W6 model corrections (carried into the release): the logical
  operator chain break scores per SEQUENCE of the same operator, and the
  C-family else-if chains re-open at the enclosing construct's depth.
- The baseline artifact rejects fingerprints that are not fixed-width
  hex; `oc init` refuses overwrites without `--force`.

## [0.3.0] — 24 rules, the parser-seam tier, the security assessment

- The registry opened from 11 to 24 rules (OC012–OC024): dependency
  tiers (OC012/OC013), the bug shapes over the syntax-fact channel
  (OC014–OC017), insecure-api-call at ERROR severity (OC018),
  commented-out-code via the trial-parse seam (OC019), the doc tier
  (OC020/OC021), the design-size tier (OC022/OC023/OC024).
- 155-entry syntax table verified against the vendored node-types.json
  by `scripts/verify_syn_tables.py`.
- 21 state-threaders of 10+ parameters refactored into context structs
  (the engine's own OC023 policy, recorded not gamed).
- Vendored OmniDecide-C kernel: spine pins/replay, the brain v3 memory,
  the triage sidecar with the explain auditor, 583 kernel checks.
- Security hardening pass (the v0.3.0 assessment in the README).

[0.4.0]: https://github.com/tamer4osman/omnicheck
[0.3.0]: https://github.com/tamer4osman/omnicheck
