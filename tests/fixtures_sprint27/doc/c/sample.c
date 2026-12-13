/* The W5 doc corpus (C): the OC020/OC021 positive and boundary-negative
 * shapes, pinned by test_sprint27's counts. Every non-static function is
 * exported module surface, so OC021's count is exactly the number of
 * undocumented definitions: one. */

/* Adds two values.
 *
 * @param a the first addend
 * @param b the second addend */
int doc_param_ok(int a, int b) { return a + b; }

/* Reads the pixel width.
 *
 * \param width the width in pixels */
int doc_param_doxygen(int width) { return width; }

/* Sets the mode.
 *
 * @param legacy the old mode name (renamed away) */
int doc_param_stale(int mode) { return mode; } /* OC020: 'legacy' is not declared */

/* Reads the width. */
int doc_missing_ok(int x) { return x; }

int doc_missing(int x) { return x; } /* OC021: exported, no doc above */

static int helper_used(int x) { return x; } /* internal linkage: never OC021 */

/* Wraps the helper (the doc sits in the gap above: the OC021 negative). */
int doc_static_user(int x) { return helper_used(x) + x; }
