# 05 · 函数、调用帧与闭包

M5 让解释器真正“能调用”：函数声明/表达式/箭头函数、参数绑定、多帧调用、返回值、闭包捕获与 `this`。核心变化只有两点：

1. 槽位不再只属于 main，每个函数原型有自己的槽位表；
2. 被内层函数引用的槽位升级为堆上的 **cell**，闭包持有指向 cell 的 upvalue 列表。

本章沿用 M4 的编译期名字解析：仍然没有运行时环境对象，也没有按名字哈希查找。

## 1. 总体模型

```
FunctionProto                  GcClosure
┌────────────────────┐         ┌──────────────────┐
│ code / constants   │◀────────│ function         │
│ slotNames          │         │ upvalues: cell*  │
│ capturedSlots      │         └────────┬─────────┘
│ upvalues: 描述符    │                  │
└────────────────────┘         ┌────────▼─────────┐
                               │ GcCell { Value } │
                               └──────────────────┘
```

- **函数原型**（`FunctionProto`）在编译期确定：指令、常量、槽位名、捕获描述、调试行表。
- **闭包**（`GcClosure`）是运行时对象：指向原型的指针 + 捕获到的 cell 列表。`MAKE_CLOSURE` 创建它。
- **cell**（`GcCell`）是一个只有一个 `Value` 的 GC 对象。被捕获的槽位在帧里存放的是 `GcCell*` 而不是值本身。

为什么需要 cell：普通槽位随帧消失，而闭包可能比创建它的调用活得更久。把变量“装箱”后，栈帧只持有箱子的指针，帧销毁不影响箱子；多个闭包捕获同一变量时也共享同一个箱子，因此一个闭包写入、另一个闭包能读到。

## 2. 字节码扩展

`src/bytecode/bytecode.h` 在 `STORE_LOCAL` 之后插入四条指令：

| 指令 | 操作数 | 栈效果 | 说明 |
| --- | --- | --- | --- |
| `LOAD_UPVALUE i` | upvalue 下标 | `[] → [v]` | 读取当前闭包第 i 个 cell |
| `STORE_UPVALUE i` | upvalue 下标 | `[v] → []` | 弹出并写入 cell |
| `MAKE_CLOSURE f` | 模块内函数下标 | `[] → [closure]` | 按原型的 upvalue 描述符捕获 cell |
| `CALL argc` | 实参个数 | `[callee, arg0…] → [result]` | 调用闭包，结果由 `RETURN` 压回 |

`FunctionProto` 新增：

```cpp
struct UpvalueDescriptor {
  std::u16string name;      // 仅用于反汇编与调试
  bool fromParentLocal;     // true：捕获父函数的局部槽位
  std::uint32_t index;      // 槽位号或父闭包的 upvalue 下标
};

std::vector<std::uint32_t> parameterSlots;  // 参数 → 槽位
std::optional<std::uint32_t> thisSlot;      // 用到 this 时才分配
std::optional<std::uint32_t> selfSlot;      // 具名函数表达式的自身名字
std::vector<bool> capturedSlots;            // 该槽位运行时是否存 cell
std::vector<UpvalueDescriptor> upvalues;
```

`slotNames[i]` 为空表示编译器临时槽位；`capturedSlots[i]` 与槽位一一对应，反汇编在名字后标 `(captured)`。

## 3. 编译期：函数与 upvalue 解析

### 3.1 每个函数一份编译状态

编译器不再只有一组全局作用域，而是维护 `FunctionState` 栈：

```cpp
struct FunctionState {
  std::uint32_t protoIndex;
  bool isFunction;
  bool isArrow;
  std::vector<Scope> scopes;
  std::vector<ControlContext> controls;
};
```

`currentFunction_` 指向正在编译的函数。槽位分配、作用域查找、`break`/`continue` 上下文都作用于当前状态，因此内层函数不会污染外层。

编译一个函数表达式时：

