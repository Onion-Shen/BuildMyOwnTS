# 02 · Parser 与 AST

本章实现 M2：把 Lexer 的 Token 流解析成 AST，并提供稳定的文本打印，作为后续编译器的输入。目标是**覆盖 ES6 常用语法的可解析子集**，对暂不支持的语法给出明确诊断，而不是静默降级。

## 1. 在管线中的位置

```
源码 ──decodeUtf8──▶ UTF-16 SourceFile ──Lexer──▶ Token[] ──Parser──▶ Program(AST) ──▶（M3 编译器）
```

- Parser 只消费 Token，不重新扫描字符；正则字面量的二义性（`/` 是除号还是正则开头）在 Lexer 中无法判断，因此当前**直接拒绝**，等 M10 引入 `RegExp` 后再做 parser re-scan。
- Parser 不做任何 NFA/字节码构造，也不做类型检查；AST 只描述语法结构。

对外接口（`src/syntax/parser.h`）：

| 函数 | 用途 |
| --- | --- |
| `parse(const SourceFile&)` | 完整文件：先运行 Lexer，词法诊断与语法诊断合并返回 |
| `parseTokens(std::vector<Token>)` | 解析现成 Token 流（`bmts check` 复用已扫描结果）；缺 `EndOfFile` 时自动补 |
| `parseSingleExpression(const SourceFile&)` | 调试器 watch / REPL 用的单表达式入口，要求消耗到文件末尾 |

即使存在词法错误，`parse` 也会尽量继续解析，以便一次报告更多问题；调用方通过 `diagnostics` 是否非空决定成败。

## 2. AST 的组织方式

AST 采用「**基类 + kind 标签 + 具体结构体**」：

```cpp
struct Expr {
  ExprKind kind = ExprKind::NullLiteral;
  Span span;
  virtual ~Expr() = default;
  // 禁止拷贝，子节点统一用 ExprPtr（unique_ptr）表达所有权
};

struct BinaryExpr : Expr {
  BinaryOp op = BinaryOp::Add;
  ExprPtr left;
  ExprPtr right;
};
```

设计取舍：

- **不用 visitor**：解释器阶段按 `kind` 做 `switch` 分发即可，新增节点时只需要补 switch 分支和打印分支，不必维护第二套接口。代价是编译器无法检查 `kind` 与具体类型的对应关系，因此约定「只有 parser 构造节点，且构造后 `kind` 不再改变」。
- **不用 `std::variant`**：节点字段差异大，variant 需要为每种节点写一整套访问样板；教学上结构体更直观。
- **span 覆盖完整语法单元**：语句的 span 包含结尾分号（含 ASI 情形下的最后一个 token），表达式 span 从首 token 到末 token，供诊断与调试器使用。
- **保留括号节点**（`ParenExpr`）：`(a + b) * c` 的括号会留下 `Paren` 节点，便于打印观察与教学；执行阶段可以透明解包。

主要节点：

- 表达式：字面量（null/bool/number/string/template）、`Identifier`、`This`、数组（`nullptr` 元素表示 elision）、对象（`Init/Method/Get/Set` + `shorthand`）、函数与箭头（`body` 或 `expressionBody` 二选一）、class、一元/更新/二元/逻辑/三元/赋值/逗号、成员/调用/`new`、`Paren`、`Spread`。
- 语句：空、块、表达式、变量声明（`var/let/const`，多个 declarator）、`if/while/do-while/for/for-in/for-of`、`return/break/continue/throw`、`try/catch/finally`、`switch`、函数声明、class 声明、`debugger`、带标签语句。

## 3. 解析器结构

`src/syntax/parser.cpp` 是一个递归下降解析器，核心组成：

1. **Token 游标工具**：`current/peek/advance/previous/match/expect`；`advance` 不会越过 EOF。
2. **优先级爬升**（precedence climbing）解析二元运算，表驱动：

   | 优先级 | 运算符 |
   | --- | --- |
   | 1 | `\|\|` |
   | 2 | `&&` |
   | 3 | `\|` |
   | 4 | `^` |
   | 5 | `&` |
   | 6 | `== != === !==` |
   | 7 | `< > <= >= in instanceof` |
   | 8 | `<< >> >>>` |
   | 9 | `+ -` |
   | 10 | `* / %` |

   `in` 由 `allowIn` 开关控制：`for (let x = a in b; ...)` 这类歧义中禁用，`for (... in ...)` 的头部再单独处理。
