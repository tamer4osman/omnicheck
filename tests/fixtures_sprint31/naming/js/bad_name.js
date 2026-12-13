// SPRINT-32 W2 fixture: OC041=1 -- the snake shape under the camel
// convention; the React-component pascal idiom rides the accepted set.
function do_something(x) { // OC041 fires: the snake shape
  return x;
}

function okName(x) { // silent: the camel shape
  return x;
}

function App(x) { // silent: the pascal idiom rides the accepted set
  return okName(do_something(x));
}