1. 向模块追加 `FunctionProto`；
2. 压入新的 `FunctionState`，建立函数作用域；
3. 为参数分配槽位并写入 `parameterSlots`，参数之间后写覆盖先写（重复参数合法）；
4. `hoistVars` 扫描函数体（参数之后分配 `var` 槽位）；
5. 预声明函数体顶层的 `let`/`const` 与函数声明，并发射提升的函数闭包；
6. 编译语句，末尾补 `PUSH_UNDEFINED; RETURN`；
7. 恢复父状态，在父函数里发射 `MAKE_CLOSURE protoIndex`。

箭头函数走同一条路径，只是名字为 `<arrow>` 且不创建自己的 `this`。表达式体 `x => e` 编译为求值后直接 `RETURN`。

### 3.2 自由变量：沿函数链向上解析

读取名字时先查当前函数的绑定；找不到就调用 `ensureUpvalue`：

```text
ensureUpvalue(F, name):
  若 F 已有同名 upvalue → 复用它
  若 F 是 main → 解析为全局对象访问（`LOAD_GLOBAL`，M7）
  P = F 的父函数
  若 name 是 P 的局部绑定：
    标记该槽位 captured，在 P 上分配 cell
    F 添加描述符 { name, fromParentLocal=true, index=槽位号 }
  否则：
    outer = ensureUpvalue(P, name)
    若成功，F 添加描述符 { name, fromParentLocal=false, index=outer }
```

关键点是**转发**。三层嵌套时，最内层不能直接引用最外层的栈帧：

```ts
function outer() {
  let x = 1;
  return function middle() {
    return function inner() { return x; };
  };
}
```

`inner` 捕获 `middle` 的一个 upvalue，`middle` 再捕获 `outer` 的局部槽位 `x`。每层只认识自己的父级，运行时 `MAKE_CLOSURE` 逐层把 cell 指针接起来。中间层的描述符 `fromParentLocal=false`，直接从父闭包的 upvalue 表取 cell。

同一个函数里多次引用同一自由变量只产生一个 upvalue：`ensureUpvalue` 先按名字查重。

### 3.3 函数声明的提升

函数声明在程序体、块和函数体入口处被提升：

1. 先为所有函数名分配槽位（`declareFunctionName`）；
2. 再按源码顺序编译每个函数并 `MAKE_CLOSURE` + `STORE_LOCAL`。

因此下面的调用合法，且两个函数可以相互递归：

```ts
let result = isEven(10);
function isEven(n) { return n === 0 ? true : isOdd(n - 1); }
function isOdd(n) { return n === 0 ? false : isEven(n - 1); }
```

函数声明在函数体内引用自身时，`bindSelf=false`：名字解析到外层块里的那个槽位（通常已被捕获成 cell），而不是再建一个只读的自身槽位。这样不会与函数体顶层的 `let f` 冲突。

具名函数表达式相反，使用 `selfSlot`：调用时 VM 把闭包对象本身写入该槽位，函数内部可以 `fact(n - 1)`。表达式形式没有外层同名绑定，所以不会冲突。

### 3.4 参数与函数体的冲突检查

参数属于函数作用域。函数体顶层块带 `conflictsWithFunctionScope` 标记，因此：

```ts
function f(a) { let a; }   // error: identifier 'a' has already been declared
function f(a) { var a; }   // 合法：var 与参数同名
```

单语句位置不允许声明：

```ts
if (true) function f() {}  // error: declarations are not allowed here
if (true) let x = 1;       // error: lexical declaration is not allowed here
```

## 4. 运行时：调用约定与帧

### 4.1 栈布局

调用前，调用者把 callee 与实参依次压栈：

```
[callee, arg0, arg1]   ← 栈顶在右
```

`CALL 2` 依次弹出两个实参和 callee，然后 `enterFrame`：

```text
stackBase ─┬─ slot0 … slotN-1   ← 新帧槽位区，初始化为 undefined
           ├─ 操作数 …
           └─ 栈顶
```