3. **幂运算单独一层**：`**` 右结合，且**一元表达式不能作为左操作数**（`-2 ** 2` 报错，`(-2) ** 2` 合法）。
4. **箭头函数回溯**：先尝试 `Identifier =>` 或 `(参数表) =>`；冒号/逗号等不构成参数表时静默回退到普通表达式。只有在确认 `)` 后紧跟 `=>` 时，才把「参数表里的解构模式」重新解释为明确的 `destructuring parameters are not supported yet`，避免回退后只剩误导性的「expected ';'」。
5. **`new` 与调用/成员后缀**：`parseMemberExpression` 处理 `new` 的递归优先级，`parseLeftHandSide` 在其上叠加调用与 `[ ]`/`.` 后缀，因此 `new Foo(1).bar[0]()` 的结构是 `Call(Member(Member(New(Foo, [1]), bar), 0), [])`。
6. **`for` 三种形态**：先解析初始化部分，再根据 `in`/`of` 决定走 for-in/of（要求单一声明且无初始化）或经典三段式。
7. **class 体**：支持 `static`、`get/set`、计算属性名、`constructor` 标记；class 字段（`x = 1`）显式报错并跳到 `;`/`}` 恢复。

## 4. 自动分号插入（ASI）

Lexer 为每个 Token 记录 `precededByLineBreak`（空白、行注释、块注释中的换行都算）。Parser 只在该标记上实现 ECMAScript 的规则，不做「猜测式」插入：

- **普通语句**：`consumeSemicolon()` 在遇到 `;`、`}`、EOF 或换行时接受结束；否则报 `expected ';' after statement`。
- **`return` / `throw`**：换行后不再把下一行当作参数（`return\nx` 返回 `undefined`；`throw` 后换行直接报错，因为 throw 必须有参数）。
- **`break` / `continue` 的标签**：标签必须与关键字同行。
- **后缀 `++` / `--`**：换行后的 `++` 视为下一语句的前缀更新，因此

  ```ts
  a
  ++b;
  ```

  解析为两个语句，而不是 `a++ b`。
- **调用不跨行断开**：`a\n(b)` 仍然解析成调用 `a(b)`，因为 ASI 只在语法上无法继续时才插入。

## 5. 错误恢复

- 每个 token 级检查都尽量给出「期望 X，实际 Y」：`expected ')' after parameters`、`expected expression, found '=>'`。`describe(token)` 把 Token 渲染成可读文本（关键字、字符串、标点等）。
- `parseProgram` 用「位置是否前进」防止死循环；语句解析失败后 `synchronize()` 跳到 `;`、`}` 或 EOF 继续下一条。
- 诊断数量上限 1000，避免错误代码产生海量输出。
- 明确的「未实现」诊断优先于泛化错误：模块（`import/export`）、`enum/interface`（提示先跑 tsc）、`with`、generator、`async`、正则字面量、tagged template、class 字段、对象展开、解构、`await` 等都有专门信息。

## 6. AST 打印：`bmts ast`

`src/syntax/ast_printer.cpp` 输出稳定、可 diff 的缩进文本（每层 2 空格），只读 AST：

```bash
$ ./build/debug/src/bmts ast examples/hello.ts
```

```
Program
  VariableStmt const
    Declarator answer
      Init
        Binary +
          Number 40
          Number 2
```

约定：

- 数值：整数（|v| < 1e15）固定精度 0 输出；其余使用 12 位有效数字，保证跨平台稳定。
- 字符串与模板 quasi 统一用双引号并转义 `\\ \" \n \r \t`，UTF-8 编码输出。
- 关键标签（节选）：`VariableStmt <kind>` / `Declarator` / `Init`、`Binary <op>`、`Logical &&`、`Update ++ postfix`、`Conditional` 的 `Test/Then/Else`、`Member .` / `Member []`、`Property` / `Shorthand` / `Method` / `Getter` / `Setter`、`ClassDecl` / `Static Method`、`Quasi` / `Substitution`、数组的 `Hole`。
- 打印格式被 `tests/test_ast_printer.cpp` 用 golden 文本锁定；改格式必须同步测试与本文档。

