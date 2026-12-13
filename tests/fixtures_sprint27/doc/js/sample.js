// The W5 doc corpus (javascript): the OC020/OC021 positive and
// boundary-negative shapes, pinned by test_sprint27's counts. Every
// exported function is module surface, so OC021's count is exactly the
// number of undocumented exports: one.

/** Adds two values.
 *
 * @param a the first addend
 * @param b the second addend */
export function docParamOk(a, b) {
  return a + b;
}

/** Sets the mode.
 *
 * @param ghost the old mode name (renamed away) */
export function docParamStale(mode) {
  return mode; // OC020: 'ghost' is not declared
}

/** Reads the width. */
export function docMissingOk(x) {
  return x;
}

export function docMissing(x) {
  return x; // OC021: exported, no doc above
}

// docPrivate is a helper, not an export: never OC021 (OC005's domain).
function docPrivate(x) {
  return x;
}

export const docUsesPrivate = (x) => docPrivate(x);
