/* The W2 shape corpus (C): every OC014-OC017 shape, positive and
 * boundary-negative, pinned by test_sprint27. */

int pos_unreach(int a) {
    if (a > 0) {
        return 1;
        a = 2; /* OC014: follows a terminator in the same block */
    }
    goto done;
done: /* neg: the goto target makes the tail reachable again */
    a = 3;
    return a;
}

int pos_self(int x) {
    int y = x;
    y = y; /* OC015 */
    return x != x ? 0 : 1; /* neg: the NaN idiom is the boundary */
}

int pos_dup(int a) {
    if (a == 1)
        return 10;
    else if (a == 2)
        return 20;
    else if (a == 1) /* OC016: repeats the first condition */
        return 30;
    return 0;
}

int neg_seq(int a) {
    /* neg: sequential ifs (no else) are two chains, never one */
    if (a == 1)
        return 1;
    if (a == 1)
        return 2;
    return 0;
}

int pos_case(int a) {
    switch (a) {
    case 1:
        return 1;
    case 1: /* OC016: duplicate case literal */
        return 2;
    default:
        return 0;
    }
}

int pos_paren(int a) {
    if (a = 5) /* OC017 */
        return 1;
    if ((a = 5)) /* neg: the parenthesized intent never fires */
        return 2;
    return 0;
}
