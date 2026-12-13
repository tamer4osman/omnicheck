// SPRINT-30 W2 fixture: one planted fact per comparison-tier rule,
// plus the boundary negatives. Exact counts in test_sprint30.c:
// OC025=1, OC026=1, OC027=1, OC028=1, OC029=1.
function sample30(x, d) {
  let t = x ? true : false; // OC026: both branches boolean literals
  let u = x ? 1 : 0;        // negative: mixed non-boolean branches
  if (x || x) {             // OC025: logical identical operands
    t = t + 1;
  }
  if (1) {                  // OC027: the bare literal condition
    u = u + 1;
  }
  if (x === true) {         // OC028: the boolean literal comparison
    t = t + 2;
  }
  if (d == 0.5) {           // OC029: the float equality
    t = t + 3;
  }
  return t + u;
}
