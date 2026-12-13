/* SPRINT-30 W3 fixture: one planted fact per structure-tier rule.
 * The explaining comments sit OUTSIDE the container spans (a comment
 * inside a container is the declared-empty boundary -- the rule's own
 * gate). Exact counts live in test_sprint30.c:
 * OC030=1, OC031=1, OC032=1 (the empty else with the declared-
 * empty comment is the negative -- the boundary is the rule's gate). */
int sample30b(int x, int y) {
    int r = 0;
    /* OC030: the empty then body */
    if (x == 1) {
    }
    /* OC031: the identical branches */
    if (x == 2) {
        r = r + 1;
    } else {
        r = r + 1;
    }
    /* negative: the declared-empty comment keeps the body silent */
    if (x == 3) {
        r = r + 2;
    } else {
        /* deliberately empty: the caller pre-checks */
    }
    /* negative: the else-if chain is OC016's fact */
    if (y > 0) {
        r = r + 3;
    } else if (y < 0) {
        r = r + 4;
    }
    /* OC032: no default arm */
    switch (x) {
    case 1:
        r = r + 5;
        break;
    case 2:
        r = r + 6;
        break;
    }
    /* negative: the default arm answers */
    switch (y) {
    case 1:
        r = r + 7;
        break;
    default:
        r = r + 8;
        break;
    }
    return r;
}
