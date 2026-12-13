# SPRINT-26 — the self-scan goes to zero (errors, warnings, parse errors)

Series state at open: SPRINT-25 closed with the 15-language tree
green on the gate-day dogfood chain. The self-check (linting) CI
process was adopted at the close: `oc check src include` runs on
OmniCheck's own source as a gate. At adoption the gate was RED — the
first full self-scan (fresh clone, v0.3.0 HEAD) reported **432
findings**: 32 parse errors, 4 errors (OC011 self-matches of the
secret-pattern table), 369 warnings (OC001 long-function 74, OC004
complex-function 107, OC008 duplicated-block 91), 27 info. This
sprint drives the gate to **ZERO errors, ZERO warnings, ZERO parse
errors** and wires it into CI as a required job.

## 1. The parse errors (32 → 0)

Root cause: `extern "C"` wrappers — the tree does not parse its own
`include/oc/*.h` headers under the C grammar (the wrapper is not
valid C) and routed C++ headers error under both grammars as-written.
Fix: parse-time **linkage normalization** (`oc_strip_c_linkage`):
a space-preserved scratch copy with the wrappers blanked, byte offsets
identical so every consumer keeps reading the untouched bytes; gated
on the c grammar ALWAYS and on the cpp grammar for routed headers
only. The brain stub semicolon (brain.c:128) fell out with it.
Unit-pinned by `unit_c_linkage_strip` (tests/test_parse_error.c).

## 2. The errors (4 → 0)

The OC011 pattern table self-matched: two patterns (PEM, Slack)
matched the NEEDLE ALONE, so the scanner flagged its own pattern table
and prose naming the tokens. Fix: every pattern carries a charset for
the run after the needle and `after_min` applies to unbounded shapes
too — a credential shape needs payload, not just a prefix. The FP
poisons are unit-pinned never-match (tests/test_sprint5.c); real-shaped
fixture tokens unchanged.

## 3. The warnings (369 → 0): the discipline

Every over-threshold function was refactored under one rule: **body
≤ 60 lines, cyclomatic complexity ≤ 15** (decisions = if/while/do/for/
case-with-value/ternary/&&/||), by **pure code motion** — no behavior
change whatsoever, verified by a byte oracle. Nine committed batches:

| Batch | Scope | Gate after |
| --- | --- | --- |
| A+B | parser_ts.c: the pre-parse language helpers + `oc_parser_ts_parse` (1967 lines, comp 580) → a 58-line phase dispatcher over nine phase drivers | 272 → 210 |
| C | supply.c: every manifest reader, the OSV reader, the secret scanner, the `_ex` dispatch; one exact-basename kind table (the asymmetric `.csproj` suffix / `.kts` alias spellings stay outside it) | 210 → 168 |
| D | coverage.c: every adapter; the two line-record XML readers share one scanner, one record tail (message text reconstructed from the reader label + attribute names — byte-identical) and one set-file arm | 168 → 136 |
| E | imports.c: per-language spec validators, manifest loaders, the resolve pipeline (`oc_imports_resolve_ex_hints` 335 lines comp 91 → per-family arms + dispatcher) | 136 → 100 |
| F | report.c + reportdiff.c: per-section emitters, per-pipeline-stage helpers | 100 → 74 |
| G | brain.c + cli/main.c: command handlers, CLI dispatch chain | 74 → 55 |
| H | json.c + mutate.c + spine.c + triage.c + triage_embed.c (the spine kernel-branch split; the no-kernel stub branch stays verbatim) | 55 → 32 |
| I | mcp.c + lsp.c + compat.c + scan.c + str.c + passes (OC004/OC007 share one finding tail) | 32 → 8 |
| J | the cross-file blocks: src/jsonrpc.c (the JSON-RPC envelope; the transports keep only their frame sinks) + src/xmlmini.c (the bounded-XML token helpers serving both the manifest and the coverage readers) | 8 → 0 |

## 4. The oracle

Every batch was verified against a **pristine pre-sprint build**
(worktree at the pre-SPRINT-26 commit, vendored grammars restored):
the `examples/` scan byte-identical after every batch, across json,
human and llm formats; `ctest` 46/46 after every batch; the
self-scan double-run byte-identical (determinism). Three pre-split
dead guards were removed along the way (conditions subsumed by an
earlier return, or statically false) — recorded here as the only
non-motion edits, each output-equivalent by construction.

## 5. The shared modules the sprint left behind

- `src/jsonrpc.c` + `include/oc/jsonrpc.h` — the JSON-RPC 2.0 reply
  envelope (write-id, result, error); the MCP line sink and the LSP
  Content-Length sink stay with their transports.
- `src/xmlmini.c` + `include/oc/xmlmini.h` — the bounded-XML token
  helpers (skip-construct, tag-name run, quoted attribute) serving
  supply.c's manifest readers and coverage.c's coverage readers.
- `oc_pass_emit_function_finding` — the shared OC004/OC007 emitter
  tail (complexity.c + crap.c).

## 6. The gate

```
oc check src include --packs-dir packs --format json
```

Zero errors, zero warnings, zero parse errors; 46 info findings (the
triage candidates — OC006 unreferenced-module umbrella headers and
plugin modules look the same by design; `--fail-on` defaults to warn,
exit 0). CI runs it as a required job (`.github/workflows/ci.yml`,
job `self-scan`): vendor, configure `-DOC_WERROR=ON`, build, scan,
fail the job on any error or warning finding or any parse error.
