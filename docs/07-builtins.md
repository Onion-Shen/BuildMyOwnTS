# 07 · 异常展开、全局对象与内置库

M7 把运行时从「出错就停」升级为带 `try/catch/finally` 的异常模型，并加入全局对象、原型上的内置方法与迭代协议。本章说明三者的实现与边界。

## 1. 异常模型

### 1.1 运行时处理器栈

VM 不把 `catch` 编译成「跳转表」，而是维护一个处理器栈：

```cpp
struct HandlerEntry {
  std::size_t frameIndex;     // 处理器所属帧
  std::size_t stackDepth;     // 进入 try 时的值栈深度
  std::uint32_t handlerIndex; // 指向 FunctionProto::handlers
};

struct HandlerInfo {
  std::uint32_t catchTarget;   // kNoHandlerTarget 表示没有 catch
  std::uint32_t finallyTarget; // kNoHandlerTarget 表示没有 finally
};
```

`ENTER_TRY h` 在运行时压入一个 `HandlerEntry`；`LEAVE_TRY` / `POP_HANDLERS n` 负责在离开 try 时弹出。抛出时 `throwValue` 从栈顶向下找第一个有效条目：

1. 弹出 `frames_` 中高于 `frameIndex` 的帧，并把值栈截回 `stackDepth`；
2. 若该条目有 `catchTarget`，把异常值压栈并让 `frame.pc = catchTarget`；否则跳到 `finallyTarget`；
3. 整个处理器栈耗尽仍未命中，则清空帧/栈/处理器，`RunStatus::Failed`，`error = "Uncaught " + describeException(value)`。

先命中的处理器一定会被弹出，因此 `finally` 里再次抛错不会复入同一个处理器（异常向外传播）。

### 1.2 finally 的编译策略

真正的 JS 完成语义要求 `finally` 在**每个出口**都运行：正常走完、`return`、`break`、`continue`、以及异常穿透。实现选择「内联 finalizer 副本」：

- 编译器为 finalizer 保存一份独立的 `TryContext`；
- 正常完成：`try` 体末尾直接编译 finalizer 副本；
- `return` / `break` / `continue`：`emitExitPreamble` 先 `POP_HANDLERS` 到该 try 的深度，再编译 finalizer 副本，然后才发 `RETURN` / 跳转；
- 异常穿透：`finallyTarget` 指向「保存异常 → 编译 finalizer 副本 → 重新 `THROW`」的重抛块；
- 编译器用 `finalizerGuard` 标志防止同一次退出在嵌套 try 中重复执行同一份 finalizer。

`catch + finally` 需要两个处理器：A 覆盖 `try` 体（`catchTarget` = catch 入口，`finallyTarget` = finally 入口），B 覆盖 catch 体（`finallyTarget` = finally 入口），这样 catch 内抛错也会经过 finally。catch 正常完成后先 `LEAVE_TRY` 再进入 finalizer。

`finally` 中的 `return` 会覆盖此前的完成值（`try { return 1; } finally { return 2; }` 返回 2），这与内联顺序一致：后编译的 `RETURN` 先执行。

### 1.3 运行时错误

内置与 VM 自身都通过 `throwError(name, message)` 抛出 `Error` 实例：

| 场景 | 错误 |
| --- | --- |
| 读取 TDZ 槽位 | `ReferenceError: cannot access 'x' before initialization` |
| 读取未定义的全局 | `ReferenceError: x is not defined` |
| 调用非函数、`new` 非构造器、读取 `null`/`undefined` 属性 | `TypeError` |
| 数组长度越界、调用栈超限、`repeat` 负数 | `RangeError` |

`Error` 家族共享 `Error.prototype`，`TypeError`/`RangeError`/`ReferenceError`/`SyntaxError` 再各自派生，因此 `error instanceof Error` 与 `error instanceof TypeError` 可以同时成立；`String(error)` 与 `error.toString()` 都得到 `Name: message`。`name` 放在各原型上，`message` 由构造器写入实例；`String(error)` 与 `bmts` 的未捕获输出都使用 `name: message`。`JSON.parse` 的语法错误以 `SyntaxError` 抛出。

## 2. 全局对象与运行期 TDZ

