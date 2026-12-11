# 03 · 字节码、编译器与最小 VM

本章实现 M3：把 M2 的 AST 编译成栈式字节码，用一个最小解释器执行**表达式子集**，并提供反汇编器、调试信息表与指令钩子。M3 的 `Program` 只允许表达式语句；M4 已在此格式上加入局部槽位与控制流（见 [04-scopes.md](04-scopes.md)），本章保留 M3 的边界作为演进记录。

## 1. 管线中的位置

```
Token[] ──Parser──▶ Program(AST) ──Compiler──▶ BytecodeModule ──VM──▶ Value
                                        │
                                        └──▶ FunctionProto.debug（行表）
```

- 编译器只做「AST → 指令」的机械翻译，不求优化。
- VM 是纯栈机：求值结果只放在值栈上，指令不需要寄存器分配。
- 字符串常量在编译期分配进 `GcHeap`，因此 **heap 必须比 `BytecodeModule` 活得久**；CLI 里先声明 heap，再声明编译结果。

## 2. 字节码格式

`src/bytecode/bytecode.h`：

```cpp
enum class OpCode : std::uint8_t { PushUndefined, ..., Return };

struct Instruction {
  OpCode op;
  std::uint32_t operand;  // 常量下标或跳转目标（绝对指令下标）
};
```

- **固定宽度**：每条指令一项，`pc` 就是指令下标；`operand` 统一 32 位，跳转直接存绝对目标，反汇编器无需解码变长格式。
- **常量池**：`FunctionProto::constants` 里存 `Value`（数字、字符串）；字符串指向 GC 堆。
- **模块**：`BytecodeModule { functions, mainFunction }`。M3 只有 `main` 一个函数，但结构已按多函数组织，M5 加入调用时无需改动格式。

指令与栈效果（`[a, b]` 表示栈顶在右）：

| 指令 | 栈效果 | 说明 |
| --- | --- | --- |
| `PUSH_UNDEFINED` / `PUSH_NULL` / `PUSH_TRUE` / `PUSH_FALSE` | `[] → [v]` | 字面量 |
| `PUSH_CONST k` | `[] → [const[k]]` | 常量池取值 |
| `POP` / `DUP` | `[a] → []` / `[a] → [a,a]` | 栈操作 |
| `LOAD_LOCAL s` / `STORE_LOCAL s` | `[] → [v]` / `[v] → []` | 帧槽位读写（M4）；捕获槽位自动解引用 cell |
| `LOAD_UPVALUE i` / `STORE_UPVALUE i` | `[] → [v]` / `[v] → []` | 闭包 upvalue 读写（M5） |
| `MAKE_CLOSURE f` | `[] → [closure]` | 按原型描述符捕获 cell（M5） |
| `CALL argc` | `[callee, args…] → [result]` | 建立新帧执行闭包（M5） |
| `CALL_METHOD argc` | `[receiver, callee, args…] → [result]` | 方法调用：receiver 写入 `this`（M6） |
| `NEW argc` | `[callee, args…] → [result]` | 创建实例并执行构造器（M6） |
| `CALL_ARGS` / `CALL_METHOD_ARGS` | `[callee, argv]` / `[receiver, callee, argv] → [result]` | 实参数组展开后调用（M10） |
| `NEW_ARGS` / `SUPER_CALL_ARGS` | `[callee, argv] / [receiver, callee, argv] → [result]` | 展开构造与 `super(...arr)`（M10） |
| `SUPER_CALL argc` | `[receiver, callee, args…] → [result]` | `super(...)`，允许类构造器（M10） |
| `LOAD_SUPER` / `SET_HOME` / `INHERIT_HOME` | `[] → [proto]` / `[closure, home] → [closure]` / `[closure] → [closure]` | home object 与父原型（M10） |
| `SET_PROTOTYPE` | `[object, proto] → [object]` | 设置原型链（M10） |
| `OBJECT_ASSIGN` | `[target, source] → [target]` | 对象展开复制自有可枚举属性（M10） |
| `NEW_ARRAY` / `NEW_OBJECT` | `[] → [obj]` | 对象/数组字面量起点（M6） |
| `ARRAY_APPEND` / `ARRAY_ELIDE` / `ARRAY_APPEND_ALL` | `[array, value?] → [array]` | 追加值/空洞/展开（M6） |
| `GET_PROPERTY` / `SET_PROPERTY` / `DELETE_PROPERTY` | `[obj,key] → [v]` 等 | 成员读写与删除，走原型链（M6） |
| `IN` / `INSTANCE_OF` | `[a,b] → [bool]` | 原型链相关运算（M6） |
| `OWN_KEYS` / `ITERATE` | `[obj] → [array]` | for-in 键 / for-of 值（M6）；`ITERATE` 走 `@@iterator` 协议（M7） |
| `DUP2` | `[a,b] → [a,b,a,b]` | 成员复合赋值（M6） |
| `LOAD_GLOBAL k` / `STORE_GLOBAL k` | `[] → [v]` / `[v] → []` | 全局对象读写（M7）；操作数高位置 1 表示 `typeof` 的 soft 读取 |
| `ENTER_TRY h` / `LEAVE_TRY` / `POP_HANDLERS n` | 无 / 无 / 无 | 压入/弹出运行时处理器（M7） |
| `THROW` | `[v] → []` | 以 `v` 为异常开始展开（M7） |
| `ADD` … `POWER` | `[a,b] → [v]` | 算术；`ADD` 可能是字符串拼接 |
| `BIT_AND` / `BIT_OR` / `BIT_XOR` / `SHIFT_*` | `[a,b] → [v]` | 先做 ToInt32/ToUint32，移位量 `& 31` |
| `NEGATE` / `UNARY_PLUS` / `LOGICAL_NOT` / `BIT_NOT` / `TYPEOF` | `[a] → [v]` | 一元运算 |
| `LESS` / `GREATER` / `LESS_EQUAL` / `GREATER_EQUAL` | `[a,b] → [bool]` | 关系比较，NaN 一律 false |
| `EQUAL` / `NOT_EQUAL` / `STRICT_*` | `[a,b] → [bool]` | `==` 与 `===` |
| `JUMP t` | 无 | `pc = t` |
| `JUMP_IF_FALSE t` / `JUMP_IF_TRUE t` | `[cond] → []` | 弹出条件后跳转 |
| `RETURN` | `[v] → 结束帧` | 丢弃本帧槽位；结果交回调用者，main 帧则结束运行 |

