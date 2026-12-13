# SPRINT-29 — the adoption surface (the community-readiness sprint)

The kernel moat is shipped (SPRINT-28); what a first-time contributor hits in
the first hour is not the engine, it is the surface around it. Six upgrades,
none of them new analysis rules: no grammar work, no pass-registry analysis
changes, no oracle movement. The thesis: **adoption beats depth** — every
scanner a software engineer already uses answers three day-one questions, and
OmniCheck must answer them deterministically better:

1. "Why did this fire?" — `oc explain` (rule cards).
2. "How do I configure it once and forget it?" — `.omnicheck.json` + `oc init`.
3. "How do my PRs show the findings?" — SARIF 2.1.0 (`--format sarif`).
4. "I have 1,000 pre-existing findings; how do I adopt without drowning?" —
   the baseline ratchet (`oc baseline`, `oc check --baseline`, gate check).
5. "Is this repo ready for strangers?" — CONTRIBUTING / SECURITY /
   CODE_OF_CONDUCT + CHANGELOG.md.
6. "What am I testing?" — version 0.3.0 → 0.4.0.

## Non-negotiable guardrails (inherited, restated per feature)

- No wall-clock anywhere; every new document is byte-deterministic (double-run
  proof is a per-wave gate).
- Findings are never dropped, re-severitied or reordered by any of this; the
  baseline is an **annotation + opt-in exit-code policy**, never deletion —
  the SPRINT-28 suppression discipline, extended to the ratchet.
- Without the new flags/files, every existing output stays **byte-identical**
  (the absent-config, absent-baseline and non-sarif paths are pinned).
- Oracle unchanged: OC001–OC024 output bytes identical (SPRINT-27 corpus).
- Self-scan stays 0 error / 0 warning / 0 parse error at the recorded policies
  (OC023.max_params=9, OC022.max_depth=6, OC024.max_complexity=32); new code
  respects the SPRINT-26 discipline (functions ≤60 lines).
- New schemas auto-join the docs audit (it derives `omnicheck.*/v0` names from
  the source); they must be named in README **and** ARCHITECTURE or the audit
  fails — the gate working as designed.

## A — `oc explain` (the rule cards)

The registry (`include/oc/pass.h`) carries id/name/severity/description but
not the *why* or the *fix*; today the only answer is the README table.

- New `src/rulecards.c` + `include/oc/rulecard.h`: one pinned table of 24
  cards keyed by rule id — `{id, what, why, fix}` (fixed prose, ASCII-safe,
  no wall-clock). The table is data, not logic; the pass registry is untouched.
- `oc explain <ID>` renders the card: human form by default (id, name,
  default severity, description, WHAT/WHY/HOW-TO-FIX), `--format json` emits
  `omnicheck.rulecard/v0` (schema auto-audited).
- `oc explain --list` lists all 24 ids + names in registry order
  (deterministic listing, never reordered).
- Unknown id, missing id, or an unknown flag: refuse loud (exit 2) with the
  byte-stable fail-loud text.
- Tests: every card renders; `--list` count == 24; unknown id exit 2; JSON
  double-run byte-identical; the card's `what` mentions the rule name.

## B — `.omnicheck.json` + `oc init` (configure once)

Today every policy lives on the CLI; CI invocation is a flag salad.

- New `src/occonfig.c` + `include/oc/occonfig.h` (project config; the existing
  `oc_config` pass-option list stays untouched). Schema
  `omnicheck.config/v0`, fields v0: `schema` (required, exact), `packs_dir`
  (string, optional), `fail_on` (info|warn|error, optional), `policy`
  (object, rule.key → string value, optional). **Unknown keys refuse loud**;
  corrupt JSON refuses loud; wrong schema refuses loud. Paths in the file are
  resolved relative to the file's directory.
- Discovery is deterministic: from the process CWD upward to the filesystem
  root, the first `.omnicheck.json` wins. No file → behavior byte-identical
  to today (pinned).
- Precedence: the file's policy loads first, then CLI `--config K=V` entries
  replace same-key entries (the explicit command line always wins);
  `--packs-dir`/`--fail-on` flags beat the file the same way.
- `oc init [--preset strict|balanced|legacy] [--force]` writes
  `.omnicheck.json` in the CWD with the pinned preset policies:
  `strict` = OC001.max_lines=30, OC022.max_depth=3, OC023.max_params=4,
  OC024.max_complexity=10; `balanced` = the registry defaults made explicit
  (OC001.max_lines=80, OC022.max_depth=4, OC023.max_params=5,
  OC024.max_complexity=15); `legacy` = the recorded dogfood policies
  (OC023.max_params=9, OC022.max_depth=6, OC024.max_complexity=32).
  Refuses to overwrite an existing file without `--force`; byte-deterministic
  writer (double-run identical).