## 7. 支持的语法子集

**支持**：变量声明（`var/let/const`，禁止解构）、表达式语句、块、`if/else`、三种循环与 `for-in/of`、`return/break/continue/throw`、`try/catch(必须带参数)/finally`、`switch`（case/default，重复 default 报错）、函数声明与函数表达式、箭头函数（默认值、rest、表达式体/块体）、class（继承、constructor、static、get/set、计算键）、对象字面量（简写、方法、get/set、计算键）、数组（洞、展开）、模板字符串（嵌套）、一元/更新/二元/逻辑/三元/赋值/逗号表达式、`new`、成员访问与调用。

**显式拒绝**（均给出明确诊断，不做静默降级）：

| 语法 | 诊断 |
| --- | --- |
| 正则字面量 `/ab/g` | `regular expression literals are not supported yet (planned with RegExp)` |
| 模块 `import/export` | `modules are not supported yet` |
| `enum/interface` | `TypeScript declarations are not supported; run tsc first` |
| `with` | `'with' statements are not supported` |
| generator `function*` / `yield` | `generator functions are not supported yet` |
| `async`/`await` | `async functions are not supported yet` / `async/await is not supported yet` |
| 解构声明/参数 | `destructuring … are not supported yet` |
| class 字段 | `class fields are not supported yet` |
| 对象展开 `{...x}` | 专用诊断 |
| tagged template | `tagged templates are not supported yet` |
| `-2 ** 2` | `unary expression cannot be the left operand of '**'` |
| 整体赋值到非 Identifier/Member | `invalid assignment target` |

## 8. CLI 与测试

CLI（`src/main.cpp`）：

- `bmts check <file>`：解码 → 词法 → 语法；报告全部诊断；成功时打印 `N UTF-16 code units, M lines, K tokens, S statements`。
- `bmts tokens <file>`：只做词法，打印 Token 流。
- `bmts ast <file>`：解析成功后打印 AST（见上）。

测试：

- `tests/test_parser.cpp`：声明与 span、优先级与结合性（`a + b * c ** d`、`a - b - c`、`a = b += c`、`2 ** 3 ** 2`）、逻辑运算、三元、逗号、成员/调用/new 链、一元与更新、箭头（默认值/rest/表达式体）、括号内逗号不是箭头、模板（含嵌套）、数组洞与展开、对象各类属性、控制流语句矩阵、`switch`、`try`、class、ASI 与受限产生式（`return\nx`、`a\n++b`、`a\n(b)`）、for-in/of 左值形式、单表达式入口，以及错误路径（const 缺初始化、class 字段、解构、generator、async、正则、模块、`with`、tagged template、`-2 ** 2`、throw 换行、try 缺 catch、非法赋值/更新目标）。
- `tests/test_ast_printer.cpp`：两段 golden 输出 + 字符串转义、数值格式、class 成员、模板、数组洞/对象简写、语句结构。
- CLI 集成：`cli.ast`（`bmts ast` 成功输出）与 `cli.check_parse_error`（`fixtures/syntax_error.ts` 必须失败）。

运行：

```bash
cmake --build --preset debug && ctest --preset debug
cmake --build --preset release && ctest --preset release
```

## 9. 后续章节

M3（已完成）把 AST 编译成字节码：

- 定义指令格式与常量池、函数原型；
- 先实现表达式子集（字面量、算术、比较、逻辑）与最小栈式 VM；
- 反汇编器让每条指令的栈效果可观察；
- 调试信息表（字节码偏移 → 源码行列）与指令钩子，为 M11 的 DAP 适配器打基础。

M4（已完成）加入局部槽位、块作用域与控制流，见 [04-scopes.md](04-scopes.md)；M5（已完成）接入函数、调用帧与闭包，见 [05-closures.md](05-closures.md)；M6（已完成）接入对象、原型链与 class，见 [06-objects.md](06-objects.md)。
