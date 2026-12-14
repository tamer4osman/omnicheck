# Project statistics and external boundary

All first-party numbers here are **derived from the tree** by
`scripts/audit_docs.py`; the docs gate fails on drift. The audit fixes the
component set: `src/passes/` is listed separately for visibility but is a
subset of `src/`, not re-summed (the SPRINT-8 table double-counted it). The
first-party view excludes vendored third-party trees; those are accounted
for separately in [The external boundary](#the-external-boundary).

- [First-party LOC](#first-party-loc)
- [Component definitions](#component-definitions)
- [Headline counts](#headline-counts)
- [The external boundary](#the-external-boundary)
- [External validation corpora](#external-validation-corpora)
- [Freshness and regeneration](#freshness-and-regeneration)

## First-party LOC

| Component | Files | Lines of code |
| --- | ---: | ---: |
| `src/` implementation (excl. passes) | 49 | 37,499 |
| `src/passes/` built-in rules (41) | 41 | 4,796 |
| `include/oc/` public C11 API | 40 | 3,425 |
| `tools/` provider, auditor, mock | 4 | 1,076 |
| `tests/` suites (fixtures excluded) | 49 | 21,697 |
| `scripts/` acceptance + packaging + screenshot pipeline | 48 | 15,832 |
| `packs/` declarative language packs (15) | 15 | 815 |
| `templates/` CI gate templates | 3 | 194 |
| **Total first-party** | **249** | **85,334** |

```mermaid
pie title OmniCheck first-party code distribution (85,334 LOC)
    "src implementation" : 37499
    "public API headers" : 3425
    "analysis passes (41 rules)" : 4796
    "tools: provider, auditor, mock" : 1076
    "test suites" : 21697
    "acceptance + packaging scripts" : 15832
    "declarative language packs" : 815
    "CI gate templates" : 194
```

The test suites are the largest single component, which is the intended
shape: the project's claim is re-runnable evidence, and the tests are where
that evidence lives.

## Component definitions

The audit derives each row with explicit file filters:

| Component | Definition |
| --- | --- |
| `src/` implementation | `src/**/*.c|h`, excluding `src/passes/*.c` |
| `src/passes/` | `src/passes/*.c` (the rule files; `passes.h` stays in `src/`) |
| `include/oc/` | `include/**/*.h` |
| `tools/` | all files under `tools/` |
| `tests/` | `tests/*.c` only (suites; fixtures excluded, including `tests/fixtures*`) |
| `scripts/` | `scripts/**/*.py` + `scripts/**/*.sh` |
| `packs/` | `packs/*/pack.json` |
| `templates/` | all files under `templates/` |

Vendored trees, `build/`, `work/`, `dist/`, `docs/`, `examples/`, `npm/` and
`.github/` are excluded. `npm/` and `dist/` are shipped artifacts, not
sources.

The audit compares the derived total against the README's
`**Total first-party**` row. A drift is a gate failure, not a warning.

## Headline counts

- **41 analysis rules** (OC001–OC041), **17 CLI command entry points** (the
  docs audit derives 15 from the usage text; `replay` and `roadmap` are
  dispatched but not on their own usage line), **15 languages**, **14
  published `omnicheck.*` schemas** (`report/v0`, `pack/v0`, `compat_report/v1`,
  `mutation_report/v0`, `mutation_cache/v0`, `osv_snapshot/v0`,
  `reportdiff/v0`, `spine/v0`, `roadmap/v0`, `churn/v0`, `evidence/v0`,
  `config/v0`, `baseline/v0`, `rulecard/v0`) plus the SPRINT-28
  `spine.suppress`/`spine.replayall` receipts and the `brain.*` store
  documents.
- **15 languages** registered across **14 vendored grammar trees** (the
  TypeScript repo ships the `typescript` and `tsx` grammars from one source
  tree): JavaScript, TypeScript, TSX, Python, Go, Java, C#, Rust, Ruby, PHP,
  C, C++, Kotlin, Swift, Scala.
- **51 ctest entries per build cell** (49 first-party suites + 2 vendored
  kernel suites); the vendored OmniDecide kernel's own suites add **583
  in-repo checks** per cell.
- **10,000-file determinism corpus**: generated-corpus digest
  `a4ec9ac9…37ecc`, ONE report digest across all build cells, worst Release
  wall **14.6 s** single-core against the 90 s budget (re-proven at the
  SPRINT-24 tree, `docs/evidence/m5_gate_verdict.json`).
- **Pinned upstream validation corpora**: every language family is gated
  against a real codebase; see
  [External validation corpora](#external-validation-corpora).

## The external boundary

Vendored third-party components — pinned, provenance-documented, never
edited. The OmniDecide kernel is committed and integrity-pinned per file;
the grammar trees are `.gitignore`d **by design** and re-provisioned
byte-exact by `scripts/vendor.sh` (dual-source proof: git tag ↔ npm tarball,
per grammar, in `THIRD_PARTY_NOTICES.md`).

| Component | Upstream | Pin | License | Role |
| --- | --- | --- | --- | --- |
| tree-sitter runtime | `tree-sitter/tree-sitter` | `v0.27.2` | MIT | parser runtime (C API) |
| 14 grammar trees → 15 languages | see the [language matrix](LANGUAGE_PACKS.md#the-15-language-capability-matrix) | per-language tags | MIT | parsing + external scanners |
| OmniDecide-C kernel | vendored zip, `PROVENANCE.md` | `VENDOR.sha256` (97 pinned files) | Apache-2.0 | rank-only triage sidecar + explain auditor |

Post-vendor footprint ≈ 312 MB across 16 trees (`du -sb third_party`,
dominated by generated parser tables and prebuilt npm bindings); the tracked
repository stays ~8 MB and a fresh clone rebuilds everything offline.

The boundary rule is simple: **vendored sources are never edited**. A
grammar or kernel fix is a pin upgrade with a new provenance record, not a
local patch.

## External validation corpora

Every language is gated against a pinned upstream corpus — real codebases,
not toys. Verdict JSONs live in
`docs/evidence/*_corpus_gate_verdict.json` (all `all_pass: true`;
parse-error counts are the honest grammar boundary — named, classified,
never silently dropped).

| Corpus (upstream) | Language | Analyzed files | Import edges | Determinism runs | Wall (budget) |
| --- | --- | ---: | ---: | ---: | --- |
| eslint `21026992…` `lib/` (M2 Alpha) | TS/JS | 394 / 107,039 LOC | — | 10 byte-identical | 0.60 s (60 s) |
| psf/black `c0e143e…` `src/` (M3 Beta) | Python | 25 / 16,731 LOC | 70 resolved | byte-identical | — |
| golang.org/x/net v0.27.0 (Debian) | Go | 439 | — | 5 | — |
| google/gson 2.11.0 | Java | 202 | — | 5 | — |
| mono/mcs 6.8.0.105 (26 class libraries) | C# | 3,704 | — | 3 | — |
| tokio 1.43.1 (Debian) | Rust | 516 | 779 | 5 | — |
| ruby-sequel 5.63.0 (Debian) | Ruby | 280 | 94 | 5 | — |
| php-phpseclib3 3.0.19 (Debian) | PHP | 334 | 0 (PSR-4 out of corpus) | 5 | — |
| curl 7.88.1 (Debian orig) | C (+.h routing) | 804 | 2,218 | 5 | — |
| abseil 20240722.0 (Debian orig) | C++ | 817 | 21 | 5 | — |
| ktorio/ktor 3.0.1 | Kotlin (+23 .h → C) | 2,015 | 114,635 | 5 | 10.7 s (60 s) |
| apple/swift-argument-parser 1.5.0 | Swift | 146 | 3,294 | 5 | 0.9 s (60 s) |
| scala/scala3 3.3.1 (+582 .java → Java) | Scala | 14,872 | 131,995 | 2 | 168 s (300 s) |

The scale story in one line: the analyzer handled the **Scala 3 compiler
codebase** — 14,872 files, 131,995 resolver edges, zero targets outside the
analyzed set — in 168 s single-core, byte-identical across runs.

The corpora are pinned by upstream text: a version or commit id in the
evidence JSON, never "latest". The M2/M3 rows are the formal milestone
references; the rest are the per-language adoption gates.

## Freshness and regeneration

The LOC table and the docs-completeness verdict are generated artifacts:

```sh
python3 scripts/audit_docs.py
```

The audit writes `docs/evidence/docs_completeness.json` and exits `0` iff
every rule, CLI command, schema and pack id is documented and the LOC total
matches the tree.

**Platform note.** The audit's component filters assume `/` path separators.
Run it under Linux/WSL (the CI environment); on Windows, `os.path.relpath`
returns `\` separators, the `src/passes/` and `tests/fixtures` exclusions do
not match, and the derived LOC is inflated. This is a portability limitation
of the audit script, not a tree change.

## See also

- [docs/VERIFICATION.md](VERIFICATION.md) — the gates that consume these
  numbers.
- [docs/LANGUAGE_PACKS.md](LANGUAGE_PACKS.md) — the language matrix.
- [docs/ARCHITECTURE.md](ARCHITECTURE.md) — the engineering contract.
- `docs/evidence/` — committed verdict JSONs and digests.
