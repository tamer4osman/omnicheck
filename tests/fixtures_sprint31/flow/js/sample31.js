// SPRINT-31 W2 fixture: one planted fact per proven-state rule, plus
// the boundary negatives. Exact counts live in test_sprint31.c:
// OC037=1, OC038=1.
function sample37(node) {
  let p = null; // OC037: the null write
  let v = p.value; // OC037 fires: the member deref of the null-proven local
  let dead = v + 1;
  dead = v + 2; // OC038 fires: the initializer was never read
  use(dead);
  let q = node.tag; // negative: a real write
  use(q);
  let opt = p?.deep; // negative: the optional chain is null-safe by design
  return v + use(dead) + (opt ? 1 : 0);
}
