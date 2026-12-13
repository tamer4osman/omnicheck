#!/usr/bin/env python3
"""Verify every syn_tables.h entry against the vendored grammar facts.

The per-grammar node-kind tables of the shape passes (SPRINT-27
OC014-OC024) are the discipline's contract surface: every kind string
in src/passes/syn_tables.h must name a real NAMED node type in the
pinned grammar's node-types.json, and every cond_field must be a real
field of the grammar's if-kind. This script is the proof the contract
holds -- run it whenever syn_tables.h changes (the W2 commit message
records the first run; the script itself lands with W5 so the proof
travels with the tree it verifies).

Usage: python3 scripts/verify_syn_tables.py   (exit 1 on any violation)
"""
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TABLE = os.path.join(ROOT, "src", "passes", "syn_tables.h")

# grammar name -> the vendored node-types.json (the pin is third_party;
# scripts/vendor.sh restores them after a clean checkout).
NODE_TYPES = {
    "c": "third_party/tree-sitter-c/src/node-types.json",
    "cpp": "third_party/tree-sitter-cpp/src/node-types.json",
    "python": "third_party/tree-sitter-python/src/node-types.json",
    "javascript": "third_party/tree-sitter-javascript/src/node-types.json",
    "typescript": "third_party/tree-sitter-typescript/typescript/src/node-types.json",
    "tsx": "third_party/tree-sitter-typescript/tsx/src/node-types.json",
    "go": "third_party/tree-sitter-go/src/node-types.json",
    "java": "third_party/tree-sitter-java/src/node-types.json",
    "php": "third_party/tree-sitter-php/php/src/node-types.json",
    "c-sharp": "third_party/tree-sitter-c-sharp/src/node-types.json",
    "rust": "third_party/tree-sitter-rust/src/node-types.json",
    "ruby": "third_party/tree-sitter-ruby/src/node-types.json",
    "kotlin": "third_party/tree-sitter-kotlin/src/node-types.json",
    "swift": "third_party/tree-sitter-swift/src/node-types.json",
    "scala": "third_party/tree-sitter-scala/src/node-types.json",
}

LIST_FIELDS = [
    "blocks", "terms", "labels", "assigns", "eqs", "ifs", "elifs",
    "cases", "cond_scan", "funcs", "decorators", "nests", "breaks",
    "logicals", "binops", "bools", "literals", "floats",
    "ternaries", "bodied", "bodies", "switches",
    "decls", "idents", "importkinds", "strings",
    "members", "nulls", "loops", "arms",
    "fallarms", "trycatch", "calls", "arglists", "fncshapes",
]
# The identifier-spelling columns: TEXT facts (ISO C 7.19's NULL and
# nullptr), never grammar kinds -- parsed for presence, not kind-checked.
TEXT_FIELDS = ["nullnames"]
SCALAR_FIELDS = ["cond_field", "paramlist"]


def parse_table():
    """Return [(grammar, {field: [kinds] or str})], row macros expanded."""
    src = open(TABLE, encoding="utf-8").read()
    # The shared-shape macros: capture each body, then expand the rows.
    # SYN_JS_ROW(GRAMMAR) and SYN_C_ROW(GRAMMAR, T5, T6) substitute the
    # parameters into the body textually (the same substitution the C
    # preprocessor performs).
    macros = []
    for m in re.finditer(r"#define\s+(SYN_\w+)\(([^)]*)\)(.*?)(?=\n\n|\Z)", src, re.S):
        params = [p.strip() for p in m.group(2).split(",")]
        macros.append((m.group(1), params, m.group(3)))
    rows = []
    # Explicit rows: {.grammar = "x", ...}, possibly with /* notes */.
    for m in re.finditer(r"\{\s*\.grammar\s*=\s*\"([^\"]+)\"", src):
        start = m.start()
        # The row ends at the closing brace on the same brace depth.
        depth = 0
        end = None
        for i in range(start, len(src)):
            if src[i] == "{":
                depth += 1
            elif src[i] == "}":
                depth -= 1
                if depth == 0:
                    end = i
                    break
        if end is None:
            sys.exit("verify: unterminated row for " + m.group(1))
        rows.append((m.group(1), src[start:end + 1]))
    # Macro rows: SYN_JS_ROW("grammar") / SYN_C_ROW("grammar", "a", "b").
    # The #define lines themselves are definitions, not instances.
    def_starts = [m.start() for m in re.finditer(r"#define\s+SYN_\w+", src)]
    for m in re.finditer(r"(SYN_\w+)\(([^)]*)\)", src):
        name = m.group(1)
        line_start = src.rfind("\n", 0, m.start()) + 1
        if any(m.start() >= d and m.start() < d + len("#define ") + len(name) + 16
               for d in def_starts):
            continue
        if name.startswith("SYN_") and name in [x[0] for x in macros]:
            args = [a.strip().strip('"') for a in m.group(2).split(",")]
            body = next(b for n, p, b in macros if n == name)
            params = next(p for n, p, b in macros if n == name)
            text = body
            for pname, aval in zip(params, args):
                # NULL substitutes bare (the C-side slot is empty); real
                # kind names get the quotes their grammar needs.
                text = text.replace(pname, f'"{aval}"' if aval != "NULL" else "NULL")
            gmatch = re.search(r'\.grammar\s*=\s*"([^"]+)"', text)
            if gmatch:
                rows.append((gmatch.group(1), text))
    parsed = []
    for grammar, text in rows:
        fields = {}
        for f in LIST_FIELDS:
            mm = re.search(r"\." + f + r"\s*=\s*\{([^}]*)\}", text, re.S)
            if not mm:
                continue
            vals = [v.strip() for v in mm.group(1).split(",")]
            kinds = []
            for v in vals:
                if not v or v == "NULL":
                    continue
                km = re.match(r'"([^"]+)"', v)
                if km:
                    kinds.append(km.group(1))
            fields[f] = kinds
        for f in SCALAR_FIELDS:
            mm = re.search(r"\." + f + r'\s*=\s*(?:NULL|"([^"]*)")', text)
            fields[f] = mm.group(1) if mm and mm.group(1) else None
        for f in TEXT_FIELDS:
            mm = re.search(r"\." + f + r"\s*=\s*\{([^}]*)\}", text, re.S)
            vals = []
            if mm:
                for v in mm.group(1).split(","):
                    km = re.match(r'\s*"([^"]+)"', v)
                    if km:
                        vals.append(km.group(1))
            fields[f] = vals
        parsed.append((grammar, fields))
    return parsed


