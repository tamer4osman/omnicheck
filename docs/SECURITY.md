# Security hardening (v0.3.0 assessment)

A dedicated adversarial security assessment of OmniCheck v0.3.0 (commit
`51d4e49`) found five High-severity defects and two Medium-hygiene defects.
All seven are fixed in this tree. Every fix preserves the project contract:

> **Fail loud, never fail open. Byte-identical output on legitimate input.**

This document is the full record: the threat model, the findings, the fixes,
the verification evidence and how to re-run the adversarial fixtures.

- [Threat model](#threat-model)
- [Findings](#findings)
- [Verification evidence](#verification-evidence)
- [Behavioural notes](#behavioural-notes)
- [Reproduce the harness](#reproduce-the-harness)
- [Patch and write-up](#patch-and-write-up)
- [Current posture](#current-posture)

## Threat model

OmniCheck parses untrusted source trees, manifests, coverage reports, OSV
snapshots and JSON artifacts. The assessment assumed an attacker who can:

- commit a hostile source file, manifest or coverage report to an analyzed
  repository;
- craft a JSON artifact (report, baseline, spine, OSV snapshot) that the tool
  loads;
- cause signals or timeouts during a mutation run (CI cancellation, SIGKILL,
  SIGINT);
- choose path names, import specifiers and nesting shapes to trigger
  quadratic or unbounded work.

The invariants under attack:

1. **Bounded memory.** No input may cause unbounded allocation or O(n²)
   growth that turns a scan into an OOM.
2. **Bounded recursion.** No input may blow the C stack.
3. **Bounded time.** No input may hang the analyzer in a super-linear walk.
4. **Source integrity.** A mutation run may never leave the user's working
   tree corrupted, even if the process is killed mid-run.
5. **Defined behaviour on empty inputs.** No undefined behaviour on empty
   file sets.
6. **Loud failure.** Hostile input fails with a specific, actionable message
   and exit code 2 — never a crash, a hang or a silent exit 0.

## Findings

| ID | Severity | File | Defect | Fix |
| --- | --- | --- | --- | --- |
| H-1 | High (CVSS 7.5) | `src/json.c` | JSON key/value/item vectors were reallocated and copied on **every** append inside an arena that never reclaims: a 30,000-field `package.json` costed O(n²) bytes (measured 3,626 MiB RSS → OOM). | Geometric doubling with a hard 1,000,000 field/item budget (`OC_JSON_MAX_ENTRIES`) that fails the parse loudly. |
| H-2 | High (CVSS 7.5) | `src/parser_ts.c` | `rust_use_expand` recursed once per use-tree nesting level with no depth limit: a 100,000-deep `use` tree blew the C stack (SIGSEGV, ASan-confirmed). | Explicit depth budget `OC_RUST_USE_MAX_DEPTH 256`; exceeding it aborts the parse loudly. |
| H-3 | High (CVSS 7.5) | `src/coverage.c` | The Go coverprofile loader derived a malloc size from the record's end line: a 47-byte input claiming `1.1,1000000000.0` requested ~4 GB (measured 3,615 MiB → SIGKILL). | `OC_COV_MAX_LINE 10,000,000` sanity bound; hostile records fail the load loudly. |
| H-4 | High (CVSS 8.1) | `src/mutate.c` | Mutants were spliced straight into working-tree sources and restored only on the happy path: SIGKILL/SIGINT/CI-timeout mid-run **permanently corrupted the user's source file**. | Four crash-safety layers: fsync'd journal armed before the first splice, atomic temp-file+rename writes with permission bits preserved via `fchmod`, async-signal-safe SIGINT/SIGTERM/SIGHUP/SIGQUIT restore handlers, and startup recovery that restores pristine bytes and mode from a journal left by a dead run. |
| H-5 | High (CVSS 7.5) | `src/parser_ts.c` | Adversarially deep syntax trees drove the vendored tree-sitter query engine quadratic: a 1 MB nested-call JS chain hung >150 s. | One linear arena-stack DFS measures tree depth before any cursor runs; deeper than `OC_TS_MAX_TREE_DEPTH 8192` the file is refused loudly before the quadratic cost is paid. |
| M-10 | Medium (hygiene) | `src/coverage.c`, `src/dup.c` | `qsort(NULL, 0, ...)` on empty file sets is undefined behaviour. | NULL/empty guards around the affected call sites. |
| T16 | Medium (hygiene) | `src/coverage.c` | Same `qsort` UB in the second loader path. | Same guard. |

### H-1 · JSON vector growth (src/json.c)

The strict parser builds an arena DOM. The original append path reallocated
and copied the key/value/item vectors on every append; because the arena
never reclaims, a 30,000-field `package.json` cost O(n²) bytes. The fix uses
geometric doubling and a hard entry budget. A hostile file now fails the
parse loudly instead of exhausting memory.

### H-2 · Rust use-tree recursion (src/parser_ts.c)

`rust_use_expand` recursed once per use-tree nesting level. A 100,000-deep
`use` tree exhausted the C stack. The fix adds an explicit depth budget;
exceeding it aborts the parse loudly. The same discipline is why the parser
never "recovers" a tree and then shape-analyzes it.

### H-3 · Go coverprofile allocation (src/coverage.c)

The loader derived a malloc size from the record's end line without a bound.
A 47-byte input could request ~4 GB. The fix adds a sanity bound
(`OC_COV_MAX_LINE`); hostile records fail the load loudly.

### H-4 · Mutate crash safety (src/mutate.c)

The mutation engine splices mutants into working-tree sources. The original
restore path ran only on the happy path, so SIGKILL/SIGINT/CI timeout could
leave a corrupted source file. The fix has four layers:

1. An fsync'd journal is armed before the first splice.
2. Writes are atomic temp-file+rename with permission bits preserved.
3. Async-signal-safe handlers restore on SIGINT/SIGTERM/SIGHUP/SIGQUIT.
4. Startup recovery restores pristine bytes and mode from a journal left by
   a dead run.

A killed run can lose the mutant, never the source.

### H-5 · Deep syntax tree quadratic (src/parser_ts.c)

The vendored tree-sitter query engine went quadratic on adversarially deep
syntax trees (a 1 MB nested-call JS chain hung >150 s). The fix measures
tree depth with one linear arena-stack DFS *before* any cursor runs; deeper
than `OC_TS_MAX_TREE_DEPTH 8192` the file is refused loudly. The guard is
linear and runs before the quadratic cost.

### M-10 / T16 · qsort UB

`qsort(NULL, 0, ...)` is undefined behaviour even with a zero count. The
fix adds NULL/empty guards around both loader call sites.

## Verification evidence

- `ctest`: **51/51 pass** on the Release preset — zero regressions.
- The adversarial fixtures from the assessment all pass: the 30,000-dep
  `package.json`, the 47-byte Go coverprofile bomb, 200,000-deep nested
  calls, 20,000-deep arrow chains, the 100,000-deep Rust use-tree, and
  SIGKILL + SIGINT during mutate. Results: bounded memory, loud exit codes,
  no hangs, source files always restored with their original permission
  bits.
- The harness (`patches/kill_highs_verification_harness.py`) regenerates the
  fixtures itself and scores **6/6 against the packaged binary**.
- **Byte-stability sweep**: `oc check` output is byte-identical (and
  exit-code-identical) between the pristine v0.3.0 binary and the fixed
  binary across 16 corpora (examples + all language fixture trees).
- Both presets build clean (`default` Release, `sanitize` ASan+UBSan);
  sanitizers report **zero** errors on the hot paths.

The full write-up with before/after measurements is in
[FIXES.md](../FIXES.md). The complete patch against pristine v0.3.0 is
`patches/omnicheck-v0.3.0-security-fixes.patch`.

## Behavioural notes

Deep or hostile inputs now fail with a specific, actionable message and exit
code 2 instead of crashing or hanging:

- JSON entry budget exceeded → parse failure with the limit named.
- Rust use-tree deeper than 256 → parse abort with the depth named.
- Go coverprofile line beyond the bound → load failure with the bound named.
- Syntax tree deeper than 8192 → file refused before the quadratic walk.
- Empty file sets → defined behavior, no `qsort(NULL, 0, ...)`.

`oc mutate` creates two transient files next to a target while a mutant is
applied (`<file>.oc-mutate-journal`, `<file>.oc-mutate-tmp`). Both are
removed on every normal path, and a journal that survives a crash is
consumed by the next run's startup recovery. If a journal is present, the
next run restores the pristine bytes and mode before doing anything else.

## Reproduce the harness

```sh
python3 patches/kill_highs_verification_harness.py
```

The harness regenerates the adversarial fixtures and scores the packaged
binary. It is the same harness used in the assessment; the `6/6` result is
the pass condition. The fixtures are intentionally hostile and should be
run in a disposable workspace.

## Patch and write-up

- Full write-up: [FIXES.md](../FIXES.md).
- Patch against pristine v0.3.0:
  `patches/omnicheck-v0.3.0-security-fixes.patch`.
- Assessment scope: v0.3.0, commit `51d4e49`.

The patch is kept as a unit so a downstream consumer of v0.3.0 can apply the
fixes without taking the later feature surface.

## Current posture

- The `sanitizers` CI job runs the full suite under ASan+UBSan+LSan with
  `detect_leaks=1` on every push.
- The fuzz suite runs seeded byte-mutations, the adversarial corpus and
  malformed-JSON attacks in every build cell.
- The parser refuses over-budget trees before the quadratic walk; JSON,
  coverage and OSV loaders have explicit bounds.
- Mutation runs are crash-safe by journal + signal handlers + startup
  recovery.
- The self-scan gate requires zero errors, zero warnings and zero parse
  errors.

The security posture is not a one-time audit: the ordinary gates re-prove
the memory and failure contracts on every push. See
[docs/VERIFICATION.md](VERIFICATION.md) for the gate map.

## See also

- [FIXES.md](../FIXES.md) — the before/after write-up.
- [docs/VERIFICATION.md](VERIFICATION.md) — CI, sanitizers and the fuzz
  suite.
- [docs/ENGINE.md](ENGINE.md) — the memory strategy and parse-error
  contract.
