/* SPRINT-30 W4 fixture: one planted fact per scope/file-tier rule.
 * Exact counts in test_sprint30.c: OC033=1, OC034=0 (the c/cpp pack
 * disables it -- the reused loop-index idiom boundary), OC035=0 (the
 * X-macro re-include boundary), OC036=1. */
#include <stdio.h>

int sample30c(int x) {
    int outer = x;            /* the outer declaration */
    if (x > 0) {
        int outer2 = outer;   /* negative: a distinct name */
        printf("%d\n", outer2);
    }
    if (x > 1) {
        int outer = x + 1;    /* OC034: shadows the outer declaration */
        printf("%d\n", outer);
    }
    int unused_var = x + 1;   /* OC033: never mentioned again */
    (void)"the duplicate long literal here";
    (void)"the duplicate long literal here";
    (void)"the duplicate long literal here"; /* OC036: the third copy */
    printf("%d\n", outer);
    return outer + x;
}
