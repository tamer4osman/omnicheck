# SPRINT-32 — the naming tier (OC041)

*The improvement loop's third sprint. The deferred tier's naming/config
candidate: deterministic identifier-shape checks per named convention.
The discipline is unchanged — fact-only, deterministic, fail-safe —
and the naming wrinkle is explicit: the FACT is the identifier's
character shape (a pure char-class function of the name text); the
CONVENTION is the pack's declared ecosystem norm, overridable by a
budget the way OC001.max_lines is. No regex engine ships.*

## The charter

- **OC041 identifier-convention** (Sonar S100 "function names should
  comply with a naming convention", S117 for the deferred locals): a
  function-definition name whose character shape contradicts the
  grammar's declared convention. The shape classifier is five pure
  char-class tests over the name text — `snake` (underscores, no
  upper), `lower` (no separators), `camel` (internal upper), `pascal`
  (leading upper), `upper` (SCREAMING) — and a name that is not a
  pure identifier (the operator overloads, the `~Destructor` spellings,
  the conversion operators) is the language's own and stays out. The
  convention is a per-grammar TABLE fact (the ecosystem norm, the same
  way the arms column is a grammar fact), carrying the ACCEPTED shape
  set — the constructor/export idioms ride it: go, java, c-sharp,
  php, kotlin, swift, scala, js/ts/tsx accept `pascal` next to
  `camel` (the exported Go symbol, the constructor named after its
  class, the React function component); the C family, python, ruby
  and rust accept `snake` + `lower`.
- **The budget** (the named convention, user-overridable):
  `OC041.function_shape` = `snake|camel|pascal|upper|any` — replaces
  the row's accepted set with the named convention's standard set
  (`snake` accepts snake+lower, `camel` accepts camel+lower, `pascal`
  accepts pascal, `any` accepts everything). The budget joins the
  registry's BUDGETS table (the fail-loud validator knows it).
- **The anchor**: the function symbols the pack's own symbol
  discipline already extracted (the graph's OC_NODE_FUNCTION nodes —
  the same surface OC007's coverage composition and OC005 consume);
  the finding rides the recorded line and name. Zero new grammar
  extraction: the name resolution the packs already own (the c/cpp
  declarator descent, the field-name grammars) is the source of truth.

## The deferred tier (spec'd, not shipped — the loop's next candidates)

- **Locals/params/types** (Sonar S117's surface): the scope tier's
  decls column names the locals, but the convention check on locals
  collides with the single-letter idiom the engine itself uses (`L`,
  `t`) — the accepted-shape sets need a per-kind budget matrix first.
- **Type/constant conventions** (Sonar S101's surface): the struct
  and class names need a type-extraction pass per grammar.
- **Not ever**: autofix engines, incremental caching, ML/statistical
  classifiers, regex/entropy security heuristics. The shape check is
  char classes, never a pattern engine.

## Waves and gates

- **W1** — this spec; full gate; commit.
- **W2** — OC041: the shape classifier, the convention column (the
  15 verified rows), the budget plumbing, the fixtures, tests,
  dogfood; full gate; commit.
- **W3** — the release ritual: version 0.6.0 → 0.7.0, CHANGELOG, the
  docs audit; final gate + sprint archive (tar.gz + sha256 + bundle).

Per-wave gate (all green before any commit): build + ctest (all tests)
+ double-run byte self-scan at the recorded policies + `oc gate` exit 0
with `omnicheck.evidence/v0` + docs audit + `verify_syn_tables.py`.
The kernel inheritance is by construction.