- 未声明的标识符不再报编译诊断，而是编译为 `LOAD_GLOBAL` / `STORE_GLOBAL`，名字以常量索引编码；赋值直接在全局对象上创建属性。
- `typeof x` 编译为带 soft 标志的 `LOAD_GLOBAL`：名字缺失时得到 `undefined`，再由 `TYPEOF` 产出 `"undefined"`；TDZ 与普通读取一样抛 `ReferenceError`。
- `let`/`const` 槽位进入帧时填 `Value::uninitialized()`，`LOAD_LOCAL`/`LOAD_UPVALUE` 检测到哨兵就抛 `ReferenceError`，把 TDZ 从编译期近似改为精确的运行期行为（详见 [04-scopes.md](04-scopes.md)）。
- 全局属性 `undefined`/`NaN`/`Infinity` 不可写、不可枚举、不可配置；其余内置属性不可枚举，`Object.keys(globalThis)` 不会看到它们。目前没有 `globalThis` 这个名字。

## 3. 内置对象

### 3.1 全局函数与值

| 名字 | 说明 |
| --- | --- |
| `undefined` / `NaN` / `Infinity` | 只读原语值 |
| `parseInt(string, radix?)` / `parseFloat(string)` | 前缀解析，失败返回 `NaN` |
| `isNaN(value)` / `isFinite(value)` | 先 `ToNumber` 再判断 |
| `require(name)` | 取用宿主注册的原生模块；见 [09-modules.md](09-modules.md) |
| `Object` / `Array` / `String` / `Number` / `Boolean` | 转换与构造 |
| `Error` / `TypeError` / `RangeError` / `ReferenceError` / `SyntaxError` | 错误构造器 |
| `Math` | 由第一方 `stdlib.math` 插件安装：常量 `PI`/`E` 与 `floor`、`ceil`、`round`、`trunc`、`abs`、`sqrt`、`pow`、`max`、`min`、`sign`、`log`、`exp`、`hypot`、`random`；宿主须注册静态插件，见 [09-modules.md](09-modules.md) |
| `JSON` | `parse`（不支持 reviver）、`stringify`（不支持函数/数组 replacer，支持数字或字符串缩进） |
| `console` | `log`、`error`（当前都写到 stdout，`log` 用空格连接参数；对象先经 `toString`） |
| `Symbol` | 仅含 `iterator`，见下 |

`Number(x)`、`String(x)`、`Boolean(x)` 都是普通转换函数：`new Number(1)` 也返回原始值 1（不建包装对象），因此 `typeof` 结果是 `"number"` 而不是 `"object"`。这是教学实现的简化，包装对象留待后续章节。

### 3.2 构造函数与静态方法

- `Object.keys(obj)`、`Object.values(obj)`、`Object.entries(obj)`、`Object.assign(target, ...sources)`、`Object.create(proto)`、`Object.getPrototypeOf(obj)`、`Object.is(a, b)`；
- `Array.isArray(value)`、`Array.from(iterable)`；`new Array(n)` 创建长度为 `n` 的空洞数组，`Array(a, b)` 等价于 `[a, b]`；
- `Number.isInteger` / `Number.isFinite` / `Number.isNaN`，以及 `MAX_SAFE_INTEGER`、`MIN_SAFE_INTEGER`、`EPSILON`；
- 每个构造函数与它的原型互相 `constructor`/`prototype` 链接，`prototype` 属性不可枚举、不可写、不可配置。

### 3.3 原型方法

| 原型 | 方法 |
| --- | --- |
| `Object.prototype` | `hasOwnProperty`、`toString` |
| `Function.prototype` | `call`、`apply`；每个函数闭包另有不可枚举的 `length` |
| `Array.prototype` | `push`、`pop`、`join`、`slice`、`indexOf`、`includes`、`forEach`、`map`、`filter`、`some`、`every`、`find`、`findIndex`、`reduce`、`reduceRight`、`sort`、`reverse`、`fill`、`flat`、`concat`、`toString`、`@@iterator` |
| `String.prototype` | `charAt`、`charCodeAt`、`codePointAt`、`at`、`slice`、`substring`、`indexOf`、`lastIndexOf`、`includes`、`startsWith`、`endsWith`、`toUpperCase`、`toLowerCase`、`trim`、`trimStart`、`trimEnd`、`split`、`concat`、`repeat`、`replace`、`replaceAll`、`padStart`、`padEnd`、`@@iterator` |
| `Number.prototype` | `toString`、`toFixed`、`valueOf` |
| `Boolean.prototype` | `toString`、`valueOf` |
| `Error.prototype` | `toString`（`name` + `": "` + `message`，空段省略） |

