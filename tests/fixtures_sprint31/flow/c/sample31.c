/* SPRINT-31 W2 fixture: one planted fact per proven-state rule,
 * plus the boundary negatives the cards pin. Exact counts live in
 * test_sprint31.c: OC037=1, OC038=1. */
struct node {
    int value;
    struct node *next;
};

static int use(int v) {
    return v;
}

static void sink(struct node *p) {
    (void)p;
}

int sample37(struct node *list) {
    struct node *p = NULL; /* OC037: the null write (the ISO C spelling) */
    int v = p->value;      /* OC037 fires: the deref of the null-proven local */
    int dead = v + 1;
    dead = v + 2; /* OC038 fires: the initializer was never read */
    use(dead);
    int q = 1;
    q = q + 1; /* negative: the compound read keeps the first store alive */
    use(q);
    struct node *safe = list;
    sink(safe);
    int r = safe->value; /* negative: a real write, nothing proven */
    return v + r + use(dead);
}
