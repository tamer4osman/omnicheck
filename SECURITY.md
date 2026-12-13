# Security Policy

## Scope

OmniCheck is a static analysis engine: it reads code, parses it, and
emits reports. It does not execute the analyzed code, does not open
network connections, and does not fetch anything at scan time (the OSV
snapshot and the vendored grammars are committed to the tree). A scan
runs with the privileges of the user who invoked it.

## What counts as a vulnerability here

- **Determinism breaks.** If the same command on the same tree produces
  different bytes across runs, the evidence chain the tool exists to
  provide is broken. Treat it as a security-relevant defect.
- **Path traversal / arbitrary writes.** The only files the engine writes
  are the ones explicitly named on the command line (`--out`,
  `--spine-file`, brain/roadmap outputs, mutation caches). Any other
  write is a vulnerability.
- **Code execution via analyzed input.** A malicious repository should be
  safely scannable: a fixture that crashes the parser, overflows a
  buffer, or injects bytes into a report document is a vulnerability.
  The fuzz corpus (`tests/fixtures_fuzz/`, NUL-byte inputs) is part of
  the regression suite for exactly this reason.
- **Silent data loss in decision artifacts.** A spine store or brain
  memory that drops, reorders or rewrites recorded decisions without a
  loud refusal undermines the audit trail.

## What is explicitly out of scope

- Findings quality disputes ("your rule flagged my code wrongly") — that
  is an issue, not a security report.
- Resource exhaustion by gigantic repositories without explicit limits —
  bounded readers exist where the spec demands them; pathological-but-
  finite memory growth on a giant input is a performance issue.

## Reporting

Report privately via the repository's security advisory interface
(Security → Advisories → New draft security advisory). Do not open a
public issue for anything matching the scope above.

Include: the `oc --version` output, the exact command line, the analyzed
fixture (or a minimal reproduction), and — for determinism reports — the
two outputs and their `cmp` result.

## Supported versions

The main branch at HEAD and the latest release tag. The engine is
versioned (0.4.0 at this writing); determinism guarantees hold per
release: byte outputs may change BETWEEN releases (that is what the
changelog documents), never within one.
