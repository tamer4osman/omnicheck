# Verification and evidence

OmniCheck's quality claim is **evidence, not vibes**: every milestone gate is
a re-runnable script whose verdict JSON is committed, and the ordinary CI
re-proves the contract on every push. This document collects the gates,
what each one proves, and how to reproduce them locally.

- [The CI gate](#the-ci-gate)
- [The build matrix](#the-build-matrix)
- [Gate-day dogfood chain](#gate-day-dogfood-chain)
- [Milestone acceptance harnesses](#milestone-acceptance-harnesses)
- [Fuzz suite](#fuzz-suite)
- [Self-scan gate](#self-scan-gate)
- [Vendored kernel self-checks](#vendored-kernel-self-checks)
- [Determinism corpus](#determinism-corpus)
- [Validation corpora](#validation-corpora)
- [Security assessment](#security-assessment)
- [Milestones and gate dates](#milestones-and-gate-dates)
- [Reproduce locally](#reproduce-locally)

## The CI gate

`.github/workflows/ci.yml` runs four job groups on every push to `main` and
on every pull request:

| Job | What it proves |
| --- | --- |
| `build-test` (matrix: ubuntu gcc, ubuntu clang, macOS clang) | Configure with `-DOC_WERROR=ON`, build, and run the full `ctest --preset default` suite. |
| `self-scan` | The tool scans its own `src include` tree with **0 errors, 0 warnings, 0 parse errors** under the recorded repo policies (`OC023.max_params=9`, `OC022.max_depth=6`, `OC024.max_complexity=32`). |
| `sanitizers` | Configure `sanitize` with `-DOC_WERROR=ON`, build, and run the full suite under ASan+UBSan+LSan with `detect_leaks=1`. |
| `format` | `clang-format-19` check over the tree (`scripts/check-format.sh`). |

The three build-test cells are the portable matrix; the sanitizer job is the
memory-safety gate; the self-scan is the dogfood gate; the format job is the
style gate. A YAML or shell regression in the workflow itself is a real
defect: the workflow is parsed and executed, not assumed.

## The build matrix

The M5 audit proved the four-cell matrix below at the SPRINT-24 tree. The
current tree re-proves the default cell with **51/51** ctest entries at the
SPRINT-32 tree (gcc 15.2, Release, `-Werror`, zero warnings); CI re-runs the
portable matrix on every push.

| Cell | Compiler | Configuration | Result at the SPRINT-24 tree (2026-11-23) |
| --- | --- | --- | --- |
| default | gcc 14.2 | Release, `-Werror` | 38/38 ctest entries |
| sanitize | gcc 14.2 | ASan+UBSan+LSan | 37/38 — `test_fuzz` SIGKILLed by the host's documented 4 GiB cgroup; green in Release and on unrestricted hosts |
| clang-release | clang 19.1.7 | Release, `-Werror` | full suite green (last full four-cell proof: M5 audit) |
| clang-sanitize | clang 19.1.7 | ASan+UBSan+LSan | full suite green (last full four-cell proof: M5 audit) |

Cross-compiler report bytes: identical (M1 carried item, closed with
committed evidence). The M5 determinism audit re-proven at the SPRINT-24
tree: ONE report digest across all cells, worst Release wall **14.6 s** vs
the 90 s budget (`docs/evidence/m5_gate_verdict.json`).

The current suite has **51 ctest entries per cell** (49 first-party suites +
2 vendored kernel suites). The vendored kernel's own suites add **583
in-repo checks** per cell (`odk_smoke_test` 373 + `odk_spine_test` 210),
clean under ASan+UBSan+LSan.

## Gate-day dogfood chain

Each milestone gate's OWN pre-condition chain was executed through the
mechanized runner (`scripts/acceptance/gate_day_runner.py`), one evidence
bundle per gate under `docs/evidence/gate_day/`:

```mermaid
flowchart LR
    W["tree-clean<br/>no dirty entries"] --> M["four-cell matrix<br/>full suite per cell"]
    M --> H["gate harnesses<br/>m2 + m3 + m4 + m5"]
    H --> A["determinism audit<br/>one digest, budget check"]
    A --> D["docs completeness<br/>100 percent derived from code"]
    D --> P["package + smoke<br/>byte-identical artifact"]
```

M1 (2026-11-18), M2–M4 (2026-11-19) and M5 (re-audited 2026-11-19 →
2026-11-23 at each adoption) are all green — 6/6 steps per bundle. The ritual
caught **four real defects in its own machinery** on its first runs (an
LSan-reachable arena leak, a runner bug on the first harness-bearing gate, a
"2 distinct digests" audit artifact, and a mutation-JSON control-character
escape); each was fixed and committed BEFORE the affected gate was re-proven
green.

The record is in [docs/GATE_DAY_DOGFOOD.md](GATE_DAY_DOGFOOD.md).

## Milestone acceptance harnesses

| Harness | Gate | Reference (pinned) | Result |
| --- | --- | --- | --- |
| `m2_gate.py` | M2 Alpha | eslint `21026992e3520869b31ca4500905665942bb2cf0`, `lib/` = 394 files / 107,039 LOC TS/JS | 5 rules firing, 10 runs byte-identical, 0.60 s wall (budget 60 s) |
| `m3_gate.py` | M3 Beta | psf/black `c0e143e75443afd3be50c3b63ed2ee2fd108f509`, `src/black` = 25 files / 16,731 LOC Python | 25/25 analyzed, 0 parse errors, 257 findings across 7 rules, 70 import edges resolved |
| `m4_gate.py` | M4 RC | committed demo fixtures | CRAP leaderboard live on both packs; mutation 10 mutants → 9 killed, exactly 1 survivor (the unchecked arg-swap); compat gate BREAKING/SAFE verdicts; supply-chain findings on seeded fixture |
| `m5_gate.py` | M5 GA | 10k generated corpus | one digest across cells; worst Release wall 14.6 s vs 90 s budget; docs 100%; packaged binary smoke byte-identical |

The harnesses are re-runnable; the committed verdicts are in
`docs/evidence/`.

## Fuzz suite

`tests/test_fuzz.c` layers three deterministic targets:

1. Seeded byte-mutations of the example corpus scanned twice in-process
   (byte-identical reports required).
2. A committed adversarial corpus through the real binary.
3. Malformed-JSON attacks on the strict parser and the coverage/OSV loaders.

Exit codes stay in {0, 1, 2}; every exit 2 names its parse errors. The fuzz
suite runs in every build cell.

## Self-scan gate

The `self-scan` CI job builds the tool and runs:

```sh
./build/default/oc check src include --packs-dir packs \
  --config OC023.max_params=9 --config OC022.max_depth=6 \
  --config OC024.max_complexity=32 --format json
```

The gate requires **zero errors, zero warnings and zero parse errors** in
the JSON report. The info findings are triage candidates; `--fail-on`
defaults to warn. At the SPRINT-26 close the scan held 46 info findings; at
the SPRINT-32 tree it holds 82 — all triage candidates, none gating. The
full record is [docs/SPRINT-26.md](SPRINT-26.md).

The recorded policies are repo decisions, not severity games: the
reader/extractor seams legitimately carry 6–9 homogeneous parameters, the
C-family `else-if` chains parse as nested ifs, and the parser/descriptor
seam carries the measured cognitive-complexity band. The workflow comments
record the reasoning.

## Vendored kernel self-checks

The kernel's own suites run unmodified from the vendored root:

- `odk_smoke_test` — 373 checks.
- `odk_spine_test` — 210 checks.

That is **583 checks green in-repo**, clean under ASan+UBSan+LSan.
`test_triage_real` drives the real provider end-to-end in every build cell
when `OMNICHECK_TRIAGE_PROVIDER` is set.

## Determinism corpus

The M5 determinism audit generates a **10,000-file corpus**, scans it in
every build cell, and asserts ONE report digest across cells. The committed
verdict records:

- generated-corpus digest `a4ec9ac9…37ecc`,
- ONE report digest across all build cells,
- worst Release wall **14.6 s** single-core against the 90 s budget
  (re-proven at the SPRINT-24 tree).

The audit is in `scripts/` and the verdict is in
`docs/evidence/m5_gate_verdict.json`. `oc gate` additionally performs a
double scan in the ordinary decision workflow.

## Validation corpora

Every language is gated against a pinned upstream corpus — real codebases,
not toys. Verdict JSONs live in
`docs/evidence/*_corpus_gate_verdict.json` (all `all_pass: true`;
parse-error counts are the honest grammar boundary — named, classified,
never silently dropped).

The full corpus table (13 corpora, analyzed file counts, import edges,
determinism runs and wall times) is in
[docs/PROJECT_STATS.md](PROJECT_STATS.md#external-validation-corpora). The
scale story in one line: the analyzer handled the **Scala 3 compiler
codebase** — 14,872 files, 131,995 resolver edges, zero targets outside the
analyzed set — in 168 s single-core, byte-identical across runs.

## Security assessment

A dedicated adversarial assessment of v0.3.0 found five High-severity
defects and two Medium-hygiene defects. All seven are fixed in this tree,
and every fix preserves the contract: fail loud, never fail open;
byte-identical output on legitimate input. The full write-up, the
before/after measurements and the verification harness are in
[docs/SECURITY.md](SECURITY.md).

## Milestones and gate dates

Formal gate dates come from the project plan (Table 9) and are unchanged;
all chains were rehearsed early per the rehearse-early convention.

```mermaid
gantt
    title Milestone gates - chains rehearsed green, formal dates unchanged
    dateFormat YYYY-MM-DD
    axisFormat %Y-%m
    section Rehearsals 2026
    M1 gate review chain green            :done, r1, 2026-11-18, 1d
    M2-M5 gate-day dogfood green          :done, r2, 2026-11-19, 2d
    M5 re-audits at each adoption         :done, r3, 2026-11-20, 4d
    section Formal gates 2027
    M2 Alpha - eslint corpus              :milestone, f1, 2027-02-28, 0d
    M3 Beta - black corpus                :milestone, f2, 2027-05-31, 0d
    M4 RC - coverage and mutation gates   :milestone, f3, 2027-09-30, 0d
    M5 GA - v1.0.0 tag ritual             :milestone, f4, 2027-12-31, 0d
```

The v1.0.0 tag is NOT cut early: the mechanical ritual is
[docs/V1_TAG_RITUAL.md](V1_TAG_RITUAL.md) and executes on the formal gate
date (steps 7–9 are human-owned by design).

## Reproduce locally

Prerequisites: CMake ≥ 3.16, a C11 compiler, `python3` for the acceptance
scripts. A fresh clone builds offline after `scripts/vendor.sh`.

```sh
./scripts/vendor.sh
cmake --preset default -DOC_WERROR=ON
cmake --build --preset default -j
ctest --preset default
```

Sanitizers:

```sh
cmake --preset sanitize -DOC_WERROR=ON
cmake --build --preset sanitize -j
ASAN_OPTIONS=detect_leaks=1 ctest --preset sanitize
```

Determinism and docs gates:

```sh
python3 scripts/audit_docs.py
python3 scripts/acceptance/m5_gate.py      # the 10k-corpus determinism audit
```

Self-scan:

```sh
./build/default/oc check src include --packs-dir packs \
  --config OC023.max_params=9 --config OC022.max_depth=6 \
  --config OC024.max_complexity=32
```

Gate-day chain (one bundle per gate):

```sh
python3 scripts/acceptance/gate_day_runner.py
```

## See also

- [docs/PROJECT_STATS.md](PROJECT_STATS.md) — LOC, external boundary and
  validation corpora.
- [docs/SECURITY.md](SECURITY.md) — the adversarial assessment.
- [docs/GATE_DAY_DOGFOOD.md](GATE_DAY_DOGFOOD.md) — the rehearsal record.
- [docs/SCREENSHOTS.md](SCREENSHOTS.md) — the byte-exact capture pipeline.
