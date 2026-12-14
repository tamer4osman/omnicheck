# Screenshots (the README capture pipeline)

The README's terminal captures are produced from the **real shipped binary**
by `scripts/gen_screenshots.py` — the report text rendered inside every PNG
is byte-exact tool output; only terminal presentation (window chrome, token
coloring) is added. No scenario is staged, mocked or edited after the fact.

- [The byte-exact claim](#the-byte-exact-claim)
- [The gallery](#the-gallery)
- [What each capture proves](#what-each-capture-proves)
- [Regenerate](#regenerate)
- [Why the pipeline is committed](#why-the-pipeline-is-committed)

## The byte-exact claim

For each capture the pipeline runs one `oc` command, captures stdout+stderr
verbatim, and renders those bytes into a dark terminal window. What is
ADDED vs what is KEPT:

| Kept (byte-exact) | Added (presentation only) |
| --- | --- |
| every report line, in order, including fingerprints and counters | window chrome (traffic lights, title with the real exit code) |
| the exact command line, echoed in the prompt row | token coloring (severities, paths, badges, JSON) |
| exit codes as the tool returned them | the prompt prefix (`❯ omnicheck git:(main)`) |

Captures exit `1` by design: findings sit at/above the `--fail-on warn`
threshold, and `oc compat` exits `1` on a BREAKING verdict — that IS the
contract working.

## The gallery

### `oc check` — the deterministic human report

<p align="center">
<img src="screenshots/oc-check-human.png" alt="oc check human report on the examples corpus" width="860">
</p>

Grouped rule sections, stable `fp=` fingerprints, and the `packs:` line
listing all fifteen registered languages. The report is the same bytes a
plain `--format json` run carries, rendered for a human reader.

### `oc check --triage` — rank-only annotations

<p align="center">
<img src="screenshots/oc-check-triage.png" alt="oc check triage-ranked report with the vendored OmniDecide provider" width="860">
</p>

With `--triage` and the vendored OmniDecide provider: rank-only annotations
(`triage: rank=N confidence=…`) — order, severities and the finding set are
untouched. The sidecar can change attention, never truth.

### `oc check` with coverage — the CRAP leaderboard

<p align="center">
<img src="screenshots/oc-crap-leaderboard.png" alt="coverage-composed scan with the CRAP leaderboard" width="860">
</p>

Coverage composed from V8 + coverage.py files: the CRAP leaderboard (top
measured functions by CRAP desc — `process_order comp 18, cov 66%` leads)
and coverage-sensitive OC007 findings. This is the M4 RC gate's visible
surface.

### `oc check` on the supply fixture — the supply-chain tier

<p align="center">
<img src="screenshots/oc-supply-chain.png" alt="supply-chain scan against the vendored OSV snapshot" width="860">
</p>

The supply-chain tier against a vendored OSV snapshot: OC009 dep-vuln
(error), OC010 licence (warn), OC011 secret-pattern (error) — unpinned specs
are reported, never guessed.

### `oc compat` — the breaking-change gate

<p align="center">
<img src="screenshots/oc-compat-gate.png" alt="oc compat breaking-change gate" width="860">
</p>

`oc compat` — the breaking-change gate: signature-level diff of two analysis
roots; a removed export/function yields verdict `BREAKING` and exit 1
(`omnicheck.compat_report/v1`).

### The 15-language capability matrix (figure, not a capture)

<p align="center">
<img src="screenshots/oc-language-matrix.png" alt="the 15-language capability matrix as a figure" width="860">
</p>

The language support matrix as a figure (a rendered diagram, not a terminal
capture): grammar pins, external scanners, resolver family, coverage
adapters, supply manifests and entry claims for all fifteen packs. The data
mirrors the table in
[docs/LANGUAGE_PACKS.md](LANGUAGE_PACKS.md#the-15-language-capability-matrix).

## What each capture proves

| Capture | Command (relative to the repo root) | What it proves |
| --- | --- | --- |
| `oc-check-human.png` | `oc check examples --packs-dir packs --format human` | the human renderer, stable fingerprints and the live 15-pack registry |
| `oc-check-triage.png` | same + `--triage`, with `OC_OMNIDECIDE_BIN=build/default/oc-omnidecide-provider` | rank-only triage annotations, unchanged severities and finding set |
| `oc-crap-leaderboard.png` | `oc check examples … --coverage <v8> --coverage <pycov>` (fixtures re-rooted from `tests/fixtures/coverage/`) | coverage composition, CRAP-ms and coverage-sensitive OC007 |
| `oc-supply-chain.png` | `oc check tests/fixtures/supply --osv-snapshot tests/fixtures/supply/osv_snapshot.json --format human` | the supply-chain tier (OC009/OC010/OC011) |
| `oc-compat-gate.png` | `oc compat --baseline tests/fixtures/compat/v1 --current tests/fixtures/compat/v2 --packs-dir packs` | the BREAKING verdict and exit 1 |
| `oc-language-matrix.png` | the matrix rendered as a figure (clearly not a terminal capture; data mirrors the README matrix table) | the 15-language capability surface at a glance |

The five terminal captures exit `1` by design. The matrix figure has no exit
code; it is a rendered diagram and is labeled as such.

## Regenerate

```sh
cmake --build --preset default -j        # the captures drive the real binary
python3 scripts/gen_screenshots.py       # writes docs/screenshots/*.png
```

Requirements: Playwright (Chromium) and Pillow. The script substitutes the
`@@OC_REPO_ROOT@@` placeholder of the tracked coverage fixtures into temp
copies (the same mechanism `m4_gate.py` uses), runs the five commands,
renders each capture at 2x device scale, then palette-quantizes the PNG — the
five terminal captures + the matrix figure weigh ~0.8 MB combined (the
pre-pipeline SPRINT-8 captures weighed ~2.2 MB for four).

The pipeline is deterministic in its inputs (the real binary, the tracked
fixtures) but not in its PNG bytes: rendering and quantization can vary by
platform/font stack. The **report text** inside the image is the byte-exact
part; the image file is presentation.

## Why the pipeline is committed

The SPRINT-8-era captures showed a `packs:` line with four languages and
survived nine adoptions as "dated evidence until the screenshot pipeline
regenerates them" — drift by design debt. The pipeline is now one command:
after every adoption sprint, re-run it so the captures track the live
registry (SPRINT-24 captures show all fifteen packs).

The README keeps one hero capture and links here for the full gallery; this
document is the canonical gallery and the provenance record.

## See also

- [docs/LANGUAGE_PACKS.md](LANGUAGE_PACKS.md) — the matrix data.
- [docs/CLI_REFERENCE.md](CLI_REFERENCE.md) — the commands shown.
- [docs/VERIFICATION.md](VERIFICATION.md) — the gates the captures
  illustrate.
