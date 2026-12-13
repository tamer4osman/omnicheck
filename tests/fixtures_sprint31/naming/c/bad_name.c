/* SPRINT-32 W2 fixture: OC041=1 -- the PascalCase definition violates
 * the c family's snake convention; the snake/lower names stay silent. */
int BadName(int x) { /* OC041 fires: the pascal shape under the snake convention */
    return x;
}

static int ok_name(int x) { /* silent: the snake shape */
    return x;
}

int main(void) {
    return ok_name(BadName(1));
}
