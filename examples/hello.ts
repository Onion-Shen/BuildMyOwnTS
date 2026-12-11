// 目标示例：M1 起可解析，M6 起可运行。
class Greeter {
  constructor(name) {
    this.name = name;
  }

  greet() {
    return `你好, ${this.name}!`;
  }
}

const greeter = new Greeter("TypeScript");
console.log(greeter.greet());
