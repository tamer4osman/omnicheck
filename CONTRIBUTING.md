# Contributing to OmniCheck

Thank you for looking at the engine. OmniCheck is a deterministic static
analysis tool: same inputs, same bytes, every run. That contract is the
product, and these rules exist to keep it.

## The one rule that governs everything

**No wall-clock, no randomness, no environment-dependent bytes anywhere in
an output document.** Every report, ledger, baseline, roadmap, SARIF file
and pin document must be byte-reproducible: run the same command twice and
`cmp` must be silent. If your change makes two runs differ, the change is
wrong, no matter how useful the feature looks.

What this means in practice:

- No timestamps, hostnames, user names, absolute paths or PIDs in any
  emitted document. (Absolute *inputs* are fine — absolute *outputs* are
  not; scan with workspace-relative roots.)
- Every collection is emitted in a deterministic order (registry order,
  canonical finding order, sorted artifact sets).
- Floating point appears only in advisory fields, never in ordering that
  affects bytes.

## The second rule

**Analysis rules are advisory-in-pipeline and loud-in-explicit-commands.**
A triage score, a brain bonus or a suppression receipt may never change a
finding's existence, severity or report order. Exit-code policies are
opt-in flags, documented per flag. A missing explicit input (config file,
baseline artifact) fails closed with a named message; an absent annotation
store (spine) fails open and says so in the report meta.

## Build and test

```sh
cmake --preset default          # Release, -Werror
cmake --build --preset default -j
ctest --preset default          # the full suite (49 tests)
```

The sanitize preset exists for contributor runs that touched memory paths:

```sh
cmake --preset sanitize && cmake --build --preset sanitize -j
ctest --preset sanitize
```

## The self-scan gate (dogfooding)

The engine scans its own source with recorded policies; the scan must be
clean (0 errors / 0 warnings / 0 parse errors) and byte-identical across
two runs:

```sh
./build/default/oc check src include --packs-dir packs \
  --config OC023.max_params=9 --config OC022.max_depth=6 \
  --config OC024.max_complexity=32 --format json > /tmp/a.json
# ... again into /tmp/b.json, then: cmp /tmp/a.json /tmp/b.json
```

New code is expected to trip this gate on its first draft — the gate
finding an 89-line function or a missing doc comment is the process
working, not a nuisance. Fix the code; never weaken the recorded policies
to make a finding disappear.

## The decision gate

Before submitting a wave, run the decision ledger on the tree:

```sh
./build/default/oc gate . --packs-dir packs \
  --config OC023.max_params=9 --config OC022.max_depth=6 \
  --config OC024.max_complexity=32
```

Exit 0 means: the double scan is byte-identical, every spine pin replays
under the running kernel, every suppression receipt verifies, and (when a
baseline is given) nothing lies beyond the ratchet.

## Spec-first waves

Every feature lands as a spec first (`docs/SPRINT-XX.md`: waves, fixtures,
gate criteria), then waves of commits, each green before the next:
build → tests → self-scan → double-run determinism → docs audit. A wave
commit message records what the gate caught in its draft — those catches
are the history of the engine, keep them.

## Documentation is audited

`python3 scripts/audit_docs.py` derives the shipped surface FROM THE CODE
(every registered rule, every CLI command in the usage string, every
`omnicheck.*/v0` schema name) and requires each item in README.md AND
docs/ARCHITECTURE.md, plus the first-party LOC row re-derived from the
tree. If you add a command, a rule or a schema, the docs follow in the
same wave — the audit exits 1 on drift.

## Bug reports

Include:

1. `oc --version` output;
2. the exact command line (flags matter — policies are part of the
   contract);
3. the two-run byte comparison (`cmp` result) if the report looks
   nondeterministic — a determinism break is a release blocker;
4. if applicable, the `oc gate` ledger JSON — it is designed to be
   attached verbatim to an issue.

## Style

C11, `-Werror` clean, functions ≤ 60 lines at the recorded policies, a
doc comment in the gap directly above every exported definition (the
engine's own OC021 reads it), no regex in analysis paths, fixed tables
over heuristics. When the engine flags your own draft, fix the draft.