def named_kinds(grammar):
    rel = NODE_TYPES.get(grammar)
    if not rel:
        sys.exit("verify: no node-types path for grammar " + grammar)
    path = os.path.join(ROOT, rel)
    if not os.path.exists(path):
        sys.exit("verify: vendored grammar missing " + rel +
                 " (run scripts/vendor.sh)")
    entries = json.load(open(path, encoding="utf-8"))
    return {e["type"] for e in entries if e.get("named")}, entries


def main():
    rows = parse_table()
    problems = []
    seen = set()
    checked = 0
    for grammar, fields in rows:
        seen.add(grammar)
        kinds, entries = named_kinds(grammar)
        # The W6 contract: every grammar row carries the nesting
        # ladder, the logical-operator set and the definition kinds
        # (empty SETS are the documented absence -- but ABSENT FIELDS
        # are a lost edit, the failure mode the W6 gate caught when a
        # rollback silently dropped rows).
        for req in ("nests", "logicals", "funcs"):
            if req not in fields or not fields.get(req):
                problems.append(f"{grammar}: required field .{req} missing or empty (lost row edit?)")
        # Field-declaring kinds, for the cond_field check.
        fields_of = {}
        for e in entries:
            fs = e.get("fields") or {}
            fields_of.setdefault(e["type"], set()).update(fs.keys())
        for f, ks in fields.items():
            if ks is None:
                continue
            if f == "fncshapes":
                SHAPES = {"snake", "camel", "pascal", "upper", "lower"}
                for k in ks:
                    if k not in SHAPES:
                        problems.append(f"{grammar}: .fncshapes shape not in the classifier vocabulary: {k}")
                    checked += 1
                continue
            if f in TEXT_FIELDS:
                # the spelling facts: presence checked, never kinds
                checked += len(ks)
                continue
            if f == "cond_field":
                # A FIELD name (not a node kind): must be a field of
                # every if-kind of the row.
                if not fields.get("ifs"):
                    problems.append(f"{grammar}: cond_field set but no if kinds")
                for ik in fields.get("ifs", []):
                    flds = fields_of.get(ik, set())
                    if ks not in flds:
                        problems.append(
                            f"{grammar}: cond_field '{ks}' not a field of {ik}")
                    checked += 1
                continue
            if isinstance(ks, str):
                if ks not in kinds:
                    problems.append(f"{grammar}: .{f} kind not in node-types: {ks}")
                checked += 1
                continue
            for k in ks:
                if k not in kinds:
                    problems.append(f"{grammar}: .{f} kind not in node-types: {k}")
                checked += 1
    expected = set(NODE_TYPES)
    missing_rows = expected - seen
    if missing_rows:
        problems.append("rows missing for grammars: " + ", ".join(sorted(missing_rows)))
    if problems:
        print("\n".join("FAIL " + p for p in problems))
        sys.exit(1)
    print(f"verify_syn_tables: {len(rows)} grammars, {checked} entries checked, all match node-types.json")


if __name__ == "__main__":
    main()
