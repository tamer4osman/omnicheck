// The W6 size corpus (javascript): the same shapes as the C corpus,
// pinned by test_sprint27's counts.

// Four nested levels: the boundary, still inside the maximum.
function deepOk(a) {
  if (a) {
    if (a) {
      if (a) {
        if (a) {
          return 1;
        }
      }
    }
  }
  return 0;
}

// Five nested levels: OC022 fires on the fifth.
function deepBad(a) {
  if (a) {
    if (a) {
      if (a) {
        if (a) {
          if (a) {
            return 1;
          }
        }
      }
    }
  }
  return 0;
}

// Five parameters: the boundary, still inside the maximum.
function longParamsOk(a, b, c, d, e) {
  return a + b + c + d + e;
}

// Six parameters: OC023 fires.
function longParamsBad(a, b, c, d, e, f) {
  return a + b + c + d + e + f;
}

// 7 ifs + 7 conjunctions = base 1 + 14 = 15: exactly at the threshold
// Score 15: exactly at the threshold, OC024 stays quiet.
function logicOk(a, b) {
  if (a && b) { a = 1; }
  if (a && b) { a = 2; }
  if (a && b) { a = 3; }
  if (a && b) { a = 4; }
  if (a && b) { a = 5; }
  if (a && b) { a = 6; }
  if (a && b) { a = 7; }
  return a;
}

// 8 ifs + 8 conjunctions = base 1 + 16 = 17: over the threshold
// Score 17: OC024 fires.
function logicBad(a, b) {
  if (a && b) { a = 11; }
  if (a && b) { a = 12; }
  if (a && b) { a = 13; }
  if (a && b) { a = 14; }
  if (a && b) { a = 15; }
  if (a && b) { a = 16; }
  if (a && b) { a = 17; }
  if (a && b) { a = 18; }
  return a;
}
