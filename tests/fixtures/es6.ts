class Animal {
  constructor(name) { this.name = name; }
  speak() { return this.name + " speaks"; }
}

class Dog extends Animal {
  speak() { return super.speak() + " woof"; }
}

const dog = new Dog("Rex");
console.log(dog.speak());

function total(a, b = 2, ...rest) {
  let sum = a + b;
  for (const value of rest) {
    sum += value;
  }
  return sum;
}
console.log(total(1), total(1, 3), total(1, 3, ...[4, 5]));

const merged = { ...{ a: 1 }, b: 2 };
console.log(JSON.stringify(merged));

console.log([3, 1, 2].sort((x, y) => x - y).join(","));
console.log("5".padStart(3, "0"));
console.log(JSON.stringify(JSON.parse("{\"ok\":true}")));
