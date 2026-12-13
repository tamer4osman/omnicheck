/* SPRINT-31 W3 fixture: one planted fact per structure rule, plus the
 * boundary negatives the cards pin. Exact counts live in test_sprint31.c:
 * OC039=1, OC040=1. */
struct node {
    int value;
};

static int forty(int x) {
    return x;
}

static int call_arg(int x) {
    return forty(x = 1); /* OC040: the assignment inside the argument */
}

int fall_case(int cmd) {
    int r = 0;
    switch (cmd) {
    case 1:
        r = 1; /* OC039: the plain tail -- control reaches case 2 */
    case 2:
        r = 2;
        break; /* the proven exit: silent */
    case 3:
        r = 3;
        /* fall through */ /* the declared intent: silent */
    case 4:
        r = 4;
        break;
    case 5: /* the stacked-case idiom: silent */
    case 6:
        r = 6;
        break;
    case 7:
        if (cmd > 0) /* the control-construct tail: the conservative silence */
            r = 7;
        break;
    default:
        r = 0;
        break;
    }
    return r;
}
