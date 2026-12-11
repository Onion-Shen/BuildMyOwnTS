# 04 · 变量、作用域与控制流

M4 让 `bmts run` 能执行真实的脚本：局部变量、块作用域、`if`/循环/`break`/`continue`、标签语句与 `switch`。本章保留 M4 的边界作为演进记录；函数与闭包已在 M5 完成（见 [05-closures.md](05-closures.md)），对象、原型链与 class 已在 M6 完成（见 [06-objects.md](06-objects.md)）。

## 1. 执行模型：槽位区 + 操作数栈

每个帧的值栈分成两段：

```
stackBase ─┬─ 槽位 0
           ├─ 槽位 1
           ├─ …            ← 槽位区：slotNames.size() 个，进入帧时全部 undefined
           ├─ 操作数 …      ← 表达式求值的临时栈
           └─ 栈顶
```

- 局部变量在**编译期**解析成槽位下标，运行时读写下标即可，不需要按名字查环境对象。
- `LOAD_LOCAL slot` 把槽位值压栈；`STORE_LOCAL slot` 弹出栈顶写入槽位。
- 帧返回时 `stack_.resize(stackBase)` 一次性丢弃槽位与操作数（M5 加入调用后仍成立）。

这样做的直接收益：查找是静态的，诊断也发生在编译期；代价是暂时不能有闭包（M5 用 upvalue 补上）。

## 2. 作用域规则

编译器维护一个作用域栈：

| 作用域 | 内容 | 生命周期 |
| --- | --- | --- |
| 函数作用域 | `var` 声明（以及未来的参数） | 整个 main |
| 块作用域 | `let` / `const` | 所在的 `{ ... }` |

- **var 提升**：进入 main 前递归扫描整个函数体（穿过块、分支、循环、switch、try），为每个 `var` 名字分配槽位；读取未赋值的 `var` 得到 `undefined`。
- **块级声明**：进入块时先扫描该块顶层的 `let`/`const` 并分配槽位，因此同一块内的前向引用能解析到槽位（然后按 TDZ 报错，见下）。
- **遮蔽**：内层同名声明覆盖外层；离开块后外层绑定的槽位不受影响。
- **冲突**：同一块内重复的 `let`/`const`、以及 `var` 与任一**当前打开**的作用域中的 `let`/`const` 同名，都报 `identifier 'x' has already been declared`。这正好对应 `{ let x; } var x;` 合法、`{ var x; } let x;` 非法的 JS 规则。

### 2.1 TDZ：运行期检查

槽位在帧进入时统一初始化，但 `let`/`const` 在声明语句执行前读取应当是 ReferenceError。M7 起这一点由运行时完成：

- 每个槽位带 `SlotKind`；`let`/`const` 分配为 `Lexical`，进入帧时填入 `Value::uninitialized()` 哨兵，`var` 仍填 `undefined`；
- `LOAD_LOCAL` / `LOAD_UPVALUE` 读到哨兵就抛 `ReferenceError`，因此 `let y = x; let x = 1;`、`let x = x;`、闭包在初始化前读取外层 `let` 都会在真正执行到那一行时才失败；
- 声明语句执行时写槽（`let x;` 编译为 `PushUndefined; StoreLocal`），哨兵被正常值替换。

这正是 `typeof` 的例外规则：`typeof` 对未声明名字返回 `"undefined"`，但对 TDZ 中的绑定仍然抛 `ReferenceError`；`typeof later` 在 `let later` 之前执行会失败，之后执行则返回正常类型。

编译期只保留「同一作用域重复声明」这类静态错误，不再判断读取是否早于初始化。

### 2.2 未声明的名字

M7 起读取未声明标识符编译为全局对象访问：

```
x;          →  LOAD_GLOBAL "x"       未定义时抛 ReferenceError: x is not defined
x = 1;      →  StoreGlobal "x"        在全局对象上创建属性
typeof x;   →  LOAD_GLOBAL "x" (soft) 缺失时得到 undefined，再由 TYPEOF 产出 "undefined"
```

