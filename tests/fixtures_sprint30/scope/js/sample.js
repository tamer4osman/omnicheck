// SPRINT-30 W4 fixture: one planted fact per scope/file-tier rule.
// Exact counts in test_sprint30.c: OC033=1, OC034=1, OC035=1, OC036=1.
import { helper } from "./sample30lib.js";
import { helper } from "./sample30lib.js"; // OC035: the duplicate import

function sample30c(x) {
  let outer = x;
  if (x > 0) {
    let outer = x + 1; // OC034: shadows the outer declaration
    console.log(outer);
  }
  let unusedVar = x + 1; // OC033: never mentioned again
  const s1 = "the duplicate long literal here"; // OC036
  const s2 = "the duplicate long literal here"; // OC036
  const s3 = "the duplicate long literal here"; // OC036: the third copy
  console.log(outer, helper, s1, s2, s3);
  return outer + x;
}
