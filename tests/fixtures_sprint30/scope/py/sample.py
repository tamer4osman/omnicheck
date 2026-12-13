# SPRINT-30 W4 fixture: one planted fact per scope/file-tier rule.
# Exact counts in test_sprint30.c: OC033=1, OC034=1, OC035=1, OC036=1.
import os
import os  # OC035: the duplicate import


def sample30c(x):
    outer = x
    if x > 0:
        outer = x + 1  # OC034: shadows the outer declaration
        print(outer)
    unused_var = x + 1  # OC033: never mentioned again
    s1 = "the duplicate long literal here"  # OC036
    s2 = "the duplicate long literal here"  # OC036
    s3 = "the duplicate long literal here"  # OC036: the third copy
    print(outer, s1, s2, s3)
    return outer + x
