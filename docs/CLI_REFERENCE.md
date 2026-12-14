# CLI reference

`oc` is one binary with one analysis pipeline behind every command. LSP and
MCP sessions, `oc check`, `oc graph` and `oc gate` all run the same scan
seam (`oc_scan_run`), so findings are byte-identical across surfaces for the
same inputs. This reference documents the shipped command surface; the
usage text in `src/cli/main.c` is the executable version.

- [Exit-code contract](#exit-code-contract)
- [Configuration and precedence](#configuration-and-precedence)
- [Commands](#commands)
- [Shared options](#shared-options)
- [Output formats](#output-formats)
- [Rule configuration keys](#rule-configuration-keys)
- [Presets](#presets)
- [Environment variables](#environment-variables)
- [Published artifacts and schemas](#published-artifacts-and-schemas)
- [Workflow recipes](#workflow-recipes)
- [CI templates](#ci-templates)
- [Packaging and the npm shim](#packaging-and-the-npm-shim)

## Exit-code contract

| Code | Meaning |
| ---: | --- |
| `0` | Clean run: no findings at/above the threshold, or the command's verdict is SAFE. |
| `1` | The command found what it was asked to gate on: findings at/above `--fail-on` (check), `BREAKING` (compat), surviving mutants (mutate), a mismatch (replay/gate), or a gate failure. |
| `2` | Tool error, usage error, or files that did not parse cleanly. A broken file can never produce a silent exit-0 run. |

`oc lsp` and `oc mcp` are server loops; they do not use the exit-code
contract while serving. `oc --version` and `oc --help` exit `0`.

Parse errors are named records in the report (`parse_errors`, with
`error_nodes`, `first_line`, `first_column`) and are counted in
`meta.files_with_parse_errors`. A recovered tree is never shape-analyzed.

## Configuration and precedence

The project config is `.omnicheck.json` (`omnicheck.config/v0`). It is
discovered by walking from the current working directory upward; the
nearest file wins. Written by `oc init`:

```sh
oc init --preset balanced
```

Precedence, highest first:

1. The explicit command line (`--config K=V`, `--fail-on`, paths, …).
2. `.omnicheck.json` discovered from the CWD upward.
3. The rule registry defaults.

Unknown config keys and wrong schemas refuse loud (exit 2). The config
carries `packs_dir`, `fail_on`, `policy` and the preset name; the policy is
the rule-budget map.

## Commands

### `oc check [paths...]`

The analyzer. Discovers, parses, resolves, runs OC001–OC041, and prints the
deterministic report (`omnicheck.report/v0`) as JSON, human text, LLM
Markdown or reproducible SARIF.

```sh
oc check examples --packs-dir packs
oc check . --format human --fail-on warn
oc check . --format sarif > omnicheck.sarif
```

Key options:

| Option | Meaning |
| --- | --- |
| `--packs-dir DIR` | Language pack directory (default: `$OC_PACKS_DIR` or `./packs`). |
| `--config K=V` | Rule budget override, repeatable (e.g. `--config OC001.max_lines=40`). |
| `--coverage FILE` | Compose a coverage report, repeatable. Enables OC007, the CRAP leaderboard and graph coverage fields. |
| `--osv-snapshot FILE` | Vendored OSV snapshot for OC009 (`omnicheck.osv_snapshot/v0`); the snapshot date is echoed into report meta. |
| `--triage` | Enable the OmniDecide rank-only sidecar (fail-open; also needs `OC_OMNIDECIDE_BIN`). |
| `--triage-embedded` | Run triage with the in-process embedded kernel; byte-identical protocol v0. The sidecar keeps absolute precedence when `OC_OMNIDECIDE_BIN` is set. |
| `--triage-explain` | Attach the 9 kernel rationale channels per finding (requires `--triage-embedded`; fail-open). |
| `--triage-brain` | Consult the brain memory for experience-adjusted ranks (fail-open). |
| `--triage-lexicon FILE` | Kernel lexicon pack, repeatable; sha256 recorded in the report. A kernel refusal is loud. |
| `--triage-model FILE` | Kernel scoring-model file (128-byte v1); sha256 recorded. A kernel refusal is loud. |
| `--spine-gate` | Dismissal receipts annotate findings and gate the exit code. |
| `--spine-file F` | Spine store override (default `.oc-spine.json`). |
| `--baseline F` | The ratchet artifact (`omnicheck.baseline/v0`): baselined findings are annotated and skip the exit policy. Missing/corrupt F fails closed. |
| `--fail-on LEVEL` | Exit-1 threshold: `info`, `warn` (default) or `error`. |
| `--format FMT` | `json` (default), `human`, `llm` (kernel-minified Markdown) or `sarif` (SARIF 2.1.0). |

Exit codes: `0` clean, `1` findings at/above `--fail-on`, `2` tool/parse
error.

### `oc graph [paths...]`

Dumps the unified graph as JSON: file/function/class/variable nodes and
import edges. Function nodes carry `complexity`, plus `coverage_pct` and
`crap` when coverage is composed.

```sh
oc graph . --packs-dir packs --coverage coverage/v8.json
```

Options: `--packs-dir`, `--coverage` (repeatable). Exit codes: `0` / `2`.

### `oc packs [--packs-dir DIR]`

Lists every loaded language pack exactly as registered: schema, id,
grammar, extensions, entry points and enabled passes. This is the quickest
way to inspect the live registry.

```sh
oc packs --packs-dir packs
```

Exit codes: `0` / `2`.

### `oc lsp [--packs-dir DIR] [--config K=V]`

LSP 3.17 server over stdio. Publishes diagnostics and serves document
symbols from the same scan pipeline. Use it from an editor client; the
process stays in its server loop.

### `oc mcp [--packs-dir DIR] [--config K=V]`

MCP tools server over stdio (`scan`, `findings`, `rules`) so AI assistants
consume the same deterministic findings. The process stays in its server
loop.

### `oc compat --baseline DIR --current DIR`

The breaking-change gate. Diffs the public surface of two analysis roots
(signature changes and removals), prints `omnicheck.compat_report/v1`, and
exits `1` on a `BREAKING` verdict.

```sh
oc compat --baseline tests/fixtures/compat/v1 \
          --current tests/fixtures/compat/v2 --packs-dir packs
```

Options: `--packs-dir`. Exit codes: `0` SAFE, `1` BREAKING, `2` tool error.

### `oc diff --baseline R1.json --current R2.json`

Compares two scan reports by finding fingerprint: introduced / resolved /
persistent. `--semantic` adds the advisory kernel scores for the introduced
set when the kernel is embedded. Prints `omnicheck.reportdiff/v0`.

```sh
oc diff --baseline before.json --current after.json
```

Exit codes: `0` / `2`.

### `oc mutate [paths...] --test-cmd CMD`

The mutation engine. Generates operator mutants, runs the test suite per
mutant, and reports survivors. The verdict cache is content-hash keyed.

```sh
oc mutate src --test-cmd "ctest --preset default" --timeout 30 --cache .oc-mutation-cache.json
```

Options:

| Option | Meaning |
| --- | --- |
| `--test-cmd CMD` | Suite command run per mutant (required). |
| `--timeout S` | Per-mutant timeout in seconds (default 30). |
| `--cache FILE` | Per-mutant verdict cache (`omnicheck.mutation_cache/v0`). |
| `--coverage FILE` | Compose coverage for the mutation run. |
| `--max-mutants N` | Cap executed mutants (`0` = all; default 0). |

Exit codes: `0` all killed, `1` mutants survived, `2` tool error. Mutants
are spliced with crash safety (journal before splice, atomic writes, signal
handlers, startup recovery); see [docs/SECURITY.md](SECURITY.md#findings).

### `oc brain create|record|advise|merge|info|entries|discard|reset|save`

The advisory experience memory (`omnicheck.brain.*/v0`). Record outcomes at
dual grain (message + fingerprint), advise on a report, merge two stores
deterministically, inspect/discard entries.

```sh
oc brain record --brain-file .oc-brain.json --report report.json \
                --fingerprint FP --outcome accepted
oc brain advise --brain-file .oc-brain.json --report report.json
oc brain merge --left A.json --right B.json --out C.json
```

Options: `--brain-file F`, `--report R.json`, `--outcome O`,
`--fingerprint FP`, `--left/--right/--out`. Exit codes: `0` / `1` / `2`.

### `oc pin create | list | replay` and `oc replay`

The decision spine (`omnicheck.spine/v0`). Pin one OmniDecide decision and
replay it exactly. The deterministic listing never reorders.

```sh
oc pin create --request request.json --class triage
oc pin list
oc pin replay --id PIN
oc replay --id PIN
```

Options: `--request JSON`, `--class C`, `--spine-file F`, `--id PIN`.
`oc pin replay --all` replays every pin under the running build and exits
`1` on any mismatch.

### `oc suppress add --report R --fingerprint FP --reason TEXT`

Writes a dismissal receipt into the spine store through the real kernel
(`omnicheck.spine.suppress/v0`). Every silence carries a receipt that
replays.

```sh
oc suppress add --report report.json --fingerprint FP --reason "accepted risk"
```

Options: `--spine-file F`. Exit codes: `0` / `2`.

### `oc gate [paths...] [check flags]`

The decision ledger. Runs the pipeline **twice**, proves byte determinism,
replays every spine pin, verifies the suppression receipts, and — with
`--baseline F` — fails honestly when any finding lies beyond the ratchet.
Everything is hashed into `omnicheck.evidence/v0`.

```sh
oc gate . --baseline .omnicheck-baseline.json
```

Options: `--spine-file F`, `--triage-brain`, `--baseline F`, plus every
check flag. Exit codes: `0` all verified, `1` gate failure, `2` tool error.

### `oc roadmap --report R [--brain-file B] [--churn-file C]`

The fix order (`omnicheck.roadmap/v0`). Fuses severity + churn snapshot +
dual-grain experience with the published weights (0.5/0.3/0.2). Every item
carries its components; `--explain N` adds the why.

```sh
oc roadmap --report report.json --brain-file .oc-brain.json \
           --churn-file .oc-churn.json --explain 3
```

Exit codes: `0` / `2`.

### `oc explain <ID> | --list`

The rule cards (`omnicheck.rulecard/v0`): the pinned WHAT / WHY / HOW-TO-FIX
prose for every registered rule, human and JSON renders, byte-deterministic.
When the budget itself is the wrong part of a finding, the card names the
policy key that owns it.

```sh
oc explain OC001
oc explain --list --format json
```

Options: `--format json|human`. Exit codes: `0` / `2`.

### `oc init [--preset strict|balanced|legacy] [--force]`

Writes `.omnicheck.json` (`omnicheck.config/v0`) with the preset budgets.
Check/gate/graph/packs discover it from the CWD upward; the explicit flag
always wins; unknown keys and wrong schemas refuse loud.

```sh
oc init --preset strict
oc init --preset balanced --force
```

Exit codes: `0` / `2`.

### `oc baseline [paths...] --out FILE`

Writes the ratchet artifact: one scan, the sorted fingerprint set
(`omnicheck.baseline/v0`, byte-deterministic). `oc check --baseline F` and
`oc gate --baseline F` gate on NEW findings only — adopt without drowning.
A missing or corrupt artifact fails closed.

```sh
oc baseline . --out .omnicheck-baseline.json
```

Options: `--out FILE` (required), check flags. Exit codes: `0` / `2`.

### `oc --version` / `oc --help`

Build identity / usage text. Exit `0`.

## Shared options

| Option | Applies to | Meaning |
| --- | --- | --- |
| `--packs-dir DIR` | all scan-facing commands | language pack directory (default: `$OC_PACKS_DIR` or `./packs`) |
| `--baseline F` | check, gate | the baseline ratchet artifact (`omnicheck.baseline/v0`): baselined findings are annotated and skip the exit policy (check) or fail the gate on a NEW finding; missing/corrupt F fails closed |
| `--out FILE` | baseline | artifact destination |
| `.omnicheck.json` | check, gate, graph, packs | project config (`omnicheck.config/v0`) discovered from the CWD upward: `packs_dir`, `fail_on`, `policy`; written by `oc init`; unknown keys refuse loud; the explicit flag wins |
| `--config K=V` | check, lsp, mcp | pass option, repeatable — see [rule configuration keys](#rule-configuration-keys) |
| `--coverage FILE` | check, graph, mutate | compose a coverage report; repeatable; enables OC007, the CRAP leaderboard and graph coverage fields |
| `--format FMT` | check, explain | `json`, `human`, `llm`, `sarif` (check); `json`/`human` (explain) |
| `--fail-on LEVEL` | check | exit-1 threshold: `info`, `warn` (default) or `error` |
| `--osv-snapshot FILE` | check | vendored OSV snapshot (`omnicheck.osv_snapshot/v0`) for OC009; the snapshot date is echoed into report meta |
| `--triage` | check | enable the OmniDecide rank-only sidecar (fail-open; also needs `OC_OMNIDECIDE_BIN`) |
| `--spine-gate` | check, gate | dismissal receipts annotate findings and gate the exit code |
| `--spine-file F` | check, gate, pin, suppress | spine store override (default `.oc-spine.json`) |

## Output formats

| Format | Contract |
| --- | --- |
| `json` (default) | Byte-stable `omnicheck.report/v0`; fixed field order; no wall-clock fields. |
| `human` | Grouped terminal report with stable `fp=` fingerprints. |
| `llm` | Kernel-minified Markdown for LLM consumption. |
| `sarif` | Reproducible SARIF 2.1.0 for GitHub Code Scanning / VS Code / GitLab: no timestamps, no absolute paths, fingerprint as `partialFingerprints`. |

Every finding answers "why?" on the CLI: `oc explain OC001` renders the rule
card. The explain render is also byte-deterministic.

## Rule configuration keys

| Key | Default | Tuned by |
| --- | ---: | --- |
| `OC001.max_lines` | `60` | long-function span threshold |
| `OC004.max_complexity` | `15` | cyclomatic-complexity threshold |
| `OC007.max_crap` | `30` | CRAP hotspot threshold (coverage-sensitive) |
| `OC008.min_block` | `10` | minimum normalized block for duplicate-code |
| `OC022.max_depth` | `4` | control-flow nesting-depth threshold |
| `OC023.max_params` | `5` | parameter-list threshold |
| `OC024.max_complexity` | `15` | cognitive-complexity threshold |
| `OC036.min_count` | `3` | minimum occurrences of a duplicated literal |
| `OC036.min_length` | `15` | minimum length of a duplicated literal |
| `OC041.function_shape` | pack shape | accepted function-name character shape |

The full rule semantics and per-pack availability are in
[docs/RULES.md](RULES.md).

## Presets

The preset table is pinned in `src/occonfig.c`; `oc init` writes these
values in a deterministic order. The rule registry defaults remain the
fallback for keys a preset does not set.

| Preset | OC001 | OC022 | OC023 | OC024 | Intent |
| --- | ---: | ---: | ---: | ---: | --- |
| `strict` | 30 | 3 | 4 | 10 | tightest budget for new code |
| `balanced` | 80 | 4 | 5 | 15 | the shipped starting point |
| `legacy` | registry default | 6 | 9 | 32 | the engine's own dogfood policies |

## Environment variables

| Variable | Consumer | Meaning |
| --- | --- | --- |
| `OC_PACKS_DIR` | all commands | default pack directory when `--packs-dir` is absent |
| `OC_OMNIDECIDE_BIN` | `--triage` | path to the sidecar provider (rank-only, protocol v0); absolute precedence over the embedded kernel |
| `OC_OMNIDECIDE_TIMEOUT_S` | `--triage` | sidecar budget in seconds, 1..600 (default 3, the interactive profile) |
| `OC_OMNIDECIDE_ARTIFACTS_DIR` | provider | best-effort request/response artifacts for byte-exact replay |
| `OC_BIN` | npm shim | explicit path to the native `oc` binary |

The `--triage-*` options and their artifacts are documented in
[docs/OMNIDECIDE.md](OMNIDECIDE.md).

## Published artifacts and schemas

| Schema | Produced by | Purpose |
| --- | --- | --- |
| `omnicheck.report/v0` | `oc check` | the deterministic scan report |
| `omnicheck.pack/v0` | `packs/<id>/pack.json` | language pack descriptor |
| `omnicheck.compat_report/v1` | `oc compat` | breaking-change verdict |
| `omnicheck.mutation_report/v0` | `oc mutate` | mutation run report |
| `omnicheck.mutation_cache/v0` | `oc mutate` | content-hash verdict cache |
| `omnicheck.osv_snapshot/v0` | vendored snapshot | OSV vulnerability data |
| `omnicheck.reportdiff/v0` | `oc diff` | introduced / resolved / persistent diff |
| `omnicheck.spine/v0` | `oc pin`, `oc suppress` | decision pins and dismissal receipts |
| `omnicheck.spine.suppress/v0` | `oc suppress add` | the suppression receipt payload |
| `omnicheck.spine.replayall/v0` | `oc pin replay --all` | upgrade non-betrayal replay report |
| `omnicheck.roadmap/v0` | `oc roadmap` | the experience-weighted fix order |
| `omnicheck.churn/v0` | `scripts/gen_churn.py` | pinned churn snapshot |
| `omnicheck.evidence/v0` | `oc gate` | the decision ledger |
| `omnicheck.config/v0` | `oc init` | project config |
| `omnicheck.baseline/v0` | `oc baseline` | the ratchet artifact |
| `omnicheck.rulecard/v0` | `oc explain` | pinned rule cards |
| `omnicheck.brain.*/v0` | `oc brain` | advisory memory stores |

## Workflow recipes

### Adopt on a legacy codebase

```sh
oc init --preset balanced
oc baseline . --out .omnicheck-baseline.json
oc check . --baseline .omnicheck-baseline.json
```

Only NEW findings gate. The baseline is a pinned, byte-deterministic
artifact; "new code period" semantics without a server.

### CI gate

```sh
oc check . --format sarif > omnicheck.sarif
oc gate . --baseline .omnicheck-baseline.json
```

`oc gate` proves byte determinism (double scan), replays the spine, verifies
receipts and hashes the evidence.

### Review the fix order

```sh
oc roadmap --report report.json --brain-file .oc-brain.json --churn-file .oc-churn.json
```

### Release ritual

```sh
oc gate . --baseline .omnicheck-baseline.json
```

The `oc gate` evidence bundle is the honest ledger: determinism + pins +
receipts + ratchet, all hashed.

## CI templates

CI wiring ships as templates:

- `templates/github-action/action.yml` — composite action: build + `oc check
  --fail-on`.
- `templates/ci/omnicheck-gate.yml` — workflow gate.

## Packaging and the npm shim

```sh
scripts/package.sh                  # dist/omnicheck-<v>-linux-<arch>.tar.gz + sha256 sidecar
node npm/bin/oc-shim.js --version   # npm shim: OC_BIN | bin/native/oc | platform pkg
```

The shim execs the native binary; nothing is reimplemented in JavaScript.
`OC_BIN` wins when set, then `bin/native/oc`, then the platform package.

## See also

- [docs/RULES.md](RULES.md) — rule semantics, boundaries and pack availability.
- [docs/LANGUAGE_PACKS.md](LANGUAGE_PACKS.md) — the 15-language matrix.
- [docs/OMNIDECIDE.md](OMNIDECIDE.md) — the triage sidecar and decision ledger.
- [docs/ENGINE.md](ENGINE.md) — the pipeline and determinism contract.
- [docs/VERIFICATION.md](VERIFICATION.md) — how the CLI is proven.