`SOFT` 标志编码在 `LOAD_GLOBAL` 操作数的高位，只由 `typeof` 生成。全局对象在本章之前没有绑定，因此 M4 的「cannot find name」诊断已移除；`typeof Array`、`typeof Symbol` 等内置名字现在返回 `"function"` 或 `"object"`。

## 3. 表达式：赋值与自增

- **赋值目标**支持标识符（可带括号）与成员表达式；成员赋值/复合赋值/自增由 M6 的 `GET_PROPERTY`/`SET_PROPERTY`/`DUP2` 实现（见 [06-objects.md](06-objects.md)）。右结合由 parser 保证；编译后赋值表达式仍在栈上留一个值：

  ```text
  x = e        →  e; DUP; STORE_LOCAL x
  x += e       →  LOAD x; e; ADD; DUP; STORE_LOCAL x
  ```

- **const 检查**在编译期：`x = 2` 直接报 `cannot assign to 'x' because it is a constant`（JS 是运行时 TypeError）。
- **自增/自减**先做 `ToNumber`，避免 `"1"++` 变成字符串拼接：

  ```text
  ++x  →  LOAD x; UNARY_PLUS; PUSH 1; ADD; DUP; STORE x     // 新值
  x++  →  LOAD x; UNARY_PLUS; DUP; PUSH 1; ADD; STORE x     // 旧值
  ```

- 复合赋值先读目标再求右值，保持 JS 的求值顺序；`+=` 复用 `ADD`，字符串拼接语义与 M3 相同。

## 4. 控制流降级

所有控制流都编译为**绝对目标跳转**，目标在代码生成后回填。循环上下文记录尚未回填的 `break`/`continue` 跳转。

### 4.1 if

```text
test
JUMP_IF_FALSE else
consequent
JUMP end
else: alternate
end:
```

没有 `else` 时把 `else` 直接回填到 `end`。

### 4.2 while / do-while

```text
start: test; JUMP_IF_FALSE end; body; JUMP start; end:
```

`continue` 回到 `start`（重新判断条件）。`do-while` 的 `continue` 回到测试之前：

```text
start: body; test; JUMP_IF_TRUE start; end:
```

### 4.3 for

```text
init
start: test; JUMP_IF_FALSE end
body
continueTarget: update; POP; JUMP start
end:
```

`continue` 跳到 `continueTarget`（update），而不是重新执行 init。若 init 是 `let`，先压入一个块作用域包住 init/test/update/body，循环结束后弹出。

### 4.4 break / continue / 标签

- 无标签 `break` 找最近的**可跳出**上下文；无标签 `continue` 找最近的**循环**。
- `label: while (...)` 把标签挂到循环上下文；`break label` / `continue label` 按名字查找。
- `label: { ... }` 这类非循环语句只创建可 break 的上下文；对它的 `continue label` 报 `label 'x' does not denote a loop`。
- 活动标签重名、`break`/`continue` 没有目标、未知标签都在编译期报错。
- 循环体或分支体直接写 `let`/`const`（没有花括号）按 JS 早期错误处理：`lexical declaration is not allowed here; wrap it in a block`。

### 4.5 switch

`switch` 是 M4 里唯一需要临时槽位的语句：判别式只求值一次，存进匿名槽位（反汇编显示为 `(temp)`），各 `case` 读取它做严格相等比较。

```text
discriminant; STORE temp
for each case test:
  LOAD temp; test; STRICT_EQUAL; JUMP_IF_TRUE body_i
JUMP defaultBody（没有 default 则到 end）
body_0: …
body_1: …            ← case 之间自然落穿（fallthrough）
end:                 ← break 的目标
```

- 匹配使用 `===`，所以 `switch ("2")` 不会命中 `case 2`。
- `default` 可以出现在任意位置；没有匹配时跳到 default 体，然后继续落穿后面的 case。
- 所有 case 子句共享一个块作用域：子句里的 `let`/`const` 在整个 switch 内可见，重名会在预扫描时报错。
- `break` 只跳出 switch；switch 位于循环内时，`continue` 仍然作用于外层循环。

## 5. 反汇编示例

`tests/fixtures/script.ts`：

```ts
let total = 0;
for (let i = 1; i <= 5; i++) {
  if (i === 3) {
    continue;
  }
  total += i;
}
```

`bmts disasm`（节选）：