`slice`/`indexOf` 等接受负数索引或位置参数的行为按 JS 常用语义实现；`toUpperCase`/`toLowerCase` 只处理 ASCII。原生函数通过 `GcNativeFunction` 记录，`typeof` 为 `"function"`，可以存进变量、作为回调传入 `map`/`forEach`，也可以被 `new` 调用（返回对象时替换默认实例）。

原生函数调用用户回调（`map`、`forEach`、`Array.from`、迭代器）时走 `Vm::callValue`：它建立调用帧、运行到返回，并用「调用方 pc 是否被改写」区分「正常返回」与「异常在调用方被捕获」，不依赖额外的抛出序列号。

## 4. 迭代协议

属性键目前只有字符串，因此 `Symbol.iterator` 被近似为字符串 `"@@" + "iterator"`（`@@iterator`），`Symbol.iterator` 的值就是这个字符串。对象只要拥有该键的方法即可被迭代：

```ts
const iterable = {};
iterable[Symbol.iterator] = function () {
  let index = 0;
  return {
    next() {
      index += 1;
      return { done: index > 3, value: index };
    }
  };
};
```

`iterateToArray` 是唯一实现：

1. 读取 `source["@@iterator"]`，不是函数则抛 `TypeError: value is not iterable`；
2. 以 `source` 为 `this` 调用它，得到迭代器对象；
3. 反复读取 `iterator.next`（每次重新读取，允许替换）、调用、检查 `done`，把 `value` 依次收集。

`for...of`、数组字面量展开、函数调用展开、`Array.from` 都复用它。数组与字符串的内置迭代器是带 `target`/`index`/`next` 的普通对象；字符串迭代器按**码点**推进，代理对（如 emoji）会作为一个值产出，因此 `"a😀b"` 迭代三次。

## 5. 测试与观察

- `tests/test_vm.cpp`：`try_catch_basic`、`finally_runs_on_every_exit`（return/break/continue/嵌套顺序）、`finally_preserves_and_replaces_completion`（重抛、覆盖、未捕获输出）、`typeof_tdz_still_throws`、内置函数/字符串/数组/对象/错误/`call`/`apply`、`array_callbacks_receive_values`（`map`/`forEach` 及回调抛错）、`custom_iterables_via_symbol_iterator`、`es6_builtin_methods`、`json_roundtrip_and_errors`、`stress_gc_keeps_builtin_results_alive`。
- `tests/test_bytecode.cpp`：`ENTER_TRY`/`LOAD_GLOBAL` 等新指令反汇编、`(lexical)` 槽位标记、编译诊断的调整。
- CLI：`cli.disasm_exceptions` / `cli.run_exceptions`、`cli.disasm_builtins` / `cli.run_builtins`；`tests/fixtures/exceptions.ts`、`tests/fixtures/builtins.ts`。

## 6. 限制

- 符号是字符串近似，没有真正的 `symbol` 类型；`Symbol()` 不可调用。
- 没有包装对象（`new Number`、`new String` 返回原始值）、没有 getter/setter、没有属性描述符语法。
- 数组仍缺少 `splice`/`findLast` 等；字符串缺少 `match`/`search`/`localeCompare` 等；`Date`、`RegExp`、`Promise`、`Map`/`Set` 尚未提供。
- `JSON.parse` 不支持 reviver；`JSON.stringify` 不支持函数/数组 replacer（对它们显式抛 `TypeError`），对象/数组循环引用与超过 256 层的嵌套同样抛 `TypeError`。
- `finally` 通过内联副本实现，字节码体积随嵌套 try 增长；`debugger;` 已由 M11 编译为 `DEBUG_BREAK`，`eval` 与 `with` 不在计划内。
- 生成器（`function*`）与 `yield` 未实现，异步语义留待后续里程碑。
