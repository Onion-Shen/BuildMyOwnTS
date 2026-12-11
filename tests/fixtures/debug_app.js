function add(a) {
  let b = a + 1;
  return b;
}
let items = [1, 2, 3];
let total = add(items.length);
debugger;
let summary = items.join("-") + ":" + total;
