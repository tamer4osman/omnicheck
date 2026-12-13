# SPRINT-31 — the proven-state tier (OC037–OC040)

*The improvement loop continues. SPRINT-30 shipped the comparison,
structure and scope/file tiers — facts the parse tree proves about
single nodes. This sprint ships the facts the parse tree proves about
ORDER: a straight-line state machine over each function's statement
walk. The discipline is unchanged — fact-only, deterministic,
fail-safe — and the new wrinkle is explicit: a state fact is still a
parse fact, because every state transition is a node the tree shows.*

## The charter

Four rules, one shared machine (`syn_flow`), three tiers of claim:

- **OC037 proven-null-dereference** (the Infer null-deref family,
  cppcheck `nullPointer`): a local's LAST plain write in the walk is
  the grammar's null literal, and a later member/subscript/deref shape
  reads it with nothing in between that voids the proof. The claim is
  provable because the walk shows every transition: the write, the
  reads (which never change the value), the voiding writes (any other
  assignment, compound assignment, `&addr`, `++/--`), and the deref
  itself. The C family accepts the `NULL`/`nullptr` identifier
  spellings as the null fact — ISO C 7.19 mandates `NULL` as a null
  pointer constant (cppcheck and Infer treat both as null); the
  spellings are text facts, not grammar kinds.
- **OC038 dead-store** (Sonar S1854, clang `-Wunused-but-set-variable`):
  a plain-assignment write (or a declaration initializer) that a later
  plain-assignment write overwrites with ZERO reads in between. The
  claim is provable: the walk shows the read never happened. The
  end-of-scope variant (a final write never read) is deferred — it
  needs the scope-exit contract, not a statement-list fact.
- **OC039 switch-fallthrough** (Sonar S131, cppcheck
  `switchCaseFallthrough`, clang `-Wimplicit-fallthrough`): a switch
  arm whose LAST statement is a plain statement — completion is
  CERTAIN, so control provably reaches the next arm — with the two
  documented silences: the stacked-case idiom (an arm with no
  statements after its label) and the fallthrough doc-comment (a
  comment in the arm's span whose text carries the conventional
  marker). A terminator tail exits (proven); a control-construct tail
  (if/loop/switch/try — the `nests` + `trycatch` kinds) completes only
  POSSIBLY, which the tree cannot prove — the conservative silence.
- **OC040 assignment-in-call-argument** (MISRA C 2012 Rule 13.4, Sonar
  S1121): a plain assignment whose LHS is a plain identifier, nested
  anywhere inside a call's argument subtree. The fact is syntactic:
  the assignment node sits under the call's argument-list child.

## The machine (the shared walk)

One pre-order walk per function (the `funcs` rows; nested definitions
are their own scopes; an overflow function — bounded var table — is
skipped whole, the fail-safe direction being a missed finding, never a
wrong one). Per variable name the machine tracks exactly two bits:
`written_unread` (OC038) and `null_proven` (OC037). The transitions:

| node | written_unread | null_proven |
| --- | --- | --- |
| plain assignment `x = e` (fire OC038 on the old anchor when set) | set, anchor = LHS | 1 iff `e` is the null fact |
| compound assignment `x += e` / `x++` | cleared (a read) | cleared |
| declaration with initializer | set, anchor = the name | 1 iff the init is the null fact |
| identifier read | cleared | KEPT (reads never change the value) |
| `&x` (address taken) | cleared | cleared (the callee may write) |
| member/subscript/deref receiver `x` | cleared | KEPT, then the deref fires OC037 when set |

Writes whose LHS is not a plain identifier (`p->f = 1`, `a[i] = 2`)
are walks, not writes: the LHS subtree is processed as reads (and its
derefs fire OC037). The RHS of every plain assignment is processed
BEFORE the LHS write lands (source order: `x = x + 1` reads the old x).
Declarations register their names before their subtree descends, so
later declarator initializers read earlier ones in source order; the
write anchors' own identifier nodes are skipped as reads by byte
coincidence. Go's `:=` is a plain write; the operator check reads the
`operator` field where the grammar names one (c/java/c-sharp) and the
text between the first and last named child everywhere else.

## The new grammar columns (every entry verified)

