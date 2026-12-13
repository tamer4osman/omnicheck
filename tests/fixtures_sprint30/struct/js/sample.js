// SPRINT-30 W3 fixture: one planted fact per structure-tier rule.
// Exact counts in test_sprint30.c: OC030=1, OC031=1, OC032=1.
function sample30b(x) {
  let r = 0;
  // OC030: the empty then body
  if (x === 1) {
  }
  // OC031: the identical branches
  if (x === 2) {
    r = r + 1;
  } else {
    r = r + 1;
  }
  // OC032: no default arm
  switch (x) {
    case 1:
      r = r + 2;
      break;
    case 2:
      r = r + 3;
      break;
  }
  // negative: the default arm answers (the switch_default kind)
  switch (x) {
    case 1:
      r = r + 4;
      break;
    default:
      r = r + 5;
      break;
  }
  return r;
}
