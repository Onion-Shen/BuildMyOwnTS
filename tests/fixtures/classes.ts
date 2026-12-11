// M6：class 声明、构造器、方法、静态方法与 instanceof。
class Point {
  constructor(x, y) {
    this.x = x;
    this.y = y;
  }

  sum() {
    return this.x + this.y;
  }

  static origin() {
    return 0;
  }
}

class Empty {}

const point = new Point(2, 3);
const empty = new Empty();

const total = point.sum() + Point.origin();
const isPoint = point instanceof Point;
const isEmpty = empty instanceof Empty;
const isMissing = "z" in point;

const Named = class Counter {
  constructor() {
    this.value = 1;
  }

  next() {
    this.value += 1;
    return this.value;
  }
};

const counter = new Named();
counter.next();
