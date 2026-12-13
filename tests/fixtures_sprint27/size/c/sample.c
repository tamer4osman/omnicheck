/* The W6 size corpus (C): the OC022/OC023/OC024 positive and
 * boundary-negative shapes, pinned by test_sprint27's counts. The
 * boundaries are exact: depth 4 opens level 4 (quiet) and level 5
 * fires; 5 parameters are quiet and 6 fire; the cognitive score 15 is
 * quiet and 16 fires. */

/* Four nested levels: the boundary, still inside the maximum. */
int deep_ok(int a) {
    if (a) {
        if (a) {
            if (a) {
                if (a) {
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* Five nested levels: OC022 fires on the fifth. */
int deep_bad(int a) {
    if (a) {
        if (a) {
            if (a) {
                if (a) {
                    if (a) {
                        return 1;
                    }
                }
            }
        }
    }
    return 0;
}

/* Five parameters: the boundary, still inside the maximum. */
int long_params_ok(int a, int b, int c, int d, int e) { return a + b + c + d + e; }

/* Six parameters: OC023 fires. */
int long_params_bad(int a, int b, int c, int d, int e, int f) { return a + b + c + d + e + f; }

/* 7 ifs + 7 conjunctions = base 1 + 14 = 15: exactly at the threshold */
/* Score 15: exactly at the threshold, OC024 stays quiet. */
int logic_ok(int a, int b) {
    if (a && b) { a = 1; }
    if (a && b) { a = 2; }
    if (a && b) { a = 3; }
    if (a && b) { a = 4; }
    if (a && b) { a = 5; }
    if (a && b) { a = 6; }
    if (a && b) { a = 7; }
    return a;
}

/* 8 ifs + 8 conjunctions = base 1 + 16 = 17: over the threshold */
/* Score 17: OC024 fires. */
int logic_bad(int a, int b) {
    if (a && b) { a = 11; }
    if (a && b) { a = 12; }
    if (a && b) { a = 13; }
    if (a && b) { a = 14; }
    if (a && b) { a = 15; }
    if (a && b) { a = 16; }
    if (a && b) { a = 17; }
    if (a && b) { a = 18; }
    return a;
}
