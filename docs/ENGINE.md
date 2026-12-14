# Engine design: pipeline, data model and determinism

This is the reader-facing engine guide. It explains how one scan becomes one
byte-stable report, which module owns each stage, and why the determinism
claims are executable rather than aspirational. The deeper engineering
contracts (parser seam, import resolutions, surface marking, coverage
composition, duplication, triage guardrails) live in
[docs/ARCHITECTURE.md](ARCHITECTURE.md).

- [Design principles](#design-principles)
- [The pipeline](#the-pipeline)
- [Stage by stage](#stage-by-stage)
- [Module map](#module-map)
- [Static structure](#static-structure)
- [The determinism contract](#the-determinism-contract)
- [Memory strategy](#memory-strategy)
- [Surfaces share one seam](#surfaces-share-one-seam)
- [The parse-error contract](#the-parse-error-contract)

## Design principles

Classic linters mix three concerns in one blob: *what is true* (structural
facts), *how bad is it* (severity) and *what to look at first* (attention).
OmniCheck separates them hard:

- **Truth is structural.** Every rule (OC001–OC041) is intent-blind and
  deterministic — it fires on a structurally true statement ("this function
  spans 74 lines", "this pinned dependency is in the OSV snapshot") or it
  does not fire. There are no heuristics, entropy guesses, regex
  free-styling, or model calls in the judgment path.
- **Severity is fixed by the registry.** Rules never up- or downgrade
  themselves based on "context".
- **Attention is delegated, opt-in and revocable.** The OmniDecide sidecar
  may rank findings for the reader, but it can never delete, invent,
  re-severitize or redefine one. If the sidecar is missing, broken, slow or
  lying, the scan fails open and continues unranked.

The payoff is reproducibility, and the principles below are how the code
keeps that payoff honest:

| Principle | What it means in the code |
| --- | --- |
| Register, not train | Languages are `pack.json` descriptors + vendored grammars; adding one touches zero analysis code. The parser descriptor carries the language function, comment/import queries, the complexity kind table and the symbol/parameter tables. |
| Determinism by construction | Sorted discovery, fixed JSON field order, no wall-clock in reports, `(file, line, col, rule)` sort, and fingerprints that exclude line numbers. |
| Honest failure | Parse errors are named records and drive exit 2; nothing is silently dropped; every cap has a counter and a loud refusal. |
| Fail-open sidecar | Triage defects can never break a scan. The auditor tools are the only components allowed to fail closed. |
| Pure passes | A pass reads the graph/context and emits findings into the sink; it never mutates the graph or writes a report. |
| One seam | CLI, graph, LSP and MCP all run `oc_scan_run`; there is no second analyzer to drift. |
| Evidence, not vibes | Every milestone gate is a re-runnable script whose verdict JSON is committed; CI re-runs the ordinary gates on every push. |

## The pipeline

One shared pipeline serves all four surfaces (`oc check`, `oc graph`, LSP,
MCP): **packs → discover → parse → resolve → analyze → (triage) → sort →
report**.

```mermaid
flowchart TD
    START(["oc check paths..."]) --> DISC["file discovery<br/>ignore-aware, sorted, deduped"]
    PACKS[["packs/*.json<br/>declarative language packs<br/>grammar + extensions + pass list"]] --> PARSER
    DISC --> PARSER["parser backend<br/>tree-sitter<br/>14 grammar trees, 15 languages"]
    PARSER --> GRAPH["unified graph<br/>file / function / class / variable nodes<br/>imports edges, comment docs, complexity"]
    GRAPH --> RESOLVE["import resolution<br/>JS family: relative + tsconfig paths (v2/v3)<br/>per-language family: v1-go … v1-scala"]
    RESOLVE --> CTX["analysis context<br/>coverage, surface, duplication index"]
    CTX --> PASSES["analysis passes OC001-OC041<br/>pure, intent-blind, deterministic"]
    PASSES --> TRIAGE{"--triage and<br/>OC_OMNIDECIDE_BIN set?"}
    TRIAGE -->|"yes: one JSON line in, one out"| OD["OmniDecide sidecar<br/>rank-only, fail-open, budgeted"]
    TRIAGE -->|"no (default)"| SORT
    OD --> APPLY["apply loop<br/>writes triage_rank / triage_confidence only"]
    APPLY --> SORT
    SORT["deterministic sort<br/>file, line, col, rule"] --> REPORT["byte-stable report<br/>omnicheck.report/v0<br/>JSON + human renderers"]
    REPORT --> OUT1["stdout JSON"]
    REPORT --> OUT2["human grouped text"]
    REPORT --> OUT3["LSP diagnostics (oc lsp)"]
    REPORT --> OUT4["MCP tools (oc mcp)"]
```

The sidecar box is the only non-deterministic-capable component in the
diagram, and the pipeline is built so that it *cannot matter*: with the box
absent, the report bytes are identical to the ranked run minus the two
annotation fields.

## Stage by stage

### 1. Packs

`packs/<id>/pack.json` declares the language pack: schema, id, grammar,
extensions, entry points and enabled passes. Packs are loaded globally;
only matching files are analyzed. The `packs:` line in a report lists every
registered language regardless of the paths passed.

### 2. Discovery

`discover.c` walks the requested paths, applies the ignore rules, sorts and
dedupes the file list. Discovery is pack-agnostic: the pack decides which
files are parseable, not which files are visited.

### 3. Parse

`parser.c` is the backend seam; `parser_ts.c` is the tree-sitter
implementation. The parser records raw symbols, comments, imports and the
parse-time complexity facts. The one canonical function span (the OBS-2
contract) is set here: OC001, OC004, OC007 and coverage composition all read
the same field.

Parse-time linkage normalization blanks `extern "C"` wrappers in a
space-preserved copy (the C grammar always; the C++ grammar for routed
headers) so byte offsets are unchanged.

### 4. Graph and resolve

`graph.c` builds the unified graph: file/function/class/variable nodes,
import edges, per-file docs, and function-level complexity. `imports.c`,
`tsconfig.c` and the per-language resolver family turn raw specifiers into
edges only when the target is part of the analyzed set. Ambiguity fails
open (NULL bind); externals stay unresolved.

### 5. Analysis context

`surface.c` computes exports, import bindings, usage marking and entry-point
classification (OC005/OC006). `coverage.c` composes the coverage adapters
and the CRAP-ms data. `dup.c` builds the duplication index for OC008.

### 6. Passes

`pass.c` runs the registered `oc_pass` implementations in
`src/passes/*.c`. Every pass is pure: it reads the graph/context and emits
findings into the sink; it never mutates the graph or writes a report.
Rules are intent-blind and deterministic, and severities are fixed by the
registry.

### 7. Triage (optional)

`triage.c` is the client for the OmniDecide protocol v0 sidecar. It is
opt-in, rank-only, fail-open and budgeted. It may write only
`triage_rank` and `triage_confidence`; every guardrail failure leaves the
scan unranked and byte-identical to a no-triage run. See
[docs/OMNIDECIDE.md](OMNIDECIDE.md).

### 8. Sort and report

`finding.c` sorts findings by `(file, line, col, rule)`. `report.c` writes
the fixed-field-order JSON (`omnicheck.report/v0`) or the grouped human
text. `json.c` is the fixed-order writer and strict parser shared by every
report/diff/triage/mutate/transport writer.

## Module map

Dependency graph of the first-party modules (vendored tree-sitter runtime
and OmniDecide-C kernel shown as external boundaries):

```mermaid
graph LR
    subgraph CLI["oc binary - src/cli"]
        CMD["command dispatch<br/>check, graph, packs, brain,<br/>lsp, mcp, compat, mutate,<br/>diff, pin, baseline, suppress,<br/>explain, init, gate"]
    end
    CMD --> SCAN["scan.c<br/>the shared pipeline"]
    CMD --> LSP["lsp.c<br/>LSP 3.17 over stdio"]
    CMD --> MCP["mcp.c<br/>MCP tools over stdio"]
    CMD --> MUTATE["mutate.c<br/>mutation engine"]
    CMD --> COMPAT["compat.c<br/>breaking-change gate"]
    SCAN --> DISC["discover.c<br/>sorted discovery"]
    SCAN --> PARSER["parser.c / parser_ts.c<br/>backend seam"]
    PARSER --> TS[("tree-sitter runtime<br/>14 grammar trees<br/>15 languages (vendored)")]
    SCAN --> GRAPHM["graph.c<br/>nodes, edges, docs"]
    SCAN --> PASSM["pass.c + passes/*.c<br/>OC001-OC041"]
    SCAN --> TRIAGE["triage.c<br/>sidecar client + guardrails"]
    SCAN --> SUPPLY["supply.c<br/>OSV snapshot, secrets"]
    SCAN --> REPORT["report.c<br/>JSON + human writers"]
    PASSM --> COV["coverage.c<br/>Istanbul / V8 / coverage.py<br/>JaCoCo / Cobertura / LCOV<br/>SimpleCov / Clover"]
    PASSM --> DUP["dup.c<br/>duplication index"]
    PASSM --> SURF["surface.c<br/>exports + bindings"]
    PASSM --> IMPORTS["imports.c / tsconfig.c<br/>resolver v2/v3 + v1 family"]
    IMPORTS --> PATHU["pathutil.c"]
    TRIAGE -->|"JSONL protocol v0"| ODK[("oc-omnidecide-provider<br/>vendored OmniDecide-C kernel")]
    REPORT --> JSON["json.c<br/>fixed-order writer + strict parser"]
    PARSER --> ARENA["arena.c<br/>bump allocator"]
    GRAPHM --> ARENA
    REPORT --> FINDING["finding.c + fingerprint.c<br/>model, sort, FNV-1a identity"]
```

`scan.c` is the single seam under all surfaces — LSP and MCP sessions produce
findings byte-identical to a plain `oc check` for the same inputs.

### Module responsibilities

| Module | File(s) | Responsibility |
| --- | --- | --- |
| arena | `arena.c` | bump allocator; all long-lived parse products live here |
| str | `str.c` | string views (FNV-1a) + growable buffers; the canonical JSON string escaper shared by every writer |
| json | `json.c` | writer (fixed field order) + strict parser (arena DOM) + JSONC-lenient variant (tsconfig) |
| fingerprint | `fingerprint.c` | stable finding identity |
| finding | `finding.c` | finding model, sink, deterministic sort |
| graph | `graph.c` | nodes (file/function/class/variable), edges, per-file docs; function nodes carry parse-time `complexity` |
| imports | `imports.c` | raw specifier records → `OC_EDGE_IMPORTS`; resolver v2/v3 plus the per-language v1 family |
| pathutil | `pathutil.c` | lexical path join/normalize/dirname shared by the resolver stack |
| tsconfig | `tsconfig.c` | tsconfig.json/jsconfig.json paths+baseUrl alias resolution |
| surface | `surface.c` | module surface: exports, import bindings, usage marking, entry-point classification |
| coverage | `coverage.c` | coverage ingestion and per-span composition for OC007 / CRAP-ms |
| dup | `dup.c` | duplication index for OC008 |
| supply | `supply.c` | manifest parsing, OSV snapshot matching, deterministic secret patterns |
| mutate | `mutate.c` | mutation engine: operator sets, serial runner, content-hash cache, survival report |
| compat | `compat.c` | public-surface diff of two analysis roots |
| pack | `pack.c` | `pack.json` loader + validation, extension matching |
| discover | `discover.c` | recursive, ignore-aware, sorted file discovery |
| parser | `parser.c`, `parser_ts.c` | backend seam; tree-sitter implementation |
| pass | `pass.c`, `src/passes/` | registry + pure analysis passes |
| triage | `triage.c` | sidecar client with guardrails |
| brain | `brain.c` | advisory experience layer: dual-grain memory, published blend, federation |
| spine | `spine.c` | decision pins, dismissal receipts, replay |
| gate | `gate.c` | double-scan determinism proof, spine replay, receipt verification, evidence ledger |
| roadmap | `roadmap.c` | published-weight fusion over the churn snapshot and experience |
| rulecards | `rulecards.c` | the pinned rule cards behind `oc explain` |
| occonfig | `occonfig.c` | `.omnicheck.json` discovery, loud refusals, presets |
| report_sarif | `report_sarif.c` | reproducible SARIF 2.1.0 render |
| baseline | `baseline.c` | the ratchet artifact and fail-closed scan seam |
| cli | `src/cli/main.c` | command dispatch |

The complete module table, including the transport and XML helpers, is in
[docs/ARCHITECTURE.md](ARCHITECTURE.md#modules).

## Static structure

The core domain objects and how they compose (public C11 API, `include/oc/`):

```mermaid
classDiagram
    class oc_pack_set {
        +oc_pack[] packs
        +load(pack_json_path)
        +match_extension(path) oc_pack
    }
    class oc_graph {
        +oc_node[] nodes
        +oc_edge[] edges
        +per_file_docs
        +build(analyzed_files)
    }
    class oc_node {
        +oc_node_kind kind
        +char* name
        +oc_span def_extent
        +uint32_t complexity
    }
    class oc_pass_ctx {
        +oc_graph* graph
        +oc_surface* surface
        +oc_coverage* coverage
        +oc_dup_index* dup
        +oc_finding_sink* sink
    }
    class oc_finding {
        +char rule_id
        +char* file
        +uint32_t line
        +char severity
        +uint64_t fingerprint
        +int32_t triage_rank
        +double triage_confidence
    }
    class oc_pass_registry {
        +register_builtin_passes()
        +run_all(ctx)
    }
    class oc_report {
        +findings_sorted
        +meta_counters
        +parse_errors
        +write_json(out)
        +write_human(out)
    }
    oc_pack_set --> oc_graph : grammar drives parse
    oc_graph --> oc_node : owns
    oc_pass_registry --> oc_pass_ctx : consumes
    oc_pass_ctx --> oc_finding : emits
    oc_finding --> oc_report : sorted into
```

Notes on the model:

- Every function node carries **one** canonical span (the definition extent);
  OC001, OC004, OC007 and coverage composition all read the same field.
- `fingerprint` is FNV-1a 64-bit over length-prefixed `rule_id, file,
  anchor[, normalized_snippet]` — line numbers are deliberately excluded so
  findings survive code motion.
- `triage_rank` / `triage_confidence` are the ONLY fields the sidecar can
  write; they default to "unranked" and every consumer sees the confidence
  value (confidence-exposed guardrail).
- The report carries `meta` counters and `parse_errors` as named records; no
  error is silently dropped.

## The determinism contract

1. Discovery sorts and dedupes; findings sort by `(file, line, col, rule)`.
2. Reports contain no wall-clock timestamps or durations; the JSON writer
   emits a fixed field order (`omnicheck.report/v0`).
3. Fingerprints are FNV-1a 64-bit over length-prefixed
   `rule_id, file, anchor[, normalized_snippet]` — line/column excluded so
   findings survive code motion; comment findings fold in normalized marker
   text to stay distinct.
4. `tests/test_cli` asserts byte-identical reports across runs; the M5
   determinism audit asserts ONE digest across all four build cells on a
   10,000-file corpus (digest committed in the evidence bundle).

The determinism claim is executable: a double scan is part of `oc gate`,
and the committed M5 verdict records the corpus digest and the worst wall
time against the budget. `oc gate` also replays the spine and verifies the
suppression receipts, so a run's honesty is a per-run artifact
(`omnicheck.evidence/v0`), not a README claim.

### What determinism does not mean

- It does not mean "the same findings forever": a rule-budget change, a
  pack change or a new grammar pin changes the findings — deterministically.
- It does not mean "no clock anywhere": the tool may timestamp its own
  logs, but report bytes never contain a wall-clock field.
- It does not mean "the sidecar is deterministic": the sidecar may be
  non-deterministic; the pipeline is built so it cannot alter truth, only
  attention, and a failed sidecar leaves the report unranked.

## Memory strategy

Analysis structures are arena-allocated and freed in one shot; growables have
explicit destroy functions. The sanitize preset runs the whole suite under
ASan+UBSan with leak detection. The security assessment's memory fixes
(JSON vector growth, Rust use-tree depth, Go coverprofile bounds, tree-depth
bounds) are documented in [docs/SECURITY.md](SECURITY.md).

## Surfaces share one seam

`scan.c` is the single seam under `oc check`, `oc graph`, LSP and MCP. The
command layer only translates transport input into the same scan request and
renders the same report model. This is why the surfaces cannot drift:
there is no second analyzer.

| Surface | Transport | Findings source |
| --- | --- | --- |
| `oc check` | stdout | `oc_scan_run` |
| `oc graph` | stdout JSON | the same graph built by `oc_scan_run` |
| `oc lsp` | LSP 3.17 over stdio | the same scan pipeline, published as diagnostics |
| `oc mcp` | MCP tools over stdio | the same scan pipeline, exposed as `scan`/`findings`/`rules` |

## The parse-error contract

A file that does not parse cleanly is a **named record**, not a silent skip:

- `parse_errors` lists the file, `error_nodes`, `first_line` and
  `first_column`.
- `meta.files_with_parse_errors` counts them.
- The process exits `2` when files failed to parse, even if findings were
  produced.
- A recovered tree is never shape-analyzed; the syntax-fact channel only
  reads cleanly parsed files.

This is the "honest failure" principle in executable form: a broken file can
never yield a silent exit-0 run.

## See also

- [docs/ARCHITECTURE.md](ARCHITECTURE.md) — full engineering contracts.
- [docs/RULES.md](RULES.md) — rule semantics.
- [docs/LANGUAGE_PACKS.md](LANGUAGE_PACKS.md) — the language matrix.
- [docs/OMNIDECIDE.md](OMNIDECIDE.md) — the triage sidecar.
- [docs/VERIFICATION.md](VERIFICATION.md) — how the engine is proven.
