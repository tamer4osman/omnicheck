/* SPRINT-30 W2 fixture: one planted fact per comparison-tier rule,
 * plus the boundary negatives the cards pin. Exact counts live in
 * test_sprint30.c: OC025=1, OC026=1, OC027=1, OC028=1, OC029=1. */
int sample30(int x, double d, int flag) {
    int r = x < x;               /* OC025: relational identical operands */
    int u = flag ? true : false; /* OC026: both branches boolean literals */
    int t = flag ? 1 : 0;        /* negative: the 1/0 idiom never fires */
    if (1) {                     /* OC027: the bare literal condition */
        r = r + 1;
    }
    if (flag == true) {          /* OC028: the boolean literal comparison */
        r = r + 2;
    }
    if (d == 1.5) {              /* OC029: the float equality */
        r = r + 3;
    }
    return r + u + t;
}