## 3. 编译器

`src/bytecode/compiler.cpp`，入口：

```cpp
CompileResult compileProgram(const Program&, const SourceFile&, GcHeap&);
CompileResult compileExpression(const Expr&, const SourceFile&, GcHeap&);
```

后者把单个表达式包成「求值后立即 `RETURN`」的 main，供 `bmts eval`、调试器 REPL 使用。

### 3.1 表达式翻译

- **字面量**：数字/字符串进常量池；布尔与 null 有专用指令。
- **二元/一元**：后序发射，操作符最后执行。
- **逻辑短路**（`a && b` / `a || b`）需要保留左值，因此：

  ```text
  compile(a)
  DUP
  JUMP_IF_FALSE end   ; && （|| 用 JUMP_IF_TRUE）
  POP
  compile(b)
  end:
  ```

  无论走哪条路径，栈上都只剩一个值，且语义是 JS 的「返回操作数」而不是强制转布尔。
- **条件表达式**：`test → JUMP_IF_FALSE else → then → JUMP end → else`，两个跳转在发射后回填。
- **逗号表达式**：除最后一个外，每个子表达式后补 `POP`。
- **模板字符串**：编译为左结合 `ADD` 链。`ADD` 见字符串就做拼接，因此 `` `hi ${1 + 1}!` `` 直接得到 `"hi 2!"`；末尾空 quasi 会多一次无副作用的拼接，保持实现简单。
- **括号**：透明编译，不影响求值（AST 保留 `Paren` 只为打印）。

### 3.2 显式拒绝

编译器对尚未落地的语法给出定位准确的诊断，而不是生成错误指令：

| 输入 | 诊断 |
| --- | --- |
| 标识符 `x` | M3 报「不支持」；M4 起解析为局部槽位，未声明时解析为 `LOAD_GLOBAL`（M7） |
| 赋值/自增 | M3 报「不支持」；M4 起编译为 `LOAD_LOCAL`/`STORE_LOCAL`（见 04） |
| 调用/成员/数组/对象/class/函数 | `<Kind> expressions are not supported by the M3 expression compiler` |
| `in` / `instanceof` / `delete` | 专用「operator is not supported yet」 |
| 非表达式语句（`let`/`if`/…） | `<Kind> statements are not supported by the M3 expression compiler` |

错误路径仍会压入 `undefined` 占位，保证同一文件里的后续诊断不被栈失衡干扰；带诊断的模块不会被 CLI 执行。

## 4. VM

`src/vm/vm.h` / `vm.cpp`：

```cpp
Vm vm(heap);
RunResult result = vm.run(*module);   // Completed / Paused
```

