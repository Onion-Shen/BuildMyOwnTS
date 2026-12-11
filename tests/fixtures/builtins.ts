// M7：内置对象、原型方法与迭代协议。
const numbers = [3, 1, 2];
const doubled = numbers.map(function (value) {
  return value * 2;
});
doubled.push(0);

const keys = Object.keys({ alpha: 1, beta: 2 });
const text = "  Hello  ".trim().toUpperCase();

const iterable = {};
iterable[Symbol.iterator] = function () {
  let index = 0;
  return {
    next: function () {
      index += 1;
      return { done: index > 3, value: index };
    }
  };
};

let total = 0;
for (const value of iterable) {
  total += value;
}

const spread = [0, ...iterable];

console.log(doubled.join("-"));
console.log(keys.join(","));
console.log(text);
console.log(total + ":" + spread.length);
