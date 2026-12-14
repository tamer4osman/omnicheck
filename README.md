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

OmniCheck is a **C11 static analysis engine** that produces **byte-stable,
reproducible reports**. It parses code with **tree-sitter** and raises findings
through **graph traversal**, so every verdict is a deterministic structural
fact rather than a heuristic guess. It covers **15 languages** and
**41 rule-checked issue types (OC001–OC041)**.

It exists to end **linter whack-a-mole**: a tool that says something different
every week makes teams fight their tooling instead of protecting their code.
OmniCheck builds the same report every time — same compiler or a different
one, Release or sanitizer build, today or six months from now.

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

Determinism is executable and continuously proven, not claimed — see
[Verification and evidence](#verification-and-evidence).

### The founding eleven

The project launched with eleven rules. These are the one-line versions; the
full registry is in [docs/RULES.md](docs/RULES.md).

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

The registry has since grown with flow analysis (proven-null-deref,
dead-store), naming and convention checks, and more.

Every finding also carries a stable fingerprint — a unique ID that stays the
same even if you move the code around.

---

## How OmniCheck works

Language support is **registered, not trained**: declarative language packs
bind file types to tree-sitter grammars and select which analysis passes run.
Analysis is graph traversal; output is a JSON report.

```
packs → discover → parse → resolve → analyze → (triage) → sort → report
```

The pipeline, module map, data model, determinism contract and memory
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

A broken file can never yield a silent exit-0 run: unparsed files are listed
in `parse_errors` and counted in `meta.files_with_parse_errors` (the full
parse-error contract is in
[docs/ENGINE.md](docs/ENGINE.md#the-parse-error-contract)). Exit codes are in
[CLI at a glance](#cli-at-a-glance).

### 3. Everyday workflows

```sh
# opt-in triage: rank-only, fail-open, budgeted
OC_OMNIDECIDE_BIN=build/default/oc-omnidecide-provider \
  ./build/default/oc check examples --packs-dir packs --triage --format human

# coverage-aware CRAP leaderboard (Istanbul, V8, coverage.py, go cover, ...)
./build/default/oc check . --coverage coverage/v8.json --format human

# one committed config, then bare invocations
oc init --preset balanced
oc check .

# CI: SARIF, the baseline ratchet, the release gate
oc check . --format sarif
oc baseline . --out .omnicheck-baseline.json
oc check . --baseline .omnicheck-baseline.json
oc gate . --baseline .omnicheck-baseline.json

# release packaging and the npm shim
scripts/package.sh
node npm/bin/oc-shim.js --version
```

Every finding answers "why?" on the CLI: `oc explain OC001` renders the rule
card (what it detects, why it matters, how to fix it). Each workflow — plus
every option, config key, preset, environment variable and schema — is
documented in [docs/CLI_REFERENCE.md](docs/CLI_REFERENCE.md); the triage
protocol and guardrails are in [docs/OMNIDECIDE.md](docs/OMNIDECIDE.md).

---

## CLI at a glance

Every command shares one pipeline (`oc_scan_run`), so LSP and MCP findings
are byte-identical to a plain `oc check` for the same inputs. Exit codes
follow one contract: `0` clean, `1` findings or a failed gate action, `2`
tool error or parse errors; the per-command mapping is in the reference.

| Surface | Commands |
| --- | --- |
| Analyze | `oc check` scan · `oc graph` graph dump · `oc packs` registry dump |
| Integrate | `oc lsp` editor server · `oc mcp` agent server |
| Compare | `oc compat` breaking changes · `oc diff` report diff · `oc mutate` mutation testing |
| Advise | `oc brain` experience memory · `oc pin` / `oc replay` decision spine · `oc suppress` receipts |
| Gate | `oc gate` evidence ledger · `oc roadmap` fix order · `oc explain` rule cards |
| Adopt | `oc init` starter config · `oc baseline` ratchet artifact |

`oc diff` and the decision spine emit versioned contracts
(`omnicheck.reportdiff/v0`, `omnicheck.spine/v0`); `oc --version` and
`oc --help` print build identity and usage text. The complete reference —
every command, option, preset, schema and recipe — is in
[docs/CLI_REFERENCE.md](docs/CLI_REFERENCE.md), including the
[published schema table](docs/CLI_REFERENCE.md#published-artifacts-and-schemas).

---

## Rules at a glance

Exactly as registered by `src/passes/*.c`; `scripts/audit_docs.py` derives the
shipped set from the code and fails the docs gate if it drifts. Every rule is
intent-blind and deterministic.

- **Size and shape:** OC001, OC004, OC007, OC022, OC023, OC024
- **Comments and docs:** OC002, OC019, OC020, OC021
- **Modules and dependencies:** OC003, OC005, OC006, OC012, OC013
- **Duplication:** OC008, OC036
- **Supply chain and security:** OC009, OC010, OC011, OC018
- **Correctness and control flow:** OC014, OC015, OC016, OC017, OC025,
  OC026, OC027, OC028, OC029, OC030, OC031, OC032, OC033, OC034, OC035,
  OC037, OC038, OC039, OC040
- **Naming and conventions:** OC041

Severity is fixed by the registry: `error` for OC009, OC011 and OC018; `info`
for OC002 and OC006; `warn` for the rest. The fact, boundary, fix guidance,
configuration keys and per-pack availability of every rule are in
[docs/RULES.md](docs/RULES.md).

---

## Languages at a glance

A `packs/<id>/pack.json` declares the grammar, extensions, entry points and
enabled passes. The fifteen packs:

JavaScript (`ts-js`), TypeScript (`typescript`), TSX (`tsx`), Python
(`python`), Go (`go`), Java (`java`), C# (`csharp`), Rust (`rust`), Ruby
(`ruby`), PHP (`php`), C (`c`), C++ (`cpp`), Kotlin (`kotlin`), Swift
(`swift`) and Scala (`scala`).

Adding a language = vendor its grammar at a dual-source-proven pin, add one
descriptor entry in `src/parser_ts.c`, and write the `pack.json`. The
capability matrix, per-language bindings, resolver family, adoption waves and
the add-a-language recipe are in
[docs/LANGUAGE_PACKS.md](docs/LANGUAGE_PACKS.md); the authoritative adoption
contracts are in [docs/LANGUAGES.md](docs/LANGUAGES.md).

---

## Determinism contract

1. Discovery sorts and dedupes; findings sort by `(file, line, col, rule)`.
2. Reports contain no wall-clock timestamps or durations, and the JSON writer
   emits a fixed field order (`omnicheck.report/v0`).
3. Fingerprints are content-addressed (FNV-1a 64-bit) and exclude
   line/column, so findings survive code motion.
4. `tests/test_cli` asserts byte-identical reports across runs; the M5
   determinism audit asserts ONE digest across all four build cells on a
   10,000-file corpus.

The full contract, including the fingerprint preimage, is in
[docs/ENGINE.md](docs/ENGINE.md#the-determinism-contract). The executable
form — double scan, spine replay, receipt verification and the evidence
ledger — is in [docs/OMNIDECIDE.md](docs/OMNIDECIDE.md#the-gate).

---

## Project statistics

All first-party numbers are **derived from the tree** by
`scripts/audit_docs.py`; the docs gate fails on drift.

| First-party surface | Files | Lines of code |
| --- | ---: | ---: |
| **Total first-party** | **249** | **85,334** |

The component breakdown, headline counts, external boundary (tree-sitter
runtime, 14 grammar trees, the OmniDecide kernel) and the 13 pinned
validation corpora are in [docs/PROJECT_STATS.md](docs/PROJECT_STATS.md).

---

## Verification and evidence

The quality claim is **re-runnable evidence**, not a badge. CI builds the
Ubuntu gcc, Ubuntu clang and macOS clang cells with `-Werror`, runs the full
ctest suite, and re-runs it under ASan+UBSan+LSan; the self-scan holds
`src include` at **0 errors, 0 warnings, 0 parse errors**. The docs audit,
the determinism audit and each milestone gate's evidence bundle are
re-runnable scripts with committed verdicts.

The build matrix, gate-day chain, acceptance harnesses, fuzz suite, kernel
self-checks, validation corpora and milestone dates are in
[docs/VERIFICATION.md](docs/VERIFICATION.md). The adversarial security
assessment — five High findings, all fixed, with the reproduction harness —
is in [docs/SECURITY.md](docs/SECURITY.md).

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
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | the full engineering contract: pipeline, modules, published artifacts, resolution/duplication/coverage contracts, triage guardrails |
| [docs/LANGUAGES.md](docs/LANGUAGES.md) | the per-language adoption contracts (all 15 languages): grammar pins, symbol kinds, decision tables, resolver semantics, honesty invariants |
| `docs/SPRINT-0..32.md` | per-sprint records with observed-defect logs |
| [docs/GATE_DAY_DOGFOOD.md](docs/GATE_DAY_DOGFOOD.md) | the gate-by-gate rehearsal record (four real catches) |
| [docs/M1_GATE_REVIEW.md](docs/M1_GATE_REVIEW.md) / [docs/M1_KILL_SWITCH.md](docs/M1_KILL_SWITCH.md) | the M1 gate review and the kill-switch criterion |
| [docs/OMNIDECIDE_LEVERAGE.md](docs/OMNIDECIDE_LEVERAGE.md) | the eight-option leverage memo (L-track adoption record) |
| [docs/TRACK_B_OWNERSHIP.md](docs/TRACK_B_OWNERSHIP.md) / [docs/B3_COMPAT_SIGNATURE_DIFFS.md](docs/B3_COMPAT_SIGNATURE_DIFFS.md) / [docs/RITUAL_DRESS_REHEARSAL.md](docs/RITUAL_DRESS_REHEARSAL.md) | ownership split, the compat signature-diff contract, the ritual rehearsal record |
| [docs/V1_TAG_RITUAL.md](docs/V1_TAG_RITUAL.md) | the mechanical v1.0.0 tag ritual for the formal gate date |
| [docs/T1-T7_OMNIDECIDE_SPEC.md](docs/T1-T7_OMNIDECIDE_SPEC.md) | the original T1–T7 OmniDecide specification |
| [docs/TRIAGE_CALIBRATION_WORKFLOW.md](docs/TRIAGE_CALIBRATION_WORKFLOW.md) | how budgets are calibrated as outcome data arrives |
| [CHANGELOG.md](CHANGELOG.md) | release history and the sprint catch ledger |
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

OmniCheck was **created with the help of artificial intelligence**, under
human-owned specs and a full deterministic gate at every wave. The author
directs each sprint and approves every rule's semantic boundary; the AI is
the implementer, never the arbiter. Every wave landed only behind the full
gate — deterministic tests, byte-identical double-run self-scans, the
evidence-ledger `oc gate`, the docs audit and the grammar-table verifier —
all re-runnable today ([docs/VERIFICATION.md](docs/VERIFICATION.md)).

The sprint ledgers record each wave and the catches the gate raised against
the AI-drafted engine; [CHANGELOG.md](CHANGELOG.md) holds the appended
ledgers. The discipline, not the model, is the quality claim: the shipped
analyzer is deterministic C11 with **no model, no heuristics and no
wall-clock in the verdict path**.