- **值栈**：`std::vector<Value>`；帧记录 `{ function, pc, stackBase, closure }`。M5 起 `CALL` 会建立新帧，钩子与调试器通过 `frameCount/frameAt` 观察整个调用链。
- **运行循环**：取指 → 可选钩子 → 执行。`RETURN` 弹出返回值、丢弃本帧槽位区，并把结果压回调用者；main 帧结束后清空值栈并把结果放进 `lastResult_`（它也是 GC 根）。
- **运行时错误**：M3 的算术不会抛错（除零得到 Infinity/NaN）；M5 的调用非函数与调用栈溢出以 `RunStatus::Failed` + `RunResult.error` 返回；M7 起错误统一走异常展开：`THROW`/运行时错误查找处理器栈，命中 `catch` 或 `finally` 就恢复帧与值栈并跳转，未命中则清空状态并生成 `Uncaught <Error>`。

### 4.1 类型转换

`src/runtime/conversions.cpp` 实现 ECMAScript 抽象操作的最小子集：

| 操作 | 规则（M3） |
| --- | --- |
| `ToBoolean` | undefined/null/±0/NaN/空串为 false，其余 true |
| `ToNumber` | null→0，undefined→NaN，布尔→0/1；字符串支持空串、十进制（含指数）、`0x/0b/0o`、`±Infinity`，其余 NaN |
| `ToString` | 字面量文本；数字走 `numberToString` |
| `typeof` | `null` → `"object"`；字符串/数字/布尔/undefined 各自名字；闭包 → `"function"` |
| `==` | 同类型走 `===`；null 与 undefined 相等；数字/字符串/布尔按转换比较 |
| `<` / `<=` | 两侧都是字符串时按 UTF-16 码元字典序，否则转数字；NaN 使结果为 false |
| 位运算 | `ToInt32`/`ToUint32` 后运算，`-1 >>> 0` 得到 4294967295 |

`numberToString` 按 JS 规则输出：最短往返十进制；指数 `>= 21` 或 `<= -7` 用科学计数法（指数无前导零），否则展开成普通小数。因此：

```text
0.1 + 0.2        → 0.30000000000000004
1e21             → 1e+21
1e-7             → 1e-7
0.000001         → 0.000001
```

> 顺带修掉了 Lexer 的手写小数累加：`0.000001` 与 `1e-6` 现在解析为同一个 double。十进制转换交给 `strtod` 做正确舍入。

## 5. 调试信息与指令钩子

### 5.1 行表

编译器发射指令时记录源码位置：

```cpp
struct DebugLineEntry {
  std::uint32_t codeOffset;  // 指令下标
  std::uint32_t line;        // 1 基
  std::uint32_t column;      // 0 基（与 DAP 一致）
};
```

- **按变化压缩**：只有位置与上一条不同的指令才记录，等价于 Lua 的 lineinfo。
- `DebugInfo::lineFor(pc)`：二分查找不大于 pc 的最近条目（单步、栈帧展示用）。
- `DebugInfo::resolveOffset(line)`：返回该行第一条可执行指令（断点用；行不存在时为空）。
- 每个 `FunctionProto` 持有自己的行表；M11 的适配器只需把 JS 行列换成 TS 行列，VM 不感知 source map。

### 5.2 钩子

```cpp
class DebugHook {
 public:
  virtual bool onInstruction(const Vm& vm, std::uint32_t pc) = 0;
};
```

- 每条指令执行**前**调用；返回 `true` 表示在 pc 执行前暂停，`run` 返回 `RunStatus::Paused`。
- 暂停时 `vm.frameAt(i)` 给出函数、pc 与栈基址，可从 `function->debug.lineFor(pc)` 取源码位置；`vm.resume()` 继续。
- 未挂钩子时 `hook_ == nullptr`，执行路径只多一次空指针判断；Debug/Release 语义完全一致。
- M3 已用单元测试验证「逐指令观察」与「暂停 → 恢复 → 正确结果」；断点集合、单步状态机与 CLI 调试器按设计文档在 M7/M11 落地。

## 6. GC 交互

- VM 继承 `GcRoot`，在构造函数里向堆注册自己；`trace` 访问值栈、各帧的闭包指针、`lastResult_` 与当前模块的常量池。闭包再跟踪自己的 cell，cell 跟踪其中的值。这样暂停/执行期间字符串常量、中间结果与闭包捕获都是可达的。
- 字符串常量在编译期分配、由模块持有；模块指针在 `run` 期间挂到 VM 上，保证常量被根扫描覆盖。
- M8 起 VM 在指令边界按分配阈值自动回收（压力模式可逐指令回收）；原生函数回调 JS 时用 shelter 暂停回收，避免误杀 C++ 局部值。机制见 [08-gc.md](08-gc.md)。

## 7. 反汇编器

`bmts disasm` 输出稳定的文本格式（`tests/fixtures/expressions.ts`）：