- `stackBase` 是弹完 callee/实参后的栈顶，新帧不会覆盖调用者的操作数。
- 槽位区 `resize` 出来，全部先写 `undefined`。被捕获的槽位改成 `GcCell(undefined)`。
- `this`、自身名字、参数都通过 `writeSlot` 写入，因此即使它们被内层闭包捕获，也会正确落到 cell。
- 参数个数不足时缺省为 `undefined`，多余实参丢弃；`arity` 只影响绑定数量。

### 4.2 返回

`RETURN v`：

1. 弹出返回值 `v`；
2. 弹出当前帧；
3. `stack_.resize(finished.stackBase)` 丢弃本帧槽位与操作数；
4. 非 main 帧把 `v` 压回调用者栈顶；main 帧则结束运行并写入 `lastResult_`。

这解释了反汇编里的调用序列：

```text
LOAD_LOCAL   counter
CALL         0          ; 结果留在栈上
POP                     ; 表达式语句丢弃结果
```

### 4.3 调用错误

`CALL` 在运行时做两项检查：

| 情况 | 结果 |
| --- | --- |
| callee 不是可调用对象 | `TypeError: value is not a function` |
| 帧数达到 10000 | `RangeError: maximum call stack size exceeded` |

M7 起这两类错误走正常异常展开：在 `try/catch` 内可以被捕获，未捕获时 `throwValue` 清空帧和值栈、返回 `RunStatus::Failed`，CLI 打印 `Uncaught <name>: <message>` 后退出。

## 5. `this`

M5 的调用只有普通调用形式 `f(...)`，还没有方法调用，因此：

- **普通函数**：`this` 是函数自己的局部槽位，调用时由 VM 写入接收者；M5 固定写入 `undefined`。只有函数体内（或内层箭头里）引用 `this` 时才分配槽位，`main` 也一样。
- **箭头函数**：没有自己的 `this`，编译 `this` 时沿函数链找最近的非箭头函数，通过 upvalue 读取。`'this' is not available here` 是编译器兜底诊断；由于 main 总是非箭头函数，正常路径不会触发。

```ts
function outer() {
  return (() => this)();
}
```

反汇编中 `outer` 会出现 `this` 槽位并被标记 `(captured)`，箭头函数出现名为 `this` 的 upvalue。M6 加入成员调用后，`obj.method()` 会把 `obj` 作为接收者传入，这一层不需要改编译模型。

`typeof this` 在顶层和普通函数里都是 `"undefined"`；`typeof` 对闭包返回 `"function"`（VM 对 `GcClosure` 做了特判，`runtime` 层不认识字节码对象）。

## 6. 反汇编示例

`bmts disasm tests/fixtures/functions.ts` 的片段：

```text
func main (arity 0, code 22, constants 2)
  slots:
    0003: makeCounter
    0004: factorial (captured)
    0005: this (captured)
  code:
    0000  MAKE_CLOSURE        0001 ; func makeCounter (0001)
    0001  STORE_LOCAL         0003 ; makeCounter
    ...
    0014  LOAD_LOCAL          0004 ; factorial
    0015  PUSH_CONST          0001 ; 5
    0016  CALL                0001 ; argc 1
    0017  STORE_LOCAL         0001 ; total

func makeCounter (arity 1, code 6, constants 0)
  slots:
    0000: start
    0001: count (captured)
  code:
    0000  LOAD_LOCAL          0000 ; start
    0001  STORE_LOCAL         0001 ; count
    0002  MAKE_CLOSURE        0002 ; func <anonymous> (0002)
    0003  RETURN

func <anonymous> (arity 0, code 10, constants 1)
  upvalues:
    0000: count ; local 0001
  code:
    0000  LOAD_UPVALUE        0000 ; count
    0001  PUSH_CONST          0000 ; 1
    0002  ADD
    0003  DUP
    0004  STORE_UPVALUE       0000 ; count
    ...
```

`factorial` 的 upvalue 指向 main 的槽位 4，因为函数声明本身也是 main 的局部绑定；这就是递归能够工作的原因。

## 7. 错误与当前限制

M5 明确拒绝、M6 已补齐：

