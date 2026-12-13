#!/usr/bin/env python3
"""SPRINT-28 U5: the deterministic churn snapshot generator.

Reads the git history at the CURRENT HEAD (a pinned commit) and emits
an omnicheck.churn/v0 document: one {"path", "commits"} row per file
ever touched, sorted by path. The snapshot is the artifact -- the
engine never runs git itself (a pinned input, never a live heuristic).
Regenerating at a different HEAD is expected to change the file; the
head sha is recorded so consumers can pin.

Usage: python3 scripts/gen_churn.py [--repo ROOT] [--out FILE]
"""
import argparse
import json
import os
import subprocess
import sys


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--repo", default=".", help="repository root (default: cwd)")
    ap.add_argument("--out", default=None, help="output file (default: stdout)")
    args = ap.parse_args()

    def git(*a: str) -> str:
        return subprocess.run(["git", "-C", args.repo, *a], capture_output=True, text=True,
                              check=True).stdout

    head = git("rev-parse", "HEAD").strip()
    names = git("log", "--name-only", "--pretty=format:").splitlines()
    counts: dict[str, int] = {}
    for n in names:
        n = n.strip()
        if n:
            counts[n] = counts.get(n, 0) + 1
    files = [{"path": p, "commits": counts[p]} for p in sorted(counts)]
    doc = {
        "schema": "omnicheck.churn/v0",
        "head": head,
        "files": files,
    }
    text = json.dumps(doc, indent=1, sort_keys=True) + "\n"
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(text)
        print(f"wrote {len(files)} files -> {args.out}")
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
