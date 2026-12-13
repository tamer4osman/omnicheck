// The W3 insecure-API corpus (JavaScript).

const crypto = require('crypto');

function badEval(code) {
  eval(code); // OC018
  return code;
}

function badHash(input) {
  const h = crypto.createHash('md5'); // OC018
  return h.update(input);
}

function badTls() {
  const o = { rejectUnauthorized: false }; // OC018
  return o;
}

function good(input) {
  myeval(input);                        // neg: identifier boundary
  return crypto.createHash('sha256');   // neg: strong digest
}
