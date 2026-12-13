// The W2 shape corpus (JavaScript): the OC014-OC017 shapes, positive
// and boundary-negative, pinned by test_sprint27.

function posUnreach(a) {
  if (a > 0) {
    return 1;
    a = 2; // OC014
  }
  return a;
}

function posSelf(x) {
  let y = x;
  y = y; // OC015
  return x !== x; // neg
}

function posDup(a) {
  if (a === 1) return 10;
  else if (a === 2) return 20;
  else if (a === 1) return 30; // OC016
  return 0;
}

function posCase(a) {
  switch (a) {
    case 1:
      return 1;
    case 1: // OC016
      return 2;
    default:
      return 0;
  }
}

function posParen(a) {
  if (a = 5) return 1; // OC017
  if ((a = 5)) return 2; // neg
  return a;
}
