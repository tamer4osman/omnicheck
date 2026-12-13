# SPRINT-28 — the decision ledger (the kernel moat sprint)

Six upgrades, all built on the vendored OmniDecide kernel, none of them new
analysis rules: no grammar work, no pass registry changes, no oracle movement.
The thesis: rules are commodities (Sonar copied ours); the **closed,
replayable, explainable decision loop** is the moat. Every upgrade below is
grounded in kernel APIs that already ship (`odk_brain_*` v3 snapshots,
`odk_spine` F6 pins/replay, the score/choice primitives) and in first-party
modules that already exist (`src/brain.c`, `src/spine.c`, `oc_scan_run`).

## Non-negotiable guardrails (inherited, restated per feature)

- The kernel stays **advisory in the pipeline** (fail-open, rank-only) and
  **loud in explicit commands** (fail-closed). No upgrade changes this split.
- No wall-clock anywhere; every new document is byte-deterministic (double-run
  proof is a per-wave gate).
- Findings are never dropped, re-severitied or reordered by any of this;
  suppression is an **annotation + opt-in exit-code policy**, never deletion.
- Oracle unchanged: OC001–OC011 output bytes identical (SPRINT-27 corpus).
- Self-scan stays 0 error / 0 warning / 0 parse error at the recorded policies
  (OC023.max_params=9, OC022.max_depth=6, OC024.max_complexity=32); new code
  also respects the SPRINT-26 discipline (functions ≤60 lines).

## U1 — dual-grain brain (fingerprint-keyed experience)

Today `oc brain record` keys ONE memory entry on the finding's message text
(`brain.c: brain_record_apply`, option = message). The fingerprint (sibling
identity, line-number-free) is resolved and then thrown away
(`brain_resolve_finding` uses it only to find the message).

- `oc brain record` writes **two** kernel entries under the same
  (primitive="rank", instruction): option = message (message grain, existing)
  AND option = fingerprint (fingerprint grain, new). One human verdict is one
  event in both grains; each entry's counts stay independent.
- `oc brain advise` (and `--triage-brain`) combines the two kernel bonuses:
  `combined = 0.6 * bonus_fp + 0.4 * bonus_msg` (each in [-1,1], sum clamped).
  Weights are fixed constants (`OC_BRAIN_FP_WEIGHT` / `OC_BRAIN_MSG_WEIGHT`),
  documented, never configurable in v1 (determinism by construction). The
  kernel's own `visits/(visits+4)` shrink makes both grains fade to zero
  without repeated confirmation, so sparse evidence never dominates.
- Adjusted confidence arithmetic unchanged (`conf + OC_BRAIN_WEIGHT * combined`,
  clamped [0,1]); `brain_rank` ordering unchanged; rank-only guardrails hold.
- Legacy stores (message-grain only) load and advise unchanged — the
  fingerprint grain simply reads 0 until first recorded. No migration needed.
- Document surfaces: record doc gains `"grains":2`; the advise document gains
  per-finding `message_bonus`, `fingerprint_bonus`, `combined_bonus`.

## U2 — `oc brain merge` (deterministic memory federation)

The kernel has no native merge; OmniCheck builds one at the granularity the
kernel itself supports, so the result is exactly as trustworthy as `record`.

- `oc brain merge --left A --right B --out C` (all paths required,
  `--out` must differ from `--left`/`--right`: no in-place merge, ever).
- Load left (corrupt = loud), load right (corrupt = loud); enumerate right's
  entries with `odk_brain_entries_report_alloc` (insertion order — the
  deterministic iteration); parse each canonical key
  `prim\x1finstr\x1fopt`; replay its counts into left via
  `odk_brain_record_outcome`: wins × (+1.0), losses × (−1.0), draws × (0.0).
- The EMA is **re-derived by replay, not copied** (documented honestly);
  links/associations are **not transferred** (they are context-learned;
  documented limitation). Wins+losses+draws of the merged store equal the sum
  of both inputs per key — the checkable invariant.
- Result document `omnicheck.brain.merge/v0`: left/right/out paths + sha256s,
  entries merged, epochs. Byte-deterministic (merge(A,B) is ordered, not
  commutative — documented).

## U3 — spine-gated suppression (every silence has a receipt)

OmniCheck has no suppression concept today; this adds it **with receipts**.

- `oc suppress add --report R --fingerprint FP --reason TEXT [--spine-file F]`
  (top-level command, pin-namespace discipline): resolves the finding from the
  report by fingerprint (fail loud on unknown — same refusal as brain record),
  composes the receipt request
  `{"primitive":"score","instruction":"dismiss","options":["<message>"]}`,
  evaluates it through the REAL spine (`odk_spine_pin`), and appends the pin
  document to the store with `"kind":"dismiss"`, `"fingerprint"`, `"reason"`.
  Receipt document: `omnicheck.spine.suppress/v0`. The store document gains
  the optional `kind`/`fingerprint`/`reason` fields on pins (absent = decision
  pin; all existing stores stay valid).
- `oc check --spine-gate [--spine-file F]`: findings whose fingerprint matches
  a dismiss pin are annotated `"suppression":{"pin_id":...,"reason":...,
  "verified":true|false}` and REMAIN in the report. Every matched pin is
  **replayed under the running kernel** (exact/semantic/foreign = verified;
  mismatch or replay failure = `verified:false`, the finding counts
  unsuppressed). With the flag, the `--fail-on` computation skips
  verified-suppressed findings; the report `meta` carries the
  `spine` block (file, sha256, suppressed, verified, refused). Without the
  flag, report bytes are identical to today (the flag is the only key).
- Suppression never touches severity fields, report order or finding
  existence — the annotation and the exit-code policy are the whole feature.

