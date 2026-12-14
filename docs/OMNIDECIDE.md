# OmniDecide triage and the decision ledger

OmniCheck separates three concerns: **truth** (structural facts), **severity**
(fixed by the registry) and **attention** (what to look at first). The
OmniDecide layer owns only the third. It can rank findings for a reader; it
can never delete, invent, re-severitize or redefine one. This document
covers the sidecar protocol, the guardrails that make the separation
executable, and the decision ledger built on top of it.

- [The vendored kernel](#the-vendored-kernel)
- [Protocol v0](#protocol-v0)
- [Guardrails](#guardrails)
- [Failure modes](#failure-modes)
- [Budget profiles](#budget-profiles)
- [Audit trail and replay](#audit-trail-and-replay)
- [The decision ledger](#the-decision-ledger)
- [The brain](#the-brain)
- [The spine](#the-spine)
- [The gate](#the-gate)
- [The roadmap](#the-roadmap)
- [Rule cards, config and SARIF](#rule-cards-config-and-sarif)
- [The baseline ratchet](#the-baseline-ratchet)
- [Sibling identity](#sibling-identity)
- [Operational recipes](#operational-recipes)

## The vendored kernel

The [OmniDecide-C kernel](https://github.com/tamer4osman/omnidecide-c) is
vendored **unmodified** under `third_party/omnidecide/` (Apache-2.0, pinned
by zip sha256 + per-file `VENDOR.sha256` manifest — see its
`PROVENANCE.md`). The build compiles it
as the upstream CMake target `omnidecide` and links exactly two first-party
binaries against it:

- `oc-omnidecide-provider` — the protocol-v0 sidecar used by `oc --triage`;
- `oc-omnidecide-explain` — a post-hoc auditor (never a pipeline component),
  the only binary allowed to fail **closed** (exit 2 on contract
  violations).

The kernel is also available as an embedded kernel for
`--triage-embedded`; the sidecar keeps absolute precedence when
`OC_OMNIDECIDE_BIN` is set.

## Protocol v0

One JSON line in, one JSON line out. The provider never sees code, only the
findings prose (the prose-class guardrail), and runs against a fixed
configuration — never the adaptive brain — so ranked reports are
byte-deterministic too.

```mermaid
sequenceDiagram
    autonumber
    participant OC as oc analyzer
    participant OD as oc-omnidecide-provider
    participant K as OmniDecide-C kernel
    Note over OC,OD: opt-in only: --triage plus OC_OMNIDECIDE_BIN
    OC->>OD: one JSON line - findings as prose (protocol v0)
    OD->>K: rank request - fixed English-prose config, stateless
    K-->>OD: fused ranking + per-item confidence
    OD-->>OC: one JSON line - ranks only, 64 KiB cap
    OC->>OC: apply loop - triage_rank and triage_confidence only
    Note over OC: rank-only guardrail - order, severities and finding set untouched
```

The request carries findings as prose; the response carries ranks and
per-item confidence. The 64 KiB cap is a hard protocol bound. A real ranked
run through this protocol is captured in
[docs/SCREENSHOTS.md](SCREENSHOTS.md).

## Guardrails

| Guardrail | What it means in the code |
| --- | --- |
| Rank-only | The apply loop writes only `triage_rank` and `triage_confidence`; it cannot remove, add or re-severitize a finding. |
| Prose-class | The provider never sees source code — only the finding prose. |
| Confidence-exposed | Every consumer sees the confidence value; a low-confidence rank is not hidden. |
| Budgeted | One knob, `OC_OMNIDECIDE_TIMEOUT_S` (1..600 s); a wedged adviser can freeze nothing. |
| Fail-open | Any sidecar defect leaves the scan unranked and byte-identical to a no-triage run. |
| Fixed-config | The sidecar runs against a fixed instruction, never the adaptive brain, so ranked reports stay deterministic. |

The explain auditor is the exception by design: it is a post-hoc
verification tool, not a pipeline component, and it fails closed on contract
violations.

## Failure modes

Four failure modes, all fail-open:

```mermaid
stateDiagram-v2
    direction LR
    [*] --> Unranked: default - no --triage or no env var
    [*] --> Spawn: --triage and OC_OMNIDECIDE_BIN set
    Spawn --> Ranked: valid JSONL response within budget
    Spawn --> Unranked: provider missing or spawn failure
    Spawn --> Unranked: provider exits non-zero or crashes
    Spawn --> Unranked: budget exceeded - SIGALRM, process-group kill
    Spawn --> Unranked: malformed JSON or rank-permutation violation
    Ranked --> Unranked: annotation refused by guardrails
    Unranked --> [*]: scan continues - report stays byte-deterministic
    Ranked --> [*]: report carries ranked + unranked markers
```

A guardrail refusal can also demote a ranked run to unranked; the scan
continues, and the report stays byte-deterministic.

## Budget profiles

Pick deliberately; the interactive default is a design decision, not a gap:

| Profile | Budget | Purpose | What the evidence says |
| --- | ---: | --- | --- |
| interactive (default) | 3 s | developer-facing scans | fail-open at pathological scale is the honest result: 30,200 findings need ~34 s of kernel time regardless of text caps (measured) |
| CI depth | 60 s | scheduled full-repo runs | ranks ~928 of 2,380 findings on the pinned eslint corpus inside the budget |

The budget is per invocation, not per finding. A budget miss is a
fail-open event, not a partial ranking silently mixed into the report.

## Audit trail and replay

The run-artifacts channel is **default OFF**:

- `OC_OMNIDECIDE_ARTIFACTS_DIR` makes the provider write
  `request-<pid>.json` (the byte-exact request — the replay pin) and
  `triage-<pid>.json` (the FULL uncapped ranked list with per-item explain
  components).
- Best-effort by contract: stdout is emitted first and is the only pipeline
  input; artifacts are documentation, never an input. `tests/test_triage_audit`
  proves report bytes are identical with the channel on or off.
- Replay ritual: the kernel is deterministic and the pin carries the request
  byte-for-byte, so re-deriving a past ranking is an exact byte replay:

  ```sh
  build/default/oc-omnidecide-provider < artifacts/request-<pid>.json > replayed.json
  diff replayed.json captured_response.json   # byte-identical = exact replay
  ```

- Explain auditor: `oc-omnidecide-explain` dumps per-item fused components
  ("why is this finding ranked here?") and audits a captured response against
  its request, exiting 2 on model mismatch, ambiguous ids, confidence
  mismatch (4 decimals), broken rank monotonicity or rank-sequence
  violations.

## The decision ledger

The kernel's three memories become a **closed, replayable decision loop**:

```mermaid
sequenceDiagram
    autonumber
    participant S as oc check (deterministic report)
    participant K as OmniDecide kernel
    participant H as the human triager
    participant B as the brain (experience)
    participant P as the spine (receipts)
    S->>K: rank the findings (fixed instruction)
    K-->>S: triage_rank + confidence (rank-only)
    S->>H: the ranked report (--triage-brain adds the experience-adjusted order)
    H->>B: oc brain record (one verdict, TWO grains: message + fingerprint)
    H->>P: oc suppress add (a dismissal receipt that replays)
    Note over B,P: merge stores across machines (deterministic federation)
    S->>P: oc check --spine-gate (every receipt REPLAYED under the running kernel)
    S->>H: suppressed findings annotated -- never deleted
    Note over S: oc gate = the ledger: determinism + spine + receipts + advisory, all hashed
```

The loop is deliberately human-in-the-loop: the tool ranks, the human
decides, the decision is recorded with a receipt, and the next run replays
it. Nothing is silently learned from code.

## The brain

The brain is the advisory experience memory (`omnicheck.brain.*/v0`).

- **Dual grain** — one human verdict writes two kernel entries: the message
  grain (the legacy key) and the fingerprint grain (the sibling identity).
  `advise` blends them with the published fixed weights (0.6 fingerprint +
  0.4 message); legacy stores advise unchanged.
- **Deterministic federation** — `oc brain merge --left A --right B --out C`
  replays the counts through the kernel's own write primitive; per-key
  counts sum exactly, the EMA re-derives by replay. No ML product can merge
  two trained models this way.
- **Fail-open** — a missing or broken brain changes attention only; the
  report keeps every finding and the exit policy is unaffected.

```sh
oc brain create --brain-file .oc-brain.json
oc brain record --brain-file .oc-brain.json --report report.json \
                --fingerprint FP --outcome accepted
oc brain advise --brain-file .oc-brain.json --report report.json
oc brain entries --brain-file .oc-brain.json
oc brain merge --left A.json --right B.json --out C.json
```

## The spine

The spine is the receipt store (`omnicheck.spine/v0`).

- **Decision pins** — `oc pin create --request JSON` pins one OmniDecide
  decision; `oc pin replay --id PIN` reproduces it exactly.
- **Dismissal receipts** — `oc suppress add` pins a suppression receipt
  through the real kernel (`omnicheck.spine.suppress/v0`). Every silence
  carries a receipt that replays.
- **Spine-gated suppression** — `oc check --spine-gate` annotates findings
  whose dismissal receipt replays exact/semantic/foreign; only
  verified-suppressed findings are skipped by `--fail-on`. The report keeps
  every finding, and a tampered receipt loses the benefit instead of
  silently silencing anything.
- **Upgrade non-betrayal** — `oc pin replay --all
  [--spine-file F]` replays EVERY pin under the running build
  (`omnicheck.spine.replayall/v0`); exit 1 on any mismatch. Upgrading can
  never silently reshuffle what the team decided.

## The gate

`oc gate` is the decision ledger in one artifact. It:

1. Runs the pipeline **twice** and proves byte determinism.
2. Replays every spine pin.
3. Verifies the suppression receipts (orphans counted, never hidden).
4. Checks the advisory determinism.
5. With `--baseline F`, fails honestly when any finding lies beyond the
   ratchet.
6. Hashes every artifact into `omnicheck.evidence/v0`.

```sh
oc gate . --baseline .omnicheck-baseline.json
```

"Deterministic" becomes a per-run verifiable claim, not a slogan.

## The roadmap

`oc roadmap` fuses:

- severity (1.0/0.6/0.3),
- the churn snapshot (`omnicheck.churn/v0`, pinned by
  `scripts/gen_churn.py` at a recorded HEAD; the engine never runs git),
- the dual-grain experience,

with the published weights (0.5/0.3/0.2). Every item carries its components —
a table of WHY, not a bare list. `--explain N` adds the why for the top N
items.

```sh
oc roadmap --report report.json --brain-file .oc-brain.json \
           --churn-file .oc-churn.json --explain 3
```

## Rule cards, config and SARIF

- **Rule cards** — `oc explain OC019` answers "why did this fire and how do
  I fix it" from a pinned 24-card table (`omnicheck.rulecard/v0`); every
  card names the honest policy key, never a silence. The full rule registry
  is in [docs/RULES.md](RULES.md).
- **Configure once** — `.omnicheck.json` (`omnicheck.config/v0`, written by
  `oc init`) discovers from the CWD upward; unknown keys refuse loud; the
  explicit command line always wins — CI invocation is just `oc check .`.
- **The reproducible SARIF** — `oc check --format sarif` speaks SARIF 2.1.0
  for GitHub Code Scanning / the VS Code viewer / GitLab with no timestamps,
  no absolute paths and the fingerprint as `partialFingerprints`:
  byte-reproducible, which no heuristic scanner can claim.

## The baseline ratchet

`oc baseline` writes the pinned sorted fingerprint artifact
(`omnicheck.baseline/v0`); `oc check --baseline` gates only on NEW findings
(adopt without drowning) and `oc gate --baseline` fails honestly when
anything lies beyond the set. A missing or corrupt artifact fails closed.

The baseline is Sonar's "new code period" without a server: a hash-addressed
file the gate verifies.

## Sibling identity

Fingerprints deliberately exclude line numbers, so byte-identical siblings
(the same statement twice in one file) share one identity and are annotated
together; one id behind two different texts is the defect class the auditor
refuses (both directions test-locked in `tests/test_triage_audit`).

This is also why the brain's fingerprint grain and the message grain are
separate: the message grain follows the prose, the fingerprint grain follows
the structural identity, and the published 0.6/0.4 blend keeps both
available without pretending they are the same key.

## Operational recipes

### Enable triage interactively

```sh
OC_OMNIDECIDE_BIN=build/default/oc-omnidecide-provider \
  oc check . --packs-dir packs --triage --format human
```

### Rank with the embedded kernel (no sidecar process)

```sh
oc check . --triage-embedded --triage-explain --format human
```

### Record a decision and gate on it

```sh
oc check . --format json > report.json
oc brain record --brain-file .oc-brain.json --report report.json \
                --fingerprint FP --outcome accepted
oc suppress add --report report.json --fingerprint FP --reason "accepted risk"
oc gate . --baseline .omnicheck-baseline.json
```

### Verify an upgrade did not betray a pin

```sh
oc pin replay --all --spine-file .oc-spine.json
```

### Replay a captured triage request

```sh
build/default/oc-omnidecide-provider < artifacts/request-<pid>.json > replayed.json
diff replayed.json captured_response.json
```

## See also

- [docs/ARCHITECTURE.md](ARCHITECTURE.md) — the triage guardrails and
  module contracts.
- [docs/CLI_REFERENCE.md](CLI_REFERENCE.md) — every `--triage-*` and
  `--spine-*` option.
- [docs/T1-T7_OMNIDECIDE_SPEC.md](T1-T7_OMNIDECIDE_SPEC.md) — the original
  T1–T7 specification.
- [docs/TRIAGE_CALIBRATION_WORKFLOW.md](TRIAGE_CALIBRATION_WORKFLOW.md) —
  how budgets are calibrated as outcome data arrives.