```text
func main (arity 0, code 29, constants 5)
  constants:
    0000: 0
    0001: 1
    0002: 5
    ...
  slots:
    0000: total
    0001: i
  code:
    0000  PUSH_CONST          0000 ; 0
    0001  STORE_LOCAL         0000 ; total
    0002  PUSH_CONST          0001 ; 1
    0003  STORE_LOCAL         0001 ; i
    0004  LOAD_LOCAL          0001 ; i
    0005  PUSH_CONST          0002 ; 5
    0006  LESS_EQUAL
    0007  JUMP_IF_FALSE       0027 ; -> 0027
    ...
    0012  JUMP                0019 ; -> 0019   ← if 的 continue 跳到 update
    ...
    0016  DUP                                   ← total += i
    0017  STORE_LOCAL         0000 ; total
    0018  POP
    ...
    0026  JUMP                0004 ; -> 0004   ← 回到循环条件
```

读法：`slots` 是帧的槽位表；`STORE_LOCAL` 弹栈写槽；`JUMP` 的目标都是指令下标，可以直接和行表对照。

## 6. 新增诊断一览

| 诊断 | 说明 |
| --- | --- |
| `const x = 1; x = 2;` | `cannot assign to 'x' because it is a constant` |
| 重复声明 | `identifier 'x' has already been declared` |
| `break` / `continue` 无目标 | `'break' is not allowed here` / `'continue' is not allowed here` |
| 未知标签 | `undefined label 'x'` |
| 对非循环标签 continue | `label 'x' does not denote a loop` |
| 循环体直接声明 let/const | `lexical declaration is not allowed here; wrap it in a block` |
| `return` | `'return' statements are only allowed inside functions` |
| 循环体直接声明 class / 单语句函数 | `declarations are not allowed here; wrap them in a block` |

运行期错误（不再是编译诊断）：

| 代码 | 运行期结果 |
| --- | --- |
| `x;`（未声明） | `ReferenceError: x is not defined` |
| TDZ 读取 `let y = x; let x = 1;` | `ReferenceError: cannot access 'x' before initialization` |
| `let x = x;` | 同上 |
| `typeof missing` | `"undefined"`（soft 全局） |
| `typeof later`（TDZ） | `ReferenceError` |

## 7. 测试

- `tests/test_bytecode.cpp`：`let x = 1; x + 2;` 的完整反汇编（含 slots）、控制流指令、switch 临时槽位、作用域/跳转/延后语句诊断。
- `tests/test_vm.cpp`：变量初始化、`var` 提升、块遮蔽、块内 `var`、复合赋值与前后缀自增（含 `"1"++`）、if/while/do-while、for + break/continue、标签 break/continue、switch（匹配/落穿/default/严格相等/仅跳 switch）、运行期 TDZ/未声明名字（`ReferenceError`/`typeof`）、const 与重复声明的编译诊断。
- 程序的观察方式：测试在 main 的最后一个 `RETURN` 前暂停，直接读取槽位区（不需要打印内置函数）；这同时验证了调试钩子与槽位布局。
- CLI：`cli.disasm_script`、`cli.run_script`。

## 8. 限制与下一章

M4 有意保留的缺口：

- 函数与闭包在 **M5（已完成）** 接入，见 [05-closures.md](05-closures.md)；
- 对象/数组/成员访问已在 **M6（已完成）** 接入，见 [06-objects.md](06-objects.md)；
- TDZ 已改为运行期槽位状态，异常、内置与迭代协议在 **M7（已完成）** 接入，见 [07-builtins.md](07-builtins.md)；
- 自动 GC 已在 **M8（已完成）** 接入，见 [08-gc.md](08-gc.md)。

M5 已完成的接入：

- 函数原型拥有独立槽位表，参数、`this`、具名函数表达式的自身名字都映射为槽位；
- 被内层函数引用的槽位在帧里存放 `GcCell*`，闭包通过 upvalue 描述符逐层捕获；
- `CALL argc` 建立多帧调用，`RETURN` 丢弃本帧槽位并把结果交回调用者；
- 函数声明提升、递归/互递归、箭头函数的词法 `this` 与捕获闭包均有测试覆盖。
