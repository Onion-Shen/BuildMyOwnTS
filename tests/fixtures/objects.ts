// M6：对象、数组、成员访问、原型链与 for-in/for-of。
const point = { x: 1, y: 2, sum() { return this.x + this.y; } };
point.z = 3;

const values = [1, 2, , 4];
let total = 0;
for (const value of values) {
  if (typeof value !== "undefined") {
    total += value;
  }
}

const data = { a: 1, b: 2 };
for (const key in data) {
  total += data[key];
}

function Shape(x) {
  this.x = x;
}
Shape.prototype.twice = function () {
  return this.x * 2;
};

const shape = new Shape(5);
total += shape.twice() + point.sum();
delete point.z;

const spread = [...values, 5];
const hasZ = "z" in point;
