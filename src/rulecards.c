#include "oc/rulecard.h"

#include <stddef.h>
#include <string.h>

#include "oc/pass.h"

/*
 * The 24 cards, registry order (OC001..OC024). The prose is pinned:
 * `oc explain` output must be byte-deterministic, so the table is fixed
 * data -- improving a card is a source change like improving a rule.
 * Every `fix` names the honest way out (including the explicit policy
 * key when the budget itself is the wrong part), never a silence.
 */
static const oc_rulecard CARDS[] = {
    {"OC001",
     "a function definition whose body spans more lines than the configured budget "
     "(OC001.max_lines, default 60)",
     "long functions concentrate decisions and mutable state, hide the control "
     "flow behind scroll, and are the primary carrier of duplication; every "
     "reader pays for the whole body to understand one part",
     "split along the internal decision seams (extract cohesive phases into "
     "named functions); if the budget is wrong for the codebase, set "
     "OC001.max_lines explicitly -- never by silencing the finding"},
    {"OC002",
     "an open TODO / FIXME / HACK marker left in a comment",
     "unresolved intentions rot into misleading documentation; debt that is "
     "only a comment is invisible to planning and to every tool that triages "
     "by tracked state",
     "resolve the marker and delete it, or convert it into a tracked issue "
     "reference and re-word the comment to state the current contract"},
    {"OC003",
     "a strongly connected component of imports spanning more than one file "
     "(computed on the first file of the run)",
     "import cycles force initialization-order coupling, make incremental "
     "rebuilds stale-prone, and make it impossible to extract either module "
     "without touching the other",
     "break the cycle at the weakest edge (the consumer that uses the least "
     "of its provider); move the shared types into a leaf module both sides "
     "may import"},
    {"OC004",
     "cyclomatic complexity above OC004.max_complexity (default 15)",
     "complexity is the best-measured predictor of defect density; past the "
     "budget every added branch compounds the test burden quadratically (the "
     "CRAP term)",
     "flatten conditionals with early returns, replace flag-else chains with "
     "table dispatch, extract named predicates; set OC004.max_complexity "
     "explicitly if the codebase needs another budget"},
    {"OC005",
     "an exported symbol never imported by any analyzed file (reported only in "
     "files that are themselves imported; wildcard/require/dynamic use fails open)",
     "dead public API is a false claim in the interface contract -- every "
     "reader pays to understand it and every refactor must preserve it",
     "delete the export (and its implementation when no other caller "
     "remains), or narrow it to module visibility; the export surface is a "
     "contract -- keep it minimal"},
    {"OC006",
     "an analyzed file with no inbound import edges and no entry-point rule "
     "(pack entry_points, shebang, package main, test conventions)",
     "orphan modules are unreachable by rot or by design; either way they "
     "compile, drift from the live tree, and mislead navigation and review",
     "delete the dead module, wire it in if it was meant to be reachable, or "
     "add its convention to the pack's entry_points so the intent is proven"},
    {"OC007",
     "CRAP(m) = comp^2 * (1 - cov/100) + comp above OC007.max_crap (default "
     "30), composed from Istanbul / coverage.py reports",
     "CRAP names exactly the functions that are complex AND untested -- the "
     "highest-yield test targets; a complex covered function is legitimate, "
     "an untested complex one is not",
     "write the characterization tests that collapse the (1 - cov) term, "
     "then simplify the function; set OC007.max_crap explicitly if the "
     "budget is wrong"},
    {"OC008",
     "a normalized line block (OC008.min_block, default 10) duplicated verbatim "
     "in 2+ locations; one finding per location, text-verified",
     "copies diverge independently; the fix applied to one copy silently "
     "misses the others, and the block count grows every time the same "
     "change is re-made",
     "extract the block into one named function (a shared module when the "
     "copies live in different layers) and call it from every site; tune "
     "OC008.min_block explicitly if the idiom needs it"},
    {"OC009",
     "a pinned dependency matching the vendored OSV snapshot (error); an "
     "unpinned requirement that cannot be matched (warn); needs --osv-snapshot",
     "a known CVE in a pinned dependency is attacker-reachable surface the "
     "moment the affected path ships; the snapshot is vendored so the match "
     "is reproducible, not a live-API guess",
     "bump to the first fixed version from the OSV record, re-lock, re-run; "
     "if the advisory truly does not apply, record the justification in the "
     "project -- never by silencing the rule"},
    {"OC010",
     "a manifest declaring no licence (package.json / pyproject.toml [project] "
     "license / composer.json); requirements.txt and lockfile tiers out of scope",
     "without a declared licence nobody can legally consume or redistribute "
     "the code, and every consumer tool must assume the most restrictive "
     "default",
     "declare the intended licence in the manifest's licence field"},
    {"OC011",
     "a credential-shaped pattern in source (AWS AKIA key id, PEM private key "
     "header, GitHub ghp_ token, Slack xox token: error; generic secret-name "
     "assignment: warn)",
     "committed secrets are permanent -- history keeps them after deletion; "
     "the fixed-pattern table means the finding is reproducible by "
     "construction, never a statistical guess",
     "revoke and rotate the exposed credential immediately, move the value "
     "to the secret manager or environment, and read the placeholder the "
     "deployed environment provides"},
    {"OC012",
     "a declared dependency whose root is named by no analyzed import record "
     "(npm/rust/ruby/php packs; lock files never contribute declarations)",
     "unused dependencies bloat installs, widen the supply-chain attack "
     "surface, and mask which packages the code really needs",
     "remove the declaration and its lockfile entry; if the dependency is "
     "consumed by a tool or build script rather than source imports, record "
     "that in the project -- the matching policy never guesses"},
    {"OC013",
     "an import record's root naming no declared dependency and no known "
     "standard-library or project-internal name (fixed stdlib tables)",
     "code that imports what the manifest does not declare builds in one "
     "environment and fails in every other (the phantom-dependency build)",
     "add the package to the manifest at the version actually tested, or "
     "correct the import when it is a typo or a stale path"},
    {"OC014",
     "a statement following a terminator (return/break/continue/throw/panic/"
     "exit) in the same block; jump-target labels restart reachability",
     "unreachable code executes never but is read always; it contradicts "
     "the terminator above it and hides what the author meant to happen "
     "next",
     "delete the dead statements, or fix the terminator when the "
     "fallthrough was intended; a label legitimately restarts the walk"},
    {"OC015",
     "self-assignment (x = x) or self-equality (x == x); the x != x NaN idiom "
     "is the documented boundary",
     "self-assignment is a typo of the intended target and self-equality is "
     "a tautology; both are statements about nothing that reviewers must "
     "decode",
     "assign or compare the intended operand; where a NaN test was meant, "
     "write the language's explicit NaN check instead"},
    {"OC016",
     "an else-if chain repeating a condition text, or one switch carrying two "
     "identical case-label literals",
     "the second arm can never execute; its presence claims behavior the "
     "program does not have, and the dead arm is where intended fixes land "
     "without effect",
     "delete the dead arm, or differentiate the conditions; when the second "
     "arm was meant to refine the case, the first condition is the wrong "
     "part"},
    {"OC017",
     "an if/while condition holding an assignment not wrapped in parentheses "
     "(the gcc -Wparentheses discipline; nine packs)",
     "if (x = y) reads as equality to every human reviewer and silently "
     "binds the branch to the assigned value; the bug class is old and "
     "still ships",
     "write the comparison you mean (==), or make the assignment intent "
     "visible with explicit parentheses and a named condition"},
    {"OC018",
     "a call name or literal pair on the language's fixed insecure table "
     "(eval, weak digests, disabled TLS verification)",
     "these APIs are the canonical injection and downgrade-attack entry "
     "points; the table is fixed per language, so the finding reproduces "
     "byte-for-byte across runs",
     "replace eval with a parser or explicit dispatch, use the strong "
     "digest (SHA-256 family), keep certificate/TLS verification on; "
     "aliased imports evade the table by design (the never-guess direction)"},
    {"OC019",
     "a comment whose stripped body trial-parses clean and carries code-shaped "
     "nodes (>= 2 statements or >= 1 declaration; the verdict is recorded at "
     "parse time)",
     "commented-out code is unversioned history: it drifts from the live "
     "tree, cannot be tested, and every reviewer must read it to prove it "
     "is dead",
     "delete it -- version control remembers -- or restore it as live code "
     "when it is still needed"},
    {"OC020",
     "a doc block directly above a function naming a parameter the signature "
     "does not declare (js/ts/tsx, java, php, python, c/cpp)",
     "stale parameter documentation is worse than none: it teaches callers "
     "an interface that does not exist, and the wrong name spreads from the "
     "docs into every new call",
     "update the doc block to the current signature (or delete the stale "
     "tag); the sphinx typed form is read to its last word"},
    {"OC021",
     "an exported (surface) function or method carrying no doc comment in the "
     "gap above its definition (the decorator lines are the transparent "
     "convention; python docstrings count)",
     "the export surface is the API strangers consume; undocumented exports "
     "force every consumer into the implementation to learn behavior",
     "write the doc comment above the export, or narrow the symbol out of "
     "the surface when it was never meant to be public"},
    {"OC022",
     "control-flow nesting depth above OC022.max_depth (default 4) inside one "
     "function; each named definition roots its own walk",
     "past a few levels readers track a state stack mentally; deep nesting "
     "is where forgotten guard clauses and missed cleanup paths live",
     "invert the conditions into early returns, extract the inner levels "
     "into named helpers; set OC022.max_depth explicitly if the codebase "
     "needs another budget"},
    {"OC023",
     "a function/method declaring more than OC023.max_params parameters "
     "(default 5)",
     "parameter lists beyond working memory force call-site mistakes that "
     "type checks cannot fully catch (swapped same-type arguments)",
     "group the related parameters into a context/options struct (the "
     "engine's own state-threaders took exactly this path); the homogeneous "
     "6-9 idiom may set OC023.max_params=9 explicitly"},
    {"OC024",
     "cognitive complexity above OC024.max_complexity (default 15): +1 base, "
     "+1+depth per nesting container, +1 flat per else/elif/catch chain "
     "break, +1 per logical operator",
     "cognitive complexity is calibrated to how hard code is to UNDERSTAND "
     "(the increment a reader pays), which tracks review defects better "
     "than raw branch counts",
     "flatten nesting first (the depth-weighted term is the expensive one), "
     "score chain logic per operator sequence, name predicate helpers; set "
     "OC024.max_complexity explicitly when the budget is wrong"},
    {"OC025",
     "a relational/logical operator (<, <=, >, >=, &&, ||) carries "
     "identical normalized operands on both sides (x < x, x && x)",
     "the expression is constant as written -- usually a copy-paste or a "
     "leftover rename; the compiler cannot warn because the form is legal; "
     "the equality spellings are OC015's fact",
     "read the two operands and decide which one the intent names; if the "
     "duplicate evaluation is intentional, restructure so the fact is "
     "visible (a named helper or a comment the next reader can verify)"},
    {"OC026",
     "a ternary returns boolean literals on both branches (c ? true : false): "
     "the expression IS the condition (or its negation)",
     "the ternary spells out a conversion the condition already is -- two "
     "extra branches for a fact the condition states alone, and each reads "
     "as a different type than it evaluates to",
     "write the condition directly (b = c; or b = !c); the 1/0 idiom and "
     "mixed-type branches never fire; go/rust/ruby/kotlin/scala express "
     "the ternary as an if-expression and stay out of this rule"},
    {"OC027",
     "an if/elif condition is a bare literal (if (1), if (true), if (0)): "
     "the branch is decided at parse time and the untaken side is dead as "
     "written",
     "a constant branch usually marks disabled code, a debug toggle left "
     "in, or a macro boundary -- and the dead side drifts from the live "
     "one every edit",
     "delete the dead branch, or make the toggle real (a named constant, "
     "a build flag); while(true) loops and the C do-while(0) macro "
     "discipline never fire"},
    {"OC028",
     "a comparison tests against the boolean literal true/false "
     "(x == true, x != false): the literal side decides nothing",
     "x == true IS x and x != false IS x; the comparison adds a "
     "redundancy that suggests the author doubted the type or the "
     "condition",
     "use the expression directly (if (x) / if (!x)); for languages with "
     "truthiness semantics, keep the explicit form only where the type is "
     "genuinely ambiguous"},
    {"OC029",
     "an equality test (== / !=) compares against a float literal "
     "(d == 1.5): binary floating point rounds, so the literal usually "
     "names a value the type cannot hold exactly",
     "0.1 has no exact binary representation; accumulated rounding makes "
     "an equality test a latent mismatch that fails far from its cause",
     "compare inside a tolerance (fabs(a - b) <= eps) or test a range; "
     "integer literals and relational range checks never fire"},
    {"OC030",
     "a control-construct body (if/else/while/for/catch) holds no "
     "statement and no comment",
     "an empty if or else body is either a leftover stub or a missing "
     "implementation -- and an empty else is indistinguishable from a "
     "missing else at the call site",
     "delete the construct, write the body, or declare the intent with a "
     "comment (a container whose span carries a comment never fires); "
     "switch arms are the fallthrough idiom and stay out"},
    {"OC031",
     "an if and its else branch carry identical body text: the condition "
     "selects nothing",
     "two branches with the same implementation usually mark a copy-paste "
     "of one branch and an unedited twin -- the divergence the author "
     "meant never happened",
     "diff the two branches against the intent; delete the condition (one "
     "block suffices) or make the else branch its own implementation; the "
     "else-if chain is OC016's fact"},
    {"OC032",
     "a switch statement carries no default arm (and no arms at all fires "
     "the same way)",
     "the default arm is the switch's own else -- without it every "
     "unlisted value falls through silently, and a new enumerator is "
     "invisible to this switch",
     "add the default arm: handle the unlisted values or assert them "
     "loudly (the engine's own switches carry a default for exactly this "
     "reason); the grammars whose default semantics differ (match/case "
     "wildcard or compiler-exhaustive forms) stay out of the rule"},
    {"OC033",
     "a local declaration whose name is never mentioned again inside its "
     "enclosing definition (zero later occurrences -- the strongest form "
     "of the fact)",
     "an unread local is a stub for code that never arrived, or the read "
     "was deleted and the declaration stayed -- either way the reader "
     "pays for a name that does nothing",
     "delete the declaration, or finish the code that was meant to read "
     "it; parameters are OC023's neighbor, not this rule; an attribute "
     "target (obj.x = 1) is a write, not a declaration"},
    {"OC034",
     "a name declared in a nested block is already declared in an "
     "enclosing block of the same definition",
     "the inner declaration makes the outer name unreachable for the "
     "whole inner block -- how a rename silently changes nothing and a "
     "bug hides behind two spellings of one intent",
     "rename one of the two (the inner is usually the newcomer), or "
     "delete the redundant inner declaration; a parameter shadowing a "
     "global and sibling functions reusing a name stay out"},
    {"OC035",
     "the same import/include record appears twice in one file "
     "(whitespace-normalized text)",
     "a repeated import is a leftover merge artifact at best and a "
     "load-order dependency at worst",
     "keep one record (the anchor is the second occurrence); the c/cpp "
     "packs disable the rule -- the X-macro re-include boundary is the "
     "recorded pack decision"},
    {"OC036",
     "the same string literal appears OC036.min_count (default 3) or "
     "more times in one file, each at least OC036.min_length (default "
     "15) chars",
     "a repeated literal is a name waiting to exist -- the copies drift "
     "apart exactly when the value must change (Sonar S1192's knobs, "
     "set noise-safe by default)",
     "hoist the literal into a named constant (the message tables in "
     "this engine's own code are the pattern); the anchor is the second "
     "occurrence, the interpolated template shapes stay out"},
    {"OC037",
     "a dereference of a local whose last straight-line write is the "
     "null fact (the null-literal kind, or the C family's NULL/nullptr "
     "spellings)",
     "dereferencing a null pointer is undefined behavior -- the crash is "
     "real, and here the proof is too: the state walk shows the write and "
     "every read since (the Infer null-deref family, deterministically)",
     "null-check before the dereference (or let the write that matters "
     "land first); the proof dies on any other write to the variable, so "
     "a finding here is exact, not heuristic"},
    {"OC038",
     "a stored value overwritten before any read -- a plain assignment "
     "or a declaration initializer followed by another write with no "
     "read in between",
     "the first store is work the program provably never observes; it "
     "misleads every reader about which value matters (Sonar S1854; "
     "reads include compound assignments, &addr and increments)",
     "delete the dead store, or reorder so the surviving store is the "
     "one that matters; the end-of-scope variant is deliberately out of "
     "v1 -- a final unread write is a different, harder contract"},
    {"OC039",
     "a switch arm whose last statement is a plain statement -- control "
     "provably reaches the next arm",
     "implicit fallthrough hides a missing break and silently runs the "
     "next arm's code (Sonar S131, cppcheck switchCaseFallthrough); a "
     "terminator or a control-construct tail stays silent, a stacked "
     "case label is the idiom, the fallthrough doc-comment is the "
     "declared intent",
     "add the break (or return) the arm is missing, or declare the "
     "intent with the conventional comment -- fall through -- where "
     "the fallthrough is the design"},
    {"OC040",
     "a plain assignment nested inside a call's argument subtree",
     "the assignment's result is consumed by the call and the value a "
     "reader sees at the call site is not the variable's value after "
     "it (MISRA C 2012 Rule 13.4, Sonar S1121)",
     "assign first, then call -- one statement per effect; the python "
     "kwarg/walrus shapes are the documented absence, the ruby pack "
     "disables the rule (the recorded idiom boundary)"},
    {"OC041",
     "a function name whose character shape contradicts the grammar's "
     "declared convention (Sonar S100's surface)",
     "a codebase that mixes naming shapes pays in every navigation and "
     "review; the convention is the ecosystem norm as a table fact and "
     "the idioms ride the accepted set (the go exported symbol, the "
     "constructor, the React component)",
     "rename to the convention, or set OC041.function_shape to the "
     "named convention the codebase actually holds (any turns the "
     "check off); a name that is not a pure identifier is the "
     "language's own spelling and stays out"},
};

/* The card for the rule id, or NULL when the id is not in the registry. */
const oc_rulecard *oc_rulecard_lookup(const char *id) {
    for (size_t i = 0; i < sizeof(CARDS) / sizeof(CARDS[0]); i++) {
        if (strcmp(CARDS[i].id, id) == 0)
            return &CARDS[i];
    }
    return NULL;
}

/* The full card table in registry order (OC_PASS_COUNT entries); n
 * receives the count. */
const oc_rulecard *oc_rulecard_all(size_t *n) {
    *n = sizeof(CARDS) / sizeof(CARDS[0]);
    return CARDS;
}

/* The card table is locked to the pass registry: a rule that joins the
 * registry without a card (or a card without a rule) is a build error. */
_Static_assert(sizeof(CARDS) / sizeof(CARDS[0]) == OC_PASS_COUNT,
               "rule cards must cover every registered rule");
