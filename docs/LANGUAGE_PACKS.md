# Language packs (register, not train)

Language support in OmniCheck is **registered, not trained**: a declarative
`pack.json` binds file extensions to a vendored tree-sitter grammar and
selects which analysis passes run. Adding a language touches zero analysis
code. This document is the reader-facing map of the fifteen shipped packs;
the authoritative per-language adoption contracts are in
[docs/LANGUAGES.md](LANGUAGES.md), and the rule semantics are in
[docs/RULES.md](RULES.md).

- [Pack anatomy](#pack-anatomy)
- [The 15-language capability matrix](#the-15-language-capability-matrix)
- [Per-language bindings](#per-language-bindings)
- [Enabled passes per pack](#enabled-passes-per-pack)
- [Pack-specific rule exclusions](#pack-specific-rule-exclusions)
- [The import-resolver family](#the-import-resolver-family)
- [Adoption waves](#adoption-waves)
- [Adding a language](#adding-a-language)
- [Honesty invariants](#honesty-invariants)

## Pack anatomy

```mermaid
flowchart LR
    subgraph PACK["packs/python/pack.json"]
        P1["id: python"]
        P2["grammar: python"]
        P3["extensions: .py"]
        P4["entry_points: globs + shebang"]
        P5["enabled_passes: 34 of OC001..OC041"]
    end
    subgraph GRAM["vendored grammar"]
        G1["tree-sitter-python<br/>pinned ref"]
    end
    P2 --> G1
    PACK --> DESC["one descriptor entry in parser_ts.c<br/>language fn + comment/import queries<br/>+ complexity kind table"]
    DESC --> REG["registered language<br/>the core passes (OC001-OC011) apply immediately"]
```

Every `pack.json` carries:

| Field | Meaning |
| --- | --- |
| `schema` | `omnicheck.pack/v0` |
| `id` | the pack id used by `packs/<id>/pack.json` and the docs gate |
| `display_name` | human-facing language name |
| `version` | pack data version |
| `grammar` | the descriptor key in `src/parser_ts.c` |
| `extensions` | file suffixes the pack claims |
| `entry_points` | globs that claim modules as entry points (OC006) |
| `enabled_passes` | the exact rule ids this pack runs |
| `notes` | adoption and boundary notes (the honest record) |

The parser descriptor adds the language function, comment/import queries,
the complexity kind table and the symbol/parameter tables. The pack is data;
the descriptor is the only code seam.

## The 15-language capability matrix

| Language | Pack | Vendored grammar (pin) | Ext. scanner | Import resolver | Coverage adapter | Supply manifests | OSV | Entry claim |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| JavaScript | `ts-js` | tree-sitter-javascript v0.25.0 | template chars | v2/v3 + tsconfig paths | Istanbul / V8 | package.json | npm | `main.js`, `**/index.js` globs |
| TypeScript | `typescript` | tree-sitter-typescript v0.23.2 (ts) | none | v2/v3 + tsconfig paths | Istanbul / V8 | package.json | npm | `**/index.ts` glob |
| TSX | `tsx` | tree-sitter-typescript v0.23.2 (tsx) | none | v2/v3 + tsconfig paths | Istanbul / V8 | package.json | npm | `**/index.tsx` glob |
| Python | `python` | tree-sitter-python v0.25.0 | indent / dedent | v3 package-root probing | coverage.py JSON | pyproject.toml · requirements.txt | PyPI | `main.py`, `**/__main__.py`, `**/__init__.py` globs |
| Go | `go` | tree-sitter-go v0.25.0 (grammars org) | none | v1-go dotted → whole package | go coverprofile text | go.mod | Go | `main.go` glob + `package main` fact |
| Java | `java` | tree-sitter-java v0.23.5 | none | v1-java class-file model | JaCoCo XML | pom.xml | Maven | `Main.java`, `**/Application.java` globs |
| C# | `csharp` | tree-sitter-c-sharp v0.24.0 | interpolated strings, optional `;` | v1-csharp namespace dirs | Coverlet Cobertura XML | .csproj · packages.lock.json | NuGet | `Program.cs` glob + static-Main fact |
| Rust | `rust` | tree-sitter-rust v0.24.0 | raw strings, hash lifetimes | v1-rust mod-tree + use-tree | LCOV | Cargo.toml · Cargo.lock | crates.io | `lib.rs`/`main.rs` + `fn main` fact |
| Ruby | `ruby` | tree-sitter-ruby v0.23.1 | heredocs, delimited literals | v1-ruby require_relative + load roots | SimpleCov JSON | Gemfile · Gemfile.lock | rubygems | `bin/*`, `exe/*` globs |
| PHP | `php` | tree-sitter-php v0.24.2 (mixed php+html) | template text, interpolation braces | v1-php PSR-4/PSR-0 + require guard | Clover XML | composer.json · composer.lock | packagist | `index.php`, `**/bin/*` globs |
| C | `c` | tree-sitter-c v0.23.4 | none | v1-c quoted includes | gcovr Cobertura XML | none (honest empty) | none | main-definition parse fact |
| C++ | `cpp` | tree-sitter-cpp v0.23.4 (C grammar inlined) | raw strings, angle brackets | v1-cpp (shares the v1-c channel) + .h routing | gcovr Cobertura XML | none (honest empty) | none | main-definition parse fact |
| Kotlin | `kotlin` | tree-sitter-kotlin 0.3.8 (fwcd) | auto semicolons, interpolation | v1-kotlin declared-fact | Cobertura XML | none (honest empty) | none | top-level main fact |
| Swift | `swift` | tree-sitter-swift 0.7.1-with-generated-files (alex-pinkus) | block comments, raw string parts | v1-swift declared-fact + Package.swift targets | Cobertura XML | none (honest empty) | none | Package.swift target facts |
| Scala | `scala` | tree-sitter-scala v0.23.4 | significant indentation | v1-scala declared-fact + selector expansion | JaCoCo / Cobertura XML (shared reader) | none (honest empty) | none | object-main + `@main` facts |

"None (honest empty)" means no canonical manifest reader was fabricated for
the language: the pack contributes zero manifest rows rather than guessed
ones (Kotlin/Swift/Scala wave 3 and the C/C++ supply tier in v1).

## Per-language bindings

The matrix above is the summary. These are the binding details a pack owner
needs when reading a report or adding fixtures.

### JavaScript (`ts-js`)

Extensions `.js`, `.jsx`, `.mjs`, `.cjs`; entry globs `main.js`,
`**/index.js`. The V8/Istanbul coverage adapters feed the CRAP leaderboard.
The JS family shares the v2/v3 resolver and tsconfig `paths`/`baseUrl`
aliases. `ts-js` enables the full OC001–OC041 set.

### TypeScript (`typescript`)

Extensions `.ts`, `.mts`, `.cts`; entry glob `**/index.ts`. Shares the
JavaScript module surface, resolver and coverage adapters. The TypeScript
and TSX grammars ship from one upstream source tree, so one grammar pin
covers two packs. The dependency pair OC012/OC013 is disabled here; the
pair ships on `ts-js`, Rust, Ruby and PHP.

### TSX (`tsx`)

Extension `.tsx`; entry glob `**/index.tsx`. Same contracts as TypeScript,
with the TSX grammar variant. The `tsx` pack is a sibling pack, not a mode
flag. OC012/OC013 are disabled here as on `typescript`.

### Python (`python`)

Extension `.py`; entry globs `main.py`, `**/__main__.py`, `**/__init__.py`.
The grammar ships an external scanner for indentation (indent/dedent).
Resolver v3 probes package roots; coverage.py JSON is the coverage adapter;
`pyproject.toml` and `requirements.txt` carry the pinned supply facts (PyPI
OSV). The pack enables 34 rules; the dependency pair OC012/OC013 is not
enabled because Python's manifest mapping is not honest in v1. OC017,
OC032, OC034 and OC039 are disabled; OC034 is disabled because the grammar
has no block scoping (a nested-block assignment rebinds).

### Go (`go`)

Extension `.go`; entry glob `main.go` plus the `package main` parse fact.
Resolver v1-go turns dotted imports into whole-package edges; name-level
usage is not modeled, so OC005's verdict set is honestly empty for Go.
`go test -coverprofile` text is the coverage adapter; `go.mod` is the
manifest (Go OSV). OC012/OC013/OC020/OC039 are disabled on this pack; see
[pack-specific exclusions](#pack-specific-rule-exclusions).

### Java (`java`)

Extension `.java`; entry globs `Main.java`, `**/Application.java`. Resolver
v1-java maps single-type/static imports to the one class file they name;
wildcard imports claim the package (fan-out). External names (JDK,
classpath, Maven) stay unresolved — the resolver never reads a manifest.
JaCoCo XML is the coverage adapter; `pom.xml` is the manifest (Maven OSV).
OC012/OC013 are disabled on this pack.

### C# (`csharp`)

Extension `.cs`; entry glob `Program.cs` plus the static-Main fact. Resolver
v1-csharp maps plain usings to namespace directories (dots-to-slashes),
static usings to the type file, aliases in the documented probe order.
Coverlet Cobertura XML is the coverage adapter; `.csproj` and
`packages.lock.json` are the manifests (NuGet OSV). OC012/OC013/OC020 are
disabled on this pack.

### Rust (`rust`)

Extension `.rs`; entry globs `lib.rs`, `main.rs` plus the `fn main` fact.
Resolver v1-rust walks the mod-tree (`mod name;` → module file by stem rule)
and the use-tree (crate/self/super anchors with the item-reading pop
ladder). LCOV is the coverage adapter; `Cargo.toml`/`Cargo.lock` are the
manifests (crates.io OSV). The dependency pair OC012/OC013 is enabled here.
OC017, OC020, OC032 and OC039 are disabled.

### Ruby (`ruby`)

Extensions `.rb`; entry globs `bin/*`, `exe/*`. Resolver v1-ruby resolves
`require_relative` against the requiring file's directory and bare requires
through the documented load-root conventions. The Gemfile decoy discipline:
gem names never resolve to files. SimpleCov JSON is the coverage adapter;
`Gemfile`/`Gemfile.lock` are the manifests (rubygems OSV). OC017, OC020,
OC032, OC034, OC035, OC039 and OC040 are disabled on this pack — the
documented grammar and idiom boundaries.

### PHP (`php`)

Extension `.php`; entry globs `index.php`, `**/bin/*`. The mixed php+html
grammar is the compiled variant. Resolver v1-php maps `use` declarations
through the `composer.json` PSR-4/PSR-0 mapping (longest prefix) and
require/include through the exact-one-static-string guard. Clover XML is
the coverage adapter; `composer.json`/`composer.lock` are the manifests
(packagist OSV). The pack enables 40 rules (the highest count after
`ts-js`). OC034 is disabled on this pack.

### C (`c`)

Extensions `.c`, `.h`; no entry globs — the `main`-definition parse fact
claims entry points. Resolver v1-c resolves quoted includes against the
including file's directory, then the analysis-root probing (`<root>/<p>`,
`<root>/include/<p>`, command-line root order). System includes and macro
paths stay unresolved/recorded. gcovr Cobertura XML is the coverage
adapter; the supply tier is an honest empty (no canonical v1 manifest).
The grammar ships no external scanner. OC012/OC013, OC034 and OC035 are
disabled on this pack.

### C++ (`cpp`)

Extensions `.cpp`, `.cc`, `.cxx`, `.c++`, `.hpp`, `.hh`, `.hxx`, `.h`. The
C++ grammar inlines the C grammar at generation time and ships an external
scanner. The resolver shares the v1-c include channel and adds the approved
`.h` content sniff + project-root routing (`header_routing` report block).
gcovr Cobertura XML is the coverage adapter; the supply tier is an honest
empty in v1. Routed headers parse linkage-normalized. OC012/OC013, OC034
and OC035 are disabled on this pack.

### Kotlin (`kotlin`)

Extensions `.kt`, `.kts`, `.ktm`; no entry globs — the top-level `main`
parse fact claims entry points. The fwcd v0.3.8 grammar ships an external
scanner. Resolver v1-kotlin is the **declared-fact** channel: imports
resolve against recorded package clauses and top-level declaration names of
the analyzed set; wildcard fan-out; the ambiguous member shape keeps a NULL
bind. Cobertura XML is the coverage adapter; the supply tier is an honest
empty. OC012/OC013, OC017, OC020, OC031, OC032 and OC039 are disabled.

### Swift (`swift`)

Extension `.swift`; no entry globs — Package.swift target facts claim
entry points. The alex-pinkus grammar ships an external scanner. Resolver
v1-swift uses the declared-fact module channel plus Package.swift declared
`(target, path)` hints as compilation targets; `#if` directives are
flattened. Files outside every declared target stay module-less — never
import targets. Cobertura XML is the coverage adapter; the supply tier is
an honest empty. OC012/OC013, OC017, OC020, OC031, OC032 and OC039 are
disabled.

### Scala (`scala`)

Extensions `.scala`, `.sc`; no entry globs — object-main and `@main` parse
facts claim entry points. The grammar handles significant indentation.
Resolver v1-scala is the declared-fact channel with selector expansion
(`{A, B}` → one record per selector; both `_` and `*` normalize to `.*`).
JaCoCo/Cobertura XML (shared reader) is the coverage adapter; the supply
tier is an honest empty. OC012/OC013, OC017, OC020, OC032 and OC039 are
disabled.

## Enabled passes per pack

Derived from each `packs/<id>/pack.json` `enabled_passes` array. The
per-pack count is data, not a promise that every rule can fire in every
grammar; the exclusions below are the documented boundaries.

| Pack | Enabled passes |
| --- | ---: |
| `ts-js` | 41 |
| `php` | 40 |
| `java` | 39 |
| `typescript` | 39 |
| `tsx` | 39 |
| `csharp` | 38 |
| `c` | 37 |
| `cpp` | 37 |
| `go` | 37 |
| `rust` | 37 |
| `scala` | 35 |
| `kotlin` | 34 |
| `python` | 34 |
| `ruby` | 34 |
| `swift` | 34 |

## Pack-specific rule exclusions

Every pack enables the OC001–OC011 core set. The rules with documented
per-pack exclusions are:

| Rule | Disabled in | Why |
| --- | --- | --- |
| OC012 / OC013 | c, cpp, csharp, go, java, kotlin, python, scala, swift, tsx, typescript | No honest manifest mapping in v1; the dependency pair ships for ts-js, rust, ruby and php |
| OC017 | kotlin, python, ruby, rust, scala, swift | Walrus/idiom/compile-error shapes cannot express the construct safely |
| OC020 | csharp, go, kotlin, ruby, rust, scala, swift | The pack's syntax table carries no `paramlist` kind |
| OC031 | kotlin, swift | The grammar names no alternative field |
| OC032 | kotlin, python, ruby, rust, scala, swift | `match`/`case`/`when` default semantics differ from the C-family switch |
| OC034 | c, cpp, php, python, ruby | Reused loop-index idiom (c/cpp); nested-block assignment rebinds, no block scoping (php/python/ruby) |
| OC035 | c, cpp, ruby | X-macro re-include boundary (c/cpp); require is a call (ruby) |
| OC039 | go, kotlin, python, ruby, rust, scala, swift | Explicit `fallthrough` (go); match/case/when/switch-entry defaults differ (the other six) |
| OC040 | python, ruby | Python kwarg/walrus shapes are the documented absence; ruby disables the rule |

The full semantics and fix guidance are in [docs/RULES.md](RULES.md).

## The import-resolver family

Resolution is per-language by contract — each grammar's import shapes get an
explicit channel, and an edge always means "the target is part of this
analysis". Ambiguity fails open (NULL bind); externals stay unresolved.

| Resolver | Languages | Channel model | Fail-open behavior |
| --- | --- | --- | --- |
| v2/v3 + tsconfig | JavaScript, TypeScript, TSX | relative paths, tsconfig `paths`/`baseUrl` aliases, package-root probing (v3) | bare specifiers without an alias stay unresolved; stdlib out of scope |
| v1-go | Go | dotted imports resolve to whole-package edges; `package main` claiming | name-level usage not modeled — OC005 verdict set honestly empty for Go |
| v1-java | Java | single-type/static imports → the one class file they name; wildcard = package claim (fan-out) | nested classes and every external name (JDK, classpath, Maven) unresolved — no manifest is ever read |
| v1-csharp | C# | plain usings → namespace directory (dots-to-slashes); static usings → the type file; aliases probed in documented order | no MSBuild reading; unmatched usings stay unresolved |
| v1-rust | Rust | mod-tree (`mod name;` → module file by stem rule) + use-tree (crate/self/super anchors with item-reading pop ladder) | external crate heads stay unresolved — no Cargo read by the resolver |
| v1-ruby | Ruby | `require_relative` against the requiring file's directory; bare requires through the two documented load-root conventions | the Gemfile decoy discipline: gem names never resolve to files |
| v1-php | PHP | `use` declarations through the composer.json PSR-4/PSR-0 mapping of the analysis root (longest prefix); require/include with the exact-one-static-string guard | dynamic/variable requires stay unresolved |
| v1-c / v1-cpp | C, C++ | quoted includes against the including file's directory, then the analysis-root probing (`<root>/<p>`, `<root>/include/<p>`, command-line root order); the approved `.h` content-sniff + project-root routing treatment (`header_routing` report block) | system includes and macro paths stay unresolved/recorded |
| v1-kotlin / v1-scala | Kotlin, Scala | **declared-fact**: imports resolve against recorded package clauses + top-level declaration names of the analyzed set; wildcard fan-out; single requires the declared symbol; Scala adds the selector-expanding channel (`{A, B}` → one record per selector, both `_` and `*` normalize to `.*`) | the ambiguous member shape keeps a NULL bind; nothing guessed from directories or manifests |
| v1-swift | Swift | declared-fact module channel + Package.swift declared `(target, path)` hints as compilation TARGETS; `#if` directives flattened | files outside every declared target stay module-less — never import targets |

All packs share one resolution context (`oc_resolve_ctx`), so import edges
and surface usage marking can never disagree. Unresolvable specifiers stay
unresolved — never guessed — and stdlib/site-packages names are out of scope
by contract.

## Adoption waves

```mermaid
timeline
    title Language adoption - register, not train
    Sprints 0-8 : baseline four packs : JavaScript, TypeScript, TSX, Python : resolver v2/v3, supply tier
    Wave 1 (Sprints 9-16) : Go, Java, C#, Rust, Ruby : the resolver v1 family is born : first external-scanner grammar (C#)
    Wave 2 (Sprints 19-21) : PHP, C, C++ : the mixed php+html grammar : the first no-scanner grammar (C)
    Wave 3 (Sprints 22-24) : Kotlin, Swift, Scala : the declared-fact resolver family : wave 3 opens and continues
```

Full-scope pack order (each adoption = grammar pin + probe + pack + fixtures
+ suite + gates, the fixed recipe): `java` → `csharp` → `rust` → `ruby` →
`php` → `c` → `cpp` → `kotlin` → `swift` → `scala`.

The baseline four contracts live in
[docs/ARCHITECTURE.md](ARCHITECTURE.md); the adoption contracts for the
other eleven are in [docs/LANGUAGES.md](LANGUAGES.md).

## Adding a language

The fixed recipe, in order (never code ahead of the contract):

1. **Contract first.** Write the language contract in
   [docs/LANGUAGES.md](LANGUAGES.md): grammar pin, symbol kinds, the one
   canonical span, comment kinds, complexity kind table, import/resolver
   semantics, surface/entry/coverage/manifest support.
2. **Vendor the grammar** at a dual-source-proven pin. The grammar tree is
   `.gitignore`d by design and re-provisioned by `scripts/vendor.sh`; the
   integrity manifests are `VENDOR.sha256`.
3. **Probe the grammar** against the vendored `node-types.json` before
   writing analysis code. The probe tables are what the passes read.
4. **Add one descriptor entry** in `src/parser_ts.c` (language function,
   comment/import queries, complexity kind table, symbol/parameter tables).
5. **Write `packs/<id>/pack.json`** with schema, id, grammar, extensions,
   entry points and enabled passes.
6. **Add fixtures and a suite.** The fixtures are the executable boundary;
   the suite proves the contract.
7. **Run the gates.** Acceptance harness, determinism audit, docs audit,
   self-scan and the full build matrix. The docs audit requires the pack id
   in `README.md` and `docs/ARCHITECTURE.md`.

No tool code changes are needed for the analysis passes: they are
language-agnostic by construction. The descriptor and the pack data are the
only two seams.

## Honesty invariants

These apply to every pack, unchanged:

- **An edge means the target is part of this analysis.** A specifier that
  cannot be resolved inside the analyzed file set stays unresolved — never
  guessed.
- **A missing manifest reader is an honest empty, not a guessed row.** The
  C/C++ and wave-3 packs contribute zero manifest rows rather than
  fabricated ones.
- **A missing grammar fact is an absence, not a heuristic.** The pack's
  syntax table decides which rules can fire; the table absence is the
  contract (OC020's `paramlist`, OC031's alternative field, OC032/OC039's
  switch shapes).
- **Parse errors are named records.** A file with parse errors is not
  shape-analyzed and never produces a silent exit-0 run.
- **Recovered trees are never shape-analyzed.** The syntax-fact channel only
  reads cleanly parsed files.
- **The pack is data.** Adding a language must not change a pass, a
  resolver or the report contract.

## See also

- [docs/LANGUAGES.md](LANGUAGES.md) — the full per-language contracts.
- [docs/RULES.md](RULES.md) — rule semantics and pack availability.
- [docs/ARCHITECTURE.md](ARCHITECTURE.md) — the parser/resolver/surface
  contracts.
- [docs/PROJECT_STATS.md](PROJECT_STATS.md) — the validation corpus per
  language.
