# OmniCheck

<!-- Meta tags for SEO -->
<meta name="description" content="OmniCheck - Deterministic multi-language static analysis engine in C11. Byte-stable reports, 15 languages, 41 rules. No AI in the judgment path; AI-assisted development. Reproducible builds.">
<meta name="keywords" content="static analysis, linter, deterministic, byte-stable, multi-language, C11, tree-sitter, open source, CI/CD, security, code quality, ai-assisted development">

**A deterministic, multi-language static-analysis engine in C11.**

![version](https://img.shields.io/badge/version-0.7.0-blue)
![license](https://img.shields.io/badge/license-Apache--2.0-blue)
![core](https://img.shields.io/badge/core-C11-555.svg)
![languages](https://img.shields.io/badge/languages-15%20packs-orange)
![rules](https://img.shields.io/badge/rules-OC001%E2%80%93OC041-yellow)
![tests](https://img.shields.io/badge/ctest-51%20%2F%2051-success)
![determinism](https://img.shields.io/badge/reports-byte%2Dstable-9cf)
![built with AI](https://img.shields.io/badge/built%20with-AI%20assistance-blueviolet)

![author](https://img.shields.io/badge/author-Tamer%20Osman-blue)

**Author:** [Tamer Osman](https://github.com/tamer4osman)

> **Transparency:** OmniCheck was **created with the help of artificial intelligence** — under human-owned specs and a full deterministic gate at every wave. What that means precisely: [Built with AI](#built-with-ai).

---

## What is OmniCheck?

OmniCheck is a **C11 static analysis engine** that produces **byte-stable**,
**reproducible** reports. Unlike tools that rely on heuristics or machine
learning, OmniCheck uses **tree-sitter parsing** and **graph traversal** to
raise deterministic facts from your code. It works across **15 languages**
(JavaScript, TypeScript, TSX, Python, Go, Java, C#, Rust, Ruby, PHP, C, C++,
Kotlin, Swift, Scala) and checks for **41 rule-checked issue types
(OC001–OC041)** with consistent results — every time you run it.

Three properties define the project:

- **Truth is structural.** Every rule fires on a structurally true statement
  or does not fire. No heuristics, no entropy guesses, no regex
  free-styling, no AI in the judgment path.
- **Severity is fixed by the registry.** Rules never up- or downgrade
  themselves based on "context".
- **Attention is delegated and revocable.** The optional OmniDecide sidecar
  may rank findings for the reader, but it can never delete, invent,
  re-severitize or redefine one. If the sidecar is missing, broken, slow or
  lying, the scan **fails open** and continues unranked.

The payoff is **reproducibility**: the same inputs produce the same bytes —
same compiler or a different one, Release or sanitizer build, today or on
the formal gate date. That property is executable and continuously proven,
not claimed. See [Verification and evidence](#verification-and-evidence).

---

## Stop letting AI-generated code slip through the cracks

You're a developer who's already seen your codebase change under you. An AI
wrote a feature, a teammate rushed a PR, or you copy-pasted a snippet — and
suddenly your CI is red. The old linter complained, but when you ran it next
week, it said different things. That's **linter whack-a-mole**: your team
loses time fighting tools that change their minds instead of protecting your
code.

**OmniCheck is a deterministic static analysis tool.** It builds the same
report every single time, on every machine. Run it today, run it on your
team's CI server, run it six months from now — same bytes, same findings. No
AI guesses in the verdict path. No heuristics that "interpret context". Just
the facts, raised from code.

**Multi-language static analysis across 15 languages.** JavaScript,
TypeScript and Python are parsed the same way — by turning code into a map
of nodes and leaves, not by training neural nets. The founding eleven of the
[OC001–OC041 registry](docs/RULES.md):

- **OC001**: Functions that grew too long (>60 lines, default)
- **OC002**: `TODO`, `FIXME`, `HACK` markers left in comments
- **OC003**: Import cycles that hurt build times or testability
- **OC004**: Functions with high cyclomatic complexity (decision points)
- **OC005**: Exported functions or values nobody ever calls
- **OC006**: Source files that aren't imported by anything else
- **OC007**: Code that's both hard to change and poorly tested (high CRAP score)
- **OC008**: Blocks of code that appear verbatim in two or more places
- **OC009**: Dependencies known to have security vulnerabilities (OSV database)
- **OC010**: Files declaring no license information
- **OC011**: Hard-coded credentials (AWS keys, PEM keys, GitHub tokens, etc.)

These are the eleven rules the project launched with; the registry has since
grown to **41 rules** (flow analysis like proven-null-deref and dead-store,
duplication, import/discipline rules and more). The complete table — every
rule, severity, boundary and tunable — is in
[docs/RULES.md](docs/RULES.md).

Each finding is paired with a stable fingerprint — a unique ID that stays
the same even if you move the code around. The optional triage layer can
*show you the biggest issues first*, but it can't flip the verdict or invent
problems. If the helper breaks, you still get the raw facts.

---

## How OmniCheck works

Language support is **registered, not trained**: declarative language packs
bind file types to tree-sitter grammars and select which analysis passes run.
Analysis is graph traversal; output is a byte-stable JSON report with stable
finding fingerprints. An optional OmniDecide triage sidecar may *annotate*
findings (rank-only, fail-open) but never decides alone — the analyzer keeps
every verdict, the adviser only reorders attention.

```
packs → discover → parse → resolve → analyze → (triage) → sort → report
```

The full pipeline, module map, data model, determinism contract and memory
strategy are in [docs/ENGINE.md](docs/ENGINE.md); the engineering contracts
are in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

---

## Screenshots

<p align="center">
<img src="docs/screenshots/oc-check-human.png" alt="oc check human report on the examples corpus" width="760">
<br><em><code>oc check</code> — the deterministic human report: grouped rule sections, stable <code>fp=</code> fingerprints, and the <code>packs:</code> line listing all fifteen registered languages.</em>
</p>

The full gallery — triage, CRAP leaderboard, supply chain, compat gate and
the 15-language matrix — plus the byte-exact capture pipeline, is in
[docs/SCREENSHOTS.md](docs/SCREENSHOTS.md).

---

## Quick start

### 1. Build from source

Prerequisites: CMake ≥ 3.16 and a C11 compiler (`python3` only for the
acceptance scripts). Everything ships in-repo — **a fresh clone builds
offline**.

```sh
git clone <this-repo> omnicheck && cd omnicheck
./scripts/vendor.sh                 # verify third_party integrity (VENDOR.sha256 manifests)
cmake --preset default              # Release (CI adds -DOC_WERROR=ON for the gate)
cmake --build --preset default -j   # builds liboc, oc, oc-omnidecide-provider, oc-omnidecide-explain
ctest --preset default              # the full suite: 51 tests per cell
```

The sanitize preset runs every test under ASan+UBSan+LSan with leak
detection:

```sh
cmake --preset sanitize && cmake --build --preset sanitize -j
ctest --preset sanitize
```

### 2. First scan

The `examples/` directory is an intentionally smelly two-file corpus (the
`packs:` line will list all fifteen registered languages regardless — packs
are loaded globally, only matching files are analyzed):

```sh
./build/default/oc check examples --packs-dir packs
```

Deterministic demo output (abridged):

```
info  OC002 examples/js/demo.js:6   [23ad6b9b...] TODO marker in comment: ...
warn  OC001 examples/js/demo.js:11  [18a5ee20...] Function 'processOrder' spans 74 lines (threshold 60)
...
```

Exit codes: `0` clean, `1` findings at/above `--fail-on` (default `warn`),
`2` tool error or files that failed to parse cleanly. Unparsed files are
listed in `parse_errors` (with `error_nodes`, `first_line`, `first_column`)
and counted in `meta.files_with_parse_errors` — a broken file can never
yield a silent exit-0 run.

Every finding answers "why?" on the CLI: `oc explain OC001` renders the rule
card (what it detects, why it matters, how to fix it — including the honest
policy key when the budget itself is the wrong part).

### 3. Rank findings with the OmniDecide sidecar (opt-in)

```sh
OC_OMNIDECIDE_BIN=build/default/oc-omnidecide-provider \
  ./build/default/oc check examples --packs-dir packs --triage --format human
```

Rank-only, fail-open, budgeted. The sidecar writes `triage_rank` and
`triage_confidence` only; the findings, severities and order are untouched.
The protocol, guardrails, budgets and replay ritual are in
[docs/OMNIDECIDE.md](docs/OMNIDECIDE.md).

### 4. Compose coverage and light up the CRAP leaderboard

```sh
./build/default/oc check examples --packs-dir packs \
  --coverage coverage/v8.json --coverage coverage/pycov.json --format human
```

`--coverage FILE` accepts Istanbul, V8 (`NODE_V8_COVERAGE`), coverage.py and
`go test -coverprofile` JSON/text plus the per-language adapters of
[docs/LANGUAGE_PACKS.md](docs/LANGUAGE_PACKS.md); with coverage composed,
`oc check` emits the `crap_leaderboard` block (top 10 measured functions by
CRAP desc) and OC007 becomes coverage-sensitive.

### 5. Configure once, ship the findings, gate on what's new

```sh
# one committed config, then bare invocations (discovery walks the CWD upward)
oc init --preset balanced
oc check .

# findings inline in the GitHub PR (Code Scanning) or the VS Code SARIF viewer
oc check . --format sarif

# adopt without drowning: pin today's state, then only NEW findings gate
oc baseline . --out .omnicheck-baseline.json
oc check . --baseline .omnicheck-baseline.json

# the release ritual: the honest ledger (determinism + pins + receipts + ratchet)
oc gate . --baseline .omnicheck-baseline.json
```

`oc init --preset strict|balanced|legacy` writes the pinned starter budgets;
unknown config keys and corrupt artifacts refuse loud (the explicit command
line always wins). The baseline is a pinned, byte-deterministic artifact —
Sonar calls this "new code period"; here it is a hash-addressed file the gate
verifies.

### 6. Release packaging and the npm shim

```sh
scripts/package.sh                  # dist/omnicheck-<v>-linux-<arch>.tar.gz + sha256 sidecar
node npm/bin/oc-shim.js --version   # npm shim: OC_BIN | bin/native/oc | platform pkg
```

---

## CLI at a glance

Every command shares one pipeline (`oc_scan_run`), so LSP and MCP findings
are byte-identical to a plain `oc check` for the same inputs.

| Command | What it does | Exit codes |
| --- | --- | --- |
| `oc check [paths...]` | The analyzer: discovers, parses, resolves, runs OC001–OC041 and prints the deterministic report (`omnicheck.report/v0`) as JSON, human, LLM Markdown or SARIF | `0` clean · `1` findings ≥ `--fail-on` · `2` tool error / parse errors |
| `oc graph [paths...]` | Graph dump: file/function/class/variable nodes and import edges, with `coverage_pct`/`crap` when coverage is composed | `0` / `2` |
| `oc packs [--packs-dir DIR]` | Registry dump: every loaded language pack exactly as registered | `0` / `2` |
| `oc lsp [--packs-dir DIR]` | LSP 3.17 server over stdio — diagnostics and document symbols from the same scan pipeline | server loop |
| `oc mcp [--packs-dir DIR]` | MCP tools server over stdio (`scan`, `findings`, `rules`) | server loop |
| `oc compat --baseline DIR --current DIR` | Breaking-change gate: signature-level diff, `omnicheck.compat_report/v1`, exit 1 on `BREAKING` | `0` SAFE · `1` BREAKING · `2` tool error |
| `oc diff --baseline R1 --current R2` | Report diff by fingerprint: introduced / resolved / persistent (`omnicheck.reportdiff/v0`; `--semantic` adds kernel scores) | `0` / `2` |
| `oc mutate [paths...] --test-cmd CMD` | Mutation engine: operator mutants, per-mutant test run, survivors (`omnicheck.mutation_report/v0`, content-hash cache) | `0` all killed · `1` survivors · `2` tool error |
| `oc brain create\|record\|advise\|merge\|info\|entries\|discard\|reset\|save` | Advisory memory (`omnicheck.brain.*/v0`): dual-grain outcomes, deterministic merge, experience-adjusted advice | `0` / `1` / `2` |
| `oc pin create\|list\|replay` / `oc replay --id` | Decision spine (`omnicheck.spine/v0`): pin one decision and replay it exactly; the listing never reorders | `0` / `2` |
| `oc suppress add --report R --fingerprint FP --reason TEXT` | Dismissal receipt (`omnicheck.spine.suppress/v0`): every silence carries a receipt that replays | `0` / `2` |
| `oc gate [paths...]` | The decision ledger: double-scan determinism, full spine replay, receipt verification, hashed `omnicheck.evidence/v0` | `0` verified · `1` gate failure · `2` tool error |
| `oc roadmap --report R [--brain-file B] [--churn-file C]` | The fix order (`omnicheck.roadmap/v0`): severity + churn + experience with published weights; `--explain N` adds the why | `0` / `2` |
| `oc explain <ID> \| --list` | The rule cards (`omnicheck.rulecard/v0`): pinned WHAT / WHY / HOW-TO-FIX, human and JSON | `0` / `2` |
| `oc init [--preset strict\|balanced\|legacy] [--force]` | The starter config (`omnicheck.config/v0`): pinned preset budgets, CWD-upward discovery, loud refusals | `0` / `2` |
| `oc baseline [paths...] --out FILE` | The ratchet artifact (`omnicheck.baseline/v0`): sorted fingerprint set; check/gate on NEW findings only, fail-closed | `0` / `2` |
| `oc --version` / `oc --help` | Build identity / usage text | `0` |

The full reference — every option, config key, preset value, environment
variable, schema and workflow recipe — is in
[docs/CLI_REFERENCE.md](docs/CLI_REFERENCE.md).

**Contract schemas.** Reports and artifacts use the `omnicheck.*` schemas:
`omnicheck.report/v0`, `omnicheck.pack/v0`, `omnicheck.compat_report/v1`,
`omnicheck.mutation_report/v0`, `omnicheck.mutation_cache/v0`,
`omnicheck.osv_snapshot/v0`, `omnicheck.reportdiff/v0`,
`omnicheck.spine/v0`, `omnicheck.roadmap/v0`, `omnicheck.churn/v0`,
`omnicheck.evidence/v0`, `omnicheck.config/v0`, `omnicheck.baseline/v0`
and `omnicheck.rulecard/v0`.

---

## Rules at a glance

Exactly as registered by `src/passes/*.c` (`scripts/audit_docs.py` derives
the shipped set from the code and fails the docs gate if it drifts). Every
rule is intent-blind and deterministic.

| Rule | Name | Severity |
| --- | --- | --- |
| OC001 | long-function | warn |
| OC002 | todo-comment | info |
| OC003 | import-cycle | warn |
| OC004 | complex-function | warn |
| OC005 | unused-export | warn |
| OC006 | unreferenced-module | info |
| OC007 | crap-hotspot | warn |
| OC008 | duplicate-code | warn |
| OC009 | dep-vuln | error |
| OC010 | licence | warn |
| OC011 | secret-pattern | error |
| OC012 | unused-dependency | warn |
| OC013 | missing-dependency | warn |
| OC014 | unreachable-statement | warn |
| OC015 | self-reference | warn |
| OC016 | duplicate-condition | warn |
| OC017 | unparenthesized-assignment-condition | warn |
| OC018 | insecure-api-call | error |
| OC019 | commented-out-code | warn |
| OC020 | stale-doc-param | warn |
| OC021 | missing-doc-export | warn |
| OC022 | deep-nesting | warn |
| OC023 | long-parameter-list | warn |
| OC024 | cognitive-complexity | warn |
| OC025 | identical-operands | warn |
| OC026 | boolean-ternary | warn |
| OC027 | literal-condition | warn |
| OC028 | boolean-literal-comparison | warn |
| OC029 | float-equality | warn |
| OC030 | empty-block | warn |
| OC031 | identical-branches | warn |
| OC032 | switch-default-missing | warn |
| OC033 | unused-local | warn |
| OC034 | shadowed-local | warn |
| OC035 | duplicate-import | warn |
| OC036 | duplicate-string-literal | warn |
| OC037 | proven-null-deref | warn |
| OC038 | dead-store | warn |
| OC039 | switch-fallthrough | warn |
| OC040 | assignment-in-call-arg | warn |
| OC041 | identifier-convention | warn |

The per-rule semantics, boundaries, fix guidance, configuration keys and
per-pack availability are in [docs/RULES.md](docs/RULES.md).

---

## Languages at a glance

Language support is **registered, not trained**: `packs/<id>/pack.json`
declares the grammar, extensions, entry points and enabled passes. Adding a
language = vendor its grammar at a dual-source-proven pin, add one
descriptor entry in `src/parser_ts.c`, write a `pack.json`.

| Language | Pack | Vendored grammar (pin) |
| --- | --- | --- |
| JavaScript | `ts-js` | tree-sitter-javascript v0.25.0 |
| TypeScript | `typescript` | tree-sitter-typescript v0.23.2 (ts) |
| TSX | `tsx` | tree-sitter-typescript v0.23.2 (tsx) |
| Python | `python` | tree-sitter-python v0.25.0 |
| Go | `go` | tree-sitter-go v0.25.0 |
| Java | `java` | tree-sitter-java v0.23.5 |
| C# | `csharp` | tree-sitter-c-sharp v0.24.0 |
| Rust | `rust` | tree-sitter-rust v0.24.0 |
| Ruby | `ruby` | tree-sitter-ruby v0.23.1 |
| PHP | `php` | tree-sitter-php v0.24.2 (mixed php+html) |
| C | `c` | tree-sitter-c v0.23.4 |
| C++ | `cpp` | tree-sitter-cpp v0.23.4 (C grammar inlined) |
| Kotlin | `kotlin` | tree-sitter-kotlin 0.3.8 (fwcd) |
| Swift | `swift` | tree-sitter-swift 0.7.1-with-generated-files (alex-pinkus) |
| Scala | `scala` | tree-sitter-scala v0.23.4 |

The 15-language capability matrix (external scanners, resolvers, coverage
adapters, manifests, entry claims), the per-pack rule availability, the
adoption waves and the add-a-language recipe are in
[docs/LANGUAGE_PACKS.md](docs/LANGUAGE_PACKS.md). The authoritative
per-language adoption contracts are in
[docs/LANGUAGES.md](docs/LANGUAGES.md).

---

## Determinism contract

1. Discovery sorts and dedupes; findings sort by `(file, line, col, rule)`.
2. Reports contain no wall-clock timestamps or durations; the JSON writer
   emits a fixed field order (`omnicheck.report/v0`).
3. Fingerprints are FNV-1a 64-bit over length-prefixed
   `rule_id, file, anchor[, normalized_snippet]` — line/column excluded so
   findings survive code motion.
4. `tests/test_cli` asserts byte-identical reports across runs; the M5
   determinism audit asserts ONE digest across all four build cells on a
   10,000-file corpus.

The executable form of the contract — double scan, spine replay, receipt
verification and the evidence ledger — is documented in
[docs/ENGINE.md](docs/ENGINE.md#the-determinism-contract) and
[docs/OMNIDECIDE.md](docs/OMNIDECIDE.md#the-gate).

---

## Project statistics

All first-party numbers below are **derived from the tree** by
`scripts/audit_docs.py`; the docs gate fails on drift.

| First-party surface | Files | Lines of code |
| --- | ---: | ---: |
| **Total first-party** | **249** | **85,334** |

- **41 analysis rules** (OC001–OC041), **17 CLI commands**, **15
  languages**, **14 published `omnicheck.*` schemas**
- **51 ctest entries per build cell** (49 first-party suites + 2 vendored
  kernel suites); the kernel's own suites add **583 in-repo checks**
- **10,000-file determinism corpus**: ONE report digest across all build
  cells, worst Release wall **14.6 s** against the 90 s budget
- **13 pinned upstream validation corpora** — real codebases, including the
  Scala 3 compiler (14,872 files, 131,995 resolver edges, 168 s)

The full component breakdown, the pie chart, the external boundary (tree-sitter
runtime, 14 grammar trees, the OmniDecide kernel) and every validation
corpus are in [docs/PROJECT_STATS.md](docs/PROJECT_STATS.md).

---

## Verification and evidence

The quality claim is **re-runnable evidence**, not a badge:

| Gate | What it proves |
| --- | --- |
| CI build matrix | ubuntu gcc, ubuntu clang and macOS clang build with `-Werror` and pass the full ctest suite |
| Sanitizers | the full suite under ASan+UBSan+LSan with `detect_leaks=1` |
| Self-scan | the tool scans its own `src include` tree with **0 errors, 0 warnings, 0 parse errors** |
| Docs audit | every rule, command, schema and pack id is documented; the LOC total matches the tree |
| Determinism audit | ONE report digest across build cells on a 10,000-file corpus, within the wall budget |
| Gate-day dogfood | each milestone's own pre-condition chain, one evidence bundle per gate |

The build matrix, gate-day chain, acceptance harnesses, fuzz suite,
self-scan, kernel self-checks, validation corpora and milestone dates are in
[docs/VERIFICATION.md](docs/VERIFICATION.md). The adversarial security
assessment (five High findings, all fixed, with the verification harness) is
in [docs/SECURITY.md](docs/SECURITY.md).

---

## Repository layout

| Path | Purpose |
| --- | --- |
| `include/oc/` | public C11 API (arena, json, graph, pack, parser, pass, triage, …) |
| `src/` | implementation; `src/passes/` built-in rules; `src/cli/` the `oc` binary |
| `packs/` | declarative language packs (`pack.json` per language) |
| `third_party/` | vendored tree-sitter runtime + grammars (re-provisioned by `scripts/vendor.sh`); the OmniDecide-C kernel (`omnidecide/`, committed and integrity-pinned) |
| `tests/` | unit + integration suites (49 suites + 2 vendored kernel suites = 51 ctest entries), fuzz corpus, fixtures |
| `scripts/` | vendoring, packaging, snapshots, acceptance gates, determinism audit, docs audit, screenshot pipeline |
| `templates/` | CI gate templates (composite GitHub Action + workflow) |
| `examples/` | intentionally smelly demo code for the demo report |
| `tools/` | provider + explain auditor sources, protocol mock |
| `npm/` | the npm shim (execs the native binary, nothing reimplemented in JS) |
| `docs/` | architecture contract, language contracts, sprint records, evidence bundles, screenshots |
| `dist/` | release artifacts (regenerate with `scripts/package.sh`) |

---

## Documentation map

| Document | Content |
| --- | --- |
| [docs/CLI_REFERENCE.md](docs/CLI_REFERENCE.md) | every command, option, config key, preset, environment variable, schema and workflow recipe |
| [docs/RULES.md](docs/RULES.md) | the full OC001–OC041 registry: fact, boundary, fix, configuration and per-pack availability |
| [docs/LANGUAGE_PACKS.md](docs/LANGUAGE_PACKS.md) | the 15-language matrix, per-language bindings, resolver family, adoption waves and the add-a-language recipe |
| [docs/ENGINE.md](docs/ENGINE.md) | pipeline, module map, data model, determinism contract, memory strategy and parse-error contract |
| [docs/OMNIDECIDE.md](docs/OMNIDECIDE.md) | the rank-only sidecar, protocol v0, guardrails, failure modes, budgets and the decision ledger |
| [docs/VERIFICATION.md](docs/VERIFICATION.md) | CI, build matrix, gate-day chain, harnesses, fuzz, self-scan and milestone dates |
| [docs/SECURITY.md](docs/SECURITY.md) | the v0.3.0 adversarial assessment: findings, fixes, verification and reproduction |
| [docs/PROJECT_STATS.md](docs/PROJECT_STATS.md) | derived LOC, component definitions, external boundary and validation corpora |
| [docs/SCREENSHOTS.md](docs/SCREENSHOTS.md) | the full capture gallery and the byte-exact screenshot pipeline |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | the full engineering contract: pipeline, modules, resolution/duplication/coverage contracts, triage guardrails |
| [docs/LANGUAGES.md](docs/LANGUAGES.md) | the per-language adoption contracts (all 15 languages): grammar pins, symbol kinds, decision tables, resolver semantics, honesty invariants |
| `docs/SPRINT-0..32.md` | per-sprint records with observed-defect logs |
| [docs/GATE_DAY_DOGFOOD.md](docs/GATE_DAY_DOGFOOD.md) | the gate-by-gate rehearsal record (four real catches) |
| [docs/M1_GATE_REVIEW.md](docs/M1_GATE_REVIEW.md) / [docs/M1_KILL_SWITCH.md](docs/M1_KILL_SWITCH.md) | the M1 gate review and the kill-switch criterion |
| [docs/OMNIDECIDE_LEVERAGE.md](docs/OMNIDECIDE_LEVERAGE.md) | the eight-option leverage memo (L-track adoption record) |
| [docs/TRACK_B_OWNERSHIP.md](docs/TRACK_B_OWNERSHIP.md) / [docs/B3_COMPAT_SIGNATURE_DIFFS.md](docs/B3_COMPAT_SIGNATURE_DIFFS.md) / [docs/RITUAL_DRESS_REHEARSAL.md](docs/RITUAL_DRESS_REHEARSAL.md) | ownership split, the compat signature-diff contract, the ritual rehearsal record |
| [docs/V1_TAG_RITUAL.md](docs/V1_TAG_RITUAL.md) | the mechanical v1.0.0 tag ritual for the formal gate date |
| [docs/T1-T7_OMNIDECIDE_SPEC.md](docs/T1-T7_OMNIDECIDE_SPEC.md) | the original T1–T7 OmniDecide specification |
| [docs/TRIAGE_CALIBRATION_WORKFLOW.md](docs/TRIAGE_CALIBRATION_WORKFLOW.md) | how budgets are calibrated as outcome data arrives |
| `docs/evidence/` | committed verdict JSONs, bundles and digests |
| [FIXES.md](FIXES.md) | the before/after security write-up |
| [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) | pinned third-party versions, licenses and provenance |

---

## License

Apache-2.0 for the first-party code; see `LICENSE` (canonical text) and
`NOTICE` (copyright and attribution). Vendored third-party components keep
their own licenses: MIT (tree-sitter runtime and grammars) and Apache-2.0
(OmniDecide-C kernel); see `THIRD_PARTY_NOTICES.md` for pinned versions and
`third_party/omnidecide/PROVENANCE.md` for the kernel's integrity manifest.

## Author

[**Tamer Osman**](https://github.com/tamer4osman) — Project creator and maintainer.

---

## Built with AI

OmniCheck was **created with the help of artificial intelligence**. This
disclosure is stated on purpose: a tool whose entire premise is verifiable
honesty should model that honesty in its own README. What "created with AI"
means here — and what it does not mean:

- **How AI was used.** The engine's C11 code, the language packs, the tests,
  the fixtures and these very documents were authored in AI-assisted
  development sprints. Every sprint is recorded wave by wave in
  `docs/SPRINT-*.md`, each wave with the exact gate results that admitted it.
- **The human owns every decision.** The author directs each sprint and
  approves every rule's semantic boundary before it is implemented. The AI
  is the implementer, never the arbiter.
- **Nothing was trusted on faith.** Every wave landed only behind the full
  gate: deterministic tests, byte-identical double-run self-scans at the
  recorded policies, the evidence-ledger `oc gate`, the docs audit and the
  grammar-table verifier — all re-runnable today (see
  [docs/VERIFICATION.md](docs/VERIFICATION.md)).
- **The gates catch the AI's work — by design.** The sprint ledgers record
  every finding the dogfood gate raised against the AI-drafted engine:
  292 catches in SPRINT-30 alone, and every later sprint appends its own
  ledger to the CHANGELOG. The discipline, not the model, is the quality
  claim.
- **No AI in the judgment path.** The shipped analyzer is deterministic
  C11: no model, no heuristics, no wall-clock in the verdict. "Created with
  AI" describes how the code was written — never how a finding is decided.