- `members` — the deref-capable shapes and their receiver child (the
  per-kind field ladder in syn_util.h): c/cpp `field_expression`
  (arrow operator only — a `.` on a null pointer does not compile, so
  the tree never proves it), `pointer_expression` (`*` operator),
  `subscript_expression`; python `attribute` + `subscript` (value);
  js/ts/tsx `member_expression` (the `optional_chain` shape is
  null-safe and stays out) + `subscript_expression`; go
  `selector_expression` + `index_expression`; java `field_access` +
  `method_invocation` (the object field is the receiver); php
  `member_access_expression` + `member_call_expression` (php's null
  subscript is a warning, not a deref — the documented absence);
  c-sharp `member_access_expression` + `element_access_expression`;
  ruby `call` (receiver) + `element_reference`; scala
  `field_expression`. NULL rows: rust (Option/None — no null fact),
  kotlin/swift (the null/nil literal is an UNNAMED token in both
  grammars — no named anchor exists).
- `nulls` — the null-literal kinds: c/cpp `null`, python `none`,
  js/ts/tsx `null`, go `nil`, java/c-sharp/scala `null_literal`, php
  `null`, ruby `nil`.
- `fallarms` — the arms OC039 inspects: c/cpp/php `case_statement`,
  java `switch_block_statement_group`, js/ts/tsx `switch_case`,
  c-sharp `switch_section`. NULL rows: python (match wildcard), rust
  (compiler-exhaustive), kotlin (when else), ruby (case else), swift
  (switch_entry default), scala (match), go (the explicit `fallthrough`
  statement is the intent — implicit fallthrough does not exist).
- `trycatch` — the possible-completion statement kinds (OC039's
  conservative silence beyond `nests`): cpp/java/c-sharp/js/php
  try shapes; python/rust/kotlin/swift/scala/go NULL rows.
- `calls` + `arglists` — OC040's call kinds and the argument-container
  kinds the walk descends with the in-argument flag (c/cpp/go
  `call_expression`+`argument_list`, python `call`+`argument_list`,
  js/ts/tsx `call_expression`+`arguments`, java
  `method_invocation`+`argument_list`, php `function_call_expression`
  /`member_call_expression`/`scoped_call_expression`/`nullsafe_member_call_expression`
  +`arguments`, c-sharp `invocation_expression`+`argument_list`, ruby
  `call`+`argument_list`, rust `call_expression`+`arguments`, kotlin
  `call_expression`+`value_arguments`, swift
  `call_expression`+`value_arguments`, scala
  `call_expression`+`arguments`).

## The OC999 fix (the sprint's honest opener)

The rough edge the SPRINT-29 re-verification reported is fixed first:
a budget key naming an unknown rule id (`OC999.x`) — via `--config` or
the project-config policy object — was silently accepted and then
never read. The registry now owns a budget table (each rule's real
keys, adjacent to the pass registry it mirrors) and
`oc_config_validate` refuses loud (exit 2, the key named) any config
entry whose rule prefix is not a registered pass id or whose suffix is
not one of that pass's budgets. Empty configs stay byte-identical.

## Waves and gates

- **W1** — this spec + the OC999 fix (registry budget table,
  `oc_config_validate`, the CLI chokepoint, tests); full gate; commit.
- **W2** — OC037 + OC038: the `syn_flow` machine in syn_util.h, the
  `members`/`nulls` columns, the two passes, packs, cards, fixtures,
  tests, dogfood; full gate; commit.
- **W3** — OC039 + OC040: the `fallarms`/`trycatch`/`calls`/`arglists`
  columns, the two passes, packs, cards, fixtures, tests, dogfood;
  full gate; commit.
- **W4** — the release ritual: README rules table + budgets,
  ARCHITECTURE rows, docs audit extension, version 0.5.0 → 0.6.0,
  CHANGELOG; full gate; commit.
- **W5** — final gate + sprint archive (tar.gz + sha256 + bundle),
  verified.

Per-wave gate (all green before any commit): build + ctest (all tests)
+ double-run byte self-scan at the recorded policies + `oc gate` exit 0
with `omnicheck.evidence/v0` + docs audit + `verify_syn_tables.py`.
The kernel inheritance is by construction (fingerprint → baseline →
spine receipts → brain → roadmap → gate evidence): the five-channel
proof is re-run on a planted OC037 finding as the W2 fixture gate.

## The deferred tier (spec'd, not shipped — the loop's next sprint)

- **Naming/config tier (SPRINT-32)**: convention packs (deterministic
  identifier-shape checks per named convention), per-pack naming
  budgets.
- **The full dead-store surface**: the end-of-scope variant, the
  initializers of no-init declarations, and the per-declarator
  multi-name precision are the documented v1 boundaries.
- **Call-receiver derefs**: `fp()` where a function pointer's last
  write is null — the C-family call shape — deferred with the same
  fact-only rigor (java/php/ruby's structurally separated receivers
  already ride `members`).
- **Not ever**: autofix engines, incremental caching, ML/statistical
  classifiers, regex/entropy security heuristics.
