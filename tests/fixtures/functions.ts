// M5：函数声明、调用帧、闭包/upvalue 与 this。
function makeCounter(start) {
  let count = start;
  return function () {
    count += 1;
    return count;
  };
}

const counter = makeCounter(1);
counter();
counter();

function factorial(n) {
  if (n <= 1) {
    return 1;
  }
  return n * factorial(n - 1);
}

const total = factorial(5);
const lexicalThis = () => this;
