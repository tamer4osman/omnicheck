/* The W4 commented-out-code corpus (C): code blocks fire, prose and
 * punctuation-bearing prose never do. */

/*
int stale_helper(int a) {
    return a + 1;
}
*/

// int counter = 42;

int live(int a) {
    /* prose: the helper adds one to the input value */
    return a + 1;
}

void live2(void) {
    /* pass options; must outlive the call */ /* neg: prose with punctuation */
}