```text
func main (arity 0, code 20, constants 9)
  constants:
    0000: 1
    0001: 2
    0002: 3
    0003: "prefix-"
    ...
  code:
    0000  PUSH_CONST          0000 ; 1
    0001  PUSH_CONST          0001 ; 2
    0002  PUSH_CONST          0002 ; 3
    0003  MULTIPLY
    0004  ADD
    0005  POP
    ...
    0019  RETURN
```

- 指令下标 4 位补零；带操作数的指令对齐到 20 列，常量与跳转目标放在注释里（`; 40`、`; -> 0006`）。
- 格式被 `tests/test_bytecode.cpp` 用 golden 文本锁定；改格式必须同步测试与本文档。

## 8. CLI

```bash
./build/debug/src/bmts disasm tests/fixtures/expressions.ts  # 反汇编
./build/debug/src/bmts run tests/fixtures/expressions.ts     # 执行（表达式语句）
./build/debug/src/bmts eval "0.1 + 0.2"                      # 求值并打印
./build/debug/src/bmts eval "`hi ${1 + 1}!`"                 # hi 2!
```

- `eval` 用 `parseSingleExpression` 解析，编译成「求值后 RETURN」的模块；结果用 `ToString` 打印（字符串不带引号）。
- `run` 执行文件中的表达式语句，丢弃语句值，成功时无输出。
- 编译错误沿用诊断渲染（带行列与脱字符）。

## 9. 测试清单

- `tests/test_bytecode.cpp`
  - 算术表达式完整反汇编 golden（常量池、指令顺序、`POP`/`RETURN`）；
  - 条件表达式跳转目标 golden；
  - 行表：`entries()` 数量、`lineFor` 前后位置、跨行位置、`resolveOffset` 命中与未命中；
  - 语句与表达式拒绝诊断。
- `tests/test_vm.cpp`
  - 优先级/右结合、除零与 `-0`、`numberToString` 边界（`1e21`、`1e-7`、`0.000001`）；
  - 字符串拼接与模板、字符串/数字比较、宽松/严格相等、NaN 语义；
  - 逻辑短路返回值、三元、逗号、一元与 `typeof`、位运算（`-1 >>> 0`）；
  - 不支持的代码给出编译诊断；
  - 调试钩子：逐指令 pc 序列、暂停于 pc、`frameAt`/行表、`resume` 后结果正确；
  - GC：结果字符串在 `collect()` 后仍存活（`lastResult_` 是根）。
- `tests/test_gc.cpp`：访问者式根（`GcRoot`）的存活与释放。
- CLI：`cli.disasm`、`cli.run`、`cli.eval`、`cli.eval_error`。

## 10. 限制与后续章节

M3 本身只覆盖表达式：变量/作用域/控制流在 **M4（已完成）** 接入，见 [04-scopes.md](04-scopes.md)；函数调用与闭包在 **M5（已完成）** 接入，见 [05-closures.md](05-closures.md)；对象模型、原型链与 class 在 **M6（已完成）** 接入，见 [06-objects.md](06-objects.md)；异常、内置对象与迭代协议在 **M7（已完成）** 接入，见 [07-builtins.md](07-builtins.md)；GC 正式版在 **M8（已完成）** 接入，见 [08-gc.md](08-gc.md)；`RegExp`（M10）仍按路线图推进。

M4 的实际交付：

- 局部变量槽位与 `LOAD_LOCAL`/`STORE_LOCAL`（槽位区位于帧值栈底部，`FunctionProto.slotNames` 同时服务反汇编与调试器）；
- 块作用域、`var` 提升、const 与重复声明检查（TDZ 在 M7 改为运行期槽位状态）；
- 条件/循环/`break`/`continue`/标签/`switch` 的跳转回填；
- `bmts run` 可执行真实脚本，反汇编显示 `slots:` 表。

M5 的实际交付：

- 函数原型与独立槽位表（参数、`this`、具名函数表达式自身名字）；
- `MAKE_CLOSURE`/`CALL`/`LOAD_UPVALUE`/`STORE_UPVALUE`，以及栈帧链上的多帧 `RETURN`；
- 被捕获槽位升级为 `GcCell`，闭包按描述符逐层捕获，GC 跟踪 cell 与闭包；
- 反汇编显示 `slots:` 的 `(captured)` 标记、`upvalues:` 表和 `CALL` 的 `argc`。

M6 的实际交付：

- `GcRecord`/`GcArray` 对象模型，成员访问、方法调用、`new`/`instanceof`/`in`；
- 对象/数组字面量、展开元素、rest 参数；
- `for-in`/`for-of` 的序列槽位降级，`continue` 跳到下标自增；
- class 构造器/原型/实例方法/静态方法/默认构造器与类表达式；
- 反汇编可观察 `NEW`、`CALL_METHOD`、`SET_PROPERTY`、`ITERATE` 等指令。