## U4 — `oc gate` (the decision ledger)

The headline: one command that PROVES the run's honesty and emits the ledger.

- `oc gate [paths...] [check flags...] [--spine-file F] [--triage-brain]
  [--ledger FILE]` — a full pipeline run with verification:
  1. **determinism** — the scan runs TWICE through `oc_scan_run`; the two
     rendered report documents must be byte-identical (fail = gate failure);
  2. **spine** — every pin in the store replays under the running kernel
     (exact/semantic/foreign pass; ANY mismatch fails the gate);
  3. **suppression receipts** — every dismiss pin names a fingerprint that
     resolves in the report or is counted `orphaned` (reported, not hidden);
     replay refusals fail the gate;
  4. **brain provenance** — with `--triage-brain`, the report's brain block
     must match the loaded store (path + sha256 + epoch).
- Output: `omnicheck.evidence/v0` (the existing evidence schema) with the
  checks array, per-check verdicts and the sha256 of every artifact; exit 0
  iff all checks pass, 1 on any gate failure, 2 on tool error.

## U5 — `oc roadmap` (experience-weighted fix order, with components)

- `oc roadmap --report R [--brain-file B] [--churn-file C] [--explain N]`.
  Read-only: consumes an `omnicheck.report/v0` (the discipline of
  `oc brain advise`), never produces or mutates findings.
- Deterministic fusion, every constant published:
  `fused = 0.5 * sev + 0.3 * churn + 0.2 * brain`, where
  sev = error 1.0 / warn 0.6 / info 0.3; churn = `min(1, ln(1+c)/ln(1+cmax))`
  over the file's commit count (0.0 without a churn file); brain =
  `(combined_bonus + 1) / 2` (U1's combined bonus, 0.5 when no brain).
- Order: fused desc, fingerprint asc (total, stable). Every item carries its
  components — the roadmap is a table of WHY, not a bare list. `--explain N`
  adds the focused explain narrative for item N.
- Churn comes from a `omnicheck.churn/v0` snapshot ({"files":[{"path",
  "commits"}...]}, "commits" total) generated by the new
  `scripts/gen_churn.py` (git read at a pinned commit — a pinned artifact,
  never a live heuristic inside the engine).
- Document: `omnicheck.roadmap/v0`.

## U6 — `oc pin replay --all` (upgrade non-betrayal)

- `oc pin replay --all [--spine-file F]`: replays EVERY pin in the store under
  the current build and emits the aggregate document
  `omnicheck.spine.replayall/v0` (store path + sha256, total, exact, semantic,
  foreign, mismatch, per-pin verdicts in store order — the deterministic
  listing never reorders).
- Exit 0 unless `mismatch > 0` → exit 1. The upgrade ritual: run it after a
  kernel/toolchain bump; "your team's past decisions still replay" becomes a
  checked claim, not a hope.

## Waves (each: build + ctest + self-scan + oracle + double-run, then commit)

| Wave | Scope | New surfaces |
| --- | --- | --- |
| W1 | U1 + U2 (src/brain.c, include/oc/brain.h, CLI merge subcommand) | dual-grain record/advise, `oc brain merge`, omnicheck.brain.merge/v0 |
| W2 | U3 (src/spine.c, include/oc/spine.h, scan/check integration, CLI suppress) | `oc suppress add`, `oc check --spine-gate`, omnicheck.spine.suppress/v0 |
| W3 | U4 (src/gate.c, include/oc/gate.h, CLI gate) | `oc gate`, the omnicheck.evidence/v0 ledger in src |
| W4 | U5 (src/roadmap.c, include/oc/roadmap.h, scripts/gen_churn.py, CLI roadmap) | `oc roadmap`, omnicheck.roadmap/v0, omnicheck.churn/v0 |
| W5 | U6 (src/spine.c replay-all, CLI flag) | `oc pin replay --all`, omnicheck.spine.replayall/v0 |
| W6 | docs sweep + final gate + archives | README/ARCHITECTURE, audit_docs command list, schema list, evidence |

## Fixtures and tests

- `tests/test_brain.c` extends: dual-grain entries visible in `brain entries`,
  combined-bonus arithmetic (fp-only, msg-only, both), legacy store load,
  merge invariant (counts sum), merge determinism (byte-identical double run),
  corrupt-input refusals, self-merge refusal.
- `tests/test_spine.c` extends: `pin replay --all` aggregate verdicts and exit
  codes; suppress add receipt; tampered-pin refusal.
- `tests/test_sprint28.c` (new, CLI end-to-end like the T4/T5 gates):
  `--spine-gate` annotation + exit-code policy + flag-off byte identity;
  `oc gate` checks (determinism pass, pin mismatch fail, orphaned receipt
  count) + ledger determinism; roadmap fusion arithmetic (exact expected
  order from pinned fixtures), `--explain`, no-brain/no-churn graceful.
- `fixtures_sprint28/` holds the pinned stores/reports/churn files with exact
  expected verdicts.

## Docs (W6)

- README: the three new commands in the usage block + command table; the
  schema list grows (brain.merge, spine.suppress, spine.replayall, roadmap,
  churn, evidence); the decision-ledger section; "10 CLI commands" headline.
- ARCHITECTURE: gate/roadmap/suppress modules; the ledger pipeline diagram.
- `scripts/audit_docs.py`: derive_cli_commands gains
  brain|pin|replay|suppress|gate|roadmap (the audit counts what ships) — the
  item count rises and must stay 100 percent.
- First-party LOC row re-derived after the new sources land (the audit gate).

## Version

The 0.3.0 → 0.4.0 bump stays the maintainer's call, as in SPRINT-27; the
sprint does not touch version strings.