| 输入 | 状态 |
| --- | --- |
| `function f(...rest) {}` | M6 支持：剩余实参收进数组 |
| `new Foo()` | M6 支持：`NEW` 创建实例并执行构造器 |
| `a.b = 1;` | M6 支持：成员赋值、复合赋值、自增/删除 |
| `obj.m()` | M6 支持：`CALL_METHOD` 写入接收者 |

M5 仍然拒绝：

| 输入 | 诊断 |
| --- | --- |
| `function f(a = 1) {}` | `default parameter values are not supported yet` |
| `f(...args)`（调用处展开） | `spread arguments are not supported yet` |
| 单语句位置的函数/类声明 | `declarations are not allowed here; wrap them in a block` |

有意保留的语义缺口：

- **没有 `arguments` 对象**，函数只能按名字使用参数。
- **方法调用与接收者**已在 M6 接入：`obj.m()` 通过 `CALL_METHOD` 把 `obj` 写入 `this`；箭头函数仍保持词法 `this`（见 [06-objects.md](06-objects.md)）。
- **TDZ 已改为运行期检查**（M7）：跨函数读取尚未初始化的 `let` 现在会抛 `ReferenceError`，因为词法槽位在帧进入时填「未初始化」哨兵；见 [04-scopes.md](04-scopes.md)。
- **const 通过闭包写入不会被拒绝**：编译期只检查当前函数里的直接赋值；`const` 被捕获后，内层 `x = 2` 目前能改写 cell。
- **`for (let i ...)` 没有每轮独立环境**：闭包共享同一个 `i` cell，这是 M5 的已知偏差；M6 的 `for-of`/`for-in` 也沿用同一简化，循环绑定完善留待后续里程碑。
- **具名函数表达式的自身名字可写**：规范中是只读绑定；M5 用普通槽位实现，赋值不会被拒绝。
- **没有调用栈信息**：运行时错误只保留消息；异常不携带 JS 栈帧，M11 的调试器再映射回源码位置。
- **没有尾调用、没有内联缓存**：递归深度上限固定为 10000 帧。
- **free variable 按 `parentFunction` 解析**：编译器显式记录父函数下标，不能假设函数表中相邻下标就是父子关系；同级函数先后编译会占用后续函数下标。

## 8. 测试

- `tests/test_vm.cpp`
  - 参数绑定：正常、缺参、多参、函数表达式；
  - 函数声明提升、递归、互递归；
  - 闭包：计数器、共享 cell、捕获参数、块内捕获、具名函数表达式递归；
  - `this`：顶层、普通调用、箭头、嵌套箭头、返回箭头；
  - 块级函数声明的作用域；
  - 运行时错误：调用非函数、无限递归；
  - GC：在调用期间 `collect()`，闭包与 cell 仍存活。
- `tests/test_bytecode.cpp`
  - `MAKE_CLOSURE`/`CALL argc`/upvalue 表/捕获槽位标记；
  - 函数提升后的反汇编顺序；
  - 作用域、跳转与 M5 延后特性的诊断。
- CLI：`cli.disasm_functions`、`cli.run_functions`、`cli.eval_closure`、`cli.eval_call_error`。

## 9. 下一章

M6 已接入对象模型（见 [06-objects.md](06-objects.md)）：

- 对象/数组字面量、成员读写、方法调用与 `this` 的接收者绑定；
- `class` 声明与表达式、原型链、`new`/`instanceof`/`in`；
- 与此配套的 `for-in`/`for-of` 与 rest 参数；
- 闭包捕获模型保持不变：成员对象只是新的 `Value` 类型，upvalue 仍然指向 cell。

M7 已接入异常、内置对象与迭代协议（见 [07-builtins.md](07-builtins.md)）：调用错误、TDZ 与全局缺失现在都以可捕获的 `Error` 实例呈现。

仍待后续里程碑：

- 对象访问器、class 继承与 `super()`；
- 自动 GC 已在 **M8（已完成）** 接入（安全点 + 灰色栈），见 [08-gc.md](08-gc.md)。