- Tests: init determinism, refusal without --force, preset contents, check
  honors file policy (fixture fires under the file's stricter policy), CLI
  override wins, absent file byte-identity, corrupt/unknown-key refusal.

## C — SARIF 2.1.0 (`--format sarif`)

The integration lingua franca: GitHub Code Scanning, VS Code SARIF viewer,
GitLab. OmniCheck's SARIF is **reproducible** — a claim no heuristic scanner
can make, because there is no timestamp, no absolute path and no unordered
collection anywhere in the render.

- New `src/report_sarif.c`: `oc_report_write_sarif(FILE*, const
  oc_scan_result*)`. SARIF `version: "2.1.0"`, static `$schema` URI,
  `runs[0].tool.driver` = name OmniCheck + version + `rules[]` for **all 24
  registered rules in registry order** (id, name, shortDescription from the
  pass description, defaultConfiguration.level from the default severity).
- `results[]` in the canonical finding order: `ruleId`, `ruleIndex`, `level`
  (error/warning/note), `message.text`,
  `locations[0].physicalLocation.artifactLocation.uri` (the repo-relative
  finding path, forward slashes, percent-escaped by a small deterministic
  escaper — unreserved + `/` kept, everything else `%XX` uppercase hex),
  `region.startLine`/`startColumn`, and
  `partialFingerprints {"omniCheckFingerprint/v1": <fingerprint>}` — the
  stable cross-run identity, the field that makes baseline and triage
  possible in the SARIF world.
- Exit-code policy identical to `--format json` (render returns 0; the shared
  precedence applies). Usage text grows the sarif word.
- Tests: parses as JSON, version 2.1.0, rules count 24, results count ==
  JSON findings count, level mapping, no absolute paths and no timestamps in
  the bytes, double-run byte-identical.

## D — the baseline ratchet (`oc baseline`, `oc check --baseline`, gate)

The adoption killer: first run on a real repo = hundreds of pre-existing
findings. The ratchet makes "new code clean" a checked contract, and the
baseline artifact itself is a pinned, byte-deterministic document —
`omnicheck.baseline/v0` — not a hand-edited ignore list.

- New `src/baseline.c` + `include/oc/baseline.h`: the fingerprint set, loaded
  from a sorted `fingerprints[]` array; lookup by binary search.
- `oc baseline set [paths...] [check flags] --out FILE`: one scan through the
  shared pipeline, then the artifact: `schema`, `tool`, `version`,
  `fingerprint_count`, `fingerprints[]` **sorted lexicographically**
  (byte-determinism). Missing `--out`, corrupt scan → loud.
- `oc check --baseline FILE`: loads the set (missing file → exit 2,
  fail-closed: you asked for it explicitly — the deliberate opposite of the
  spine store's fail-open, which gates an opt-in annotation layer rather than
  an explicit ratchet contract); every finding whose fingerprint is in the
  set is annotated (`"baseline": true` per finding, and a `baseline` meta
  object: applied, file, sha256, total, new) and excluded from the
  `--fail-on` computation — **only NEW findings gate the exit code**.
  Without the flag, report bytes identical (pinned).
- `oc gate --baseline FILE` grows the fifth ledger check `baseline`: after
  the double scan, `new == 0` passes; any new finding fails the gate (the
  clean-as-you-code contract — fix it, or pin a dismissal receipt).
  `checks[8]` has the slot; without the flag the ledger is byte-identical
  to today (4 checks).
- `oc_finding` gains `int in_baseline` (annotation only, rank/exit untouched
  without the flag).
- Tests: set double-run identical + stable sha; check annotates and new
  findings fire (tmpdir corpus: baseline run, then add one offending file);
  exit-code policy (baseline findings never exit-1); missing/corrupt baseline
  exit 2; flag-off byte identity; gate baseline check pass and fail paths;
  ledger honesty (the check note carries the counts).

## E — community hygiene + the 0.4.0 release ritual

- `CONTRIBUTING.md`: the build presets, the test discipline, the spec-first
  wave process, the determinism contract for contributors, the self-scan
  gate commands.
- `SECURITY.md`: reporting path, supported versions, what is in scope for a
  deterministic engine (determinism breaks are security-relevant).
- `CODE_OF_CONDUCT.md`: short, plain, no boilerplate borrowed blind.
- `CHANGELOG.md`: Keep-a-Changelog form; 0.4.0 entries cover SPRINT-28's
  decision tier and SPRINT-29's adoption surface; 0.3.0 summarized honestly.
- Version bump: `CMakeLists.txt` project VERSION and
  `include/oc/common.h` OC_VERSION_STRING → 0.4.0. The only in-tree literal
  pins are the synthetic diff inputs in `tests/test_reportdiff.c` (updated in
  the same wave; historical evidence JSONs under docs/evidence are dated
  records and are never rewritten).

## Waves and gates

| Wave | Content | Gate |
| --- | --- | --- |
| W1 | this spec | commit |
| W2 | A (`oc explain`) | build + tests + self-scan + double-run |
| W3 | B (`.omnicheck.json` + `oc init`) | same |
| W4 | C (SARIF) | same |
| W5 | D (baseline ratchet + gate check) | same |
| W6 | E (hygiene + version bump + CHANGELOG) | same + oracle |
| W7 | docs sweep (README/ARCHITECTURE/audit grows with the surface), final gates, archives | docs audit 100% + loc match, 48+ tests, self-scan, double-run, `oc gate` green on the tree, tar.gz sha256 + bundle HEAD |

Every wave commits separately; every new C file is dogfooded by the engine's
own scan; every new document is byte-deterministic by construction and by
test.
