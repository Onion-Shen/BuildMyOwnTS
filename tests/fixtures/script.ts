// M4：变量、作用域与控制流。
let total = 0;
for (let i = 1; i <= 5; i++) {
  if (i === 3) {
    continue;
  }
  total += i;
}
