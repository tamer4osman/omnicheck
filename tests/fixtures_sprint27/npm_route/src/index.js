// The npm routing-pin corpus: left-pad is imported (used), rng.js is
// declared but never imported (OC012), and the pinned left-pad row
// matches the vendored OSV snapshot (OC009; the rng.js range stays
// invisible to the exact-pin filter).
const leftPad = require('left-pad');

module.exports = (s) => leftPad(String(s), 8, '0');
