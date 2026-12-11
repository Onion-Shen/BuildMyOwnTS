# 第一章：Lexer（词法分析）

本章对应里程碑 **M1**。目标是回答一个问题：

> 一段 UTF-16 源码文本，如何变成一列带位置信息的 Token？

Lexer 是整个编译管线（`lexer → parser → AST → bytecode → VM`）的第一站。它只做一件事：把字符流切分为 Token，并尽量在切分阶段就识别出语法错误。它**不**理解语法结构，也不构造 AST。

## 1. 数据模型

### 1.1 Token 类型

`src/syntax/token.h` 定义了三种正交的概念：

| 概念 | 枚举 | 说明 |
| --- | --- | --- |
| Token 大类 | `TokenType` | `Identifier` / `Keyword` / `Number` / `String` / `TemplateHead` / `TemplateMiddle` / `TemplateTail` / `Punctuator` / `EndOfFile` / `Invalid` |
| 关键字 | `Keyword` | ES6 保留字与严格模式下的 future reserved words |
| 标点/运算符 | `Punctuator` | 从 `{` 到 `>>>` 、`=>` 等 |

为什么不把关键字当成字符串？因为在 parser 里 `switch (token.keyword)` 比字符串比较更快、更安全，也避免了「拼写错误但编译通过」的问题。`TokenType::Keyword` 只是大类，真正的身份在 `Token::keyword` 字段。

一个 `Token` 携带：

```cpp
struct Token {
  TokenType type;        // 大类
  Span span;             // 源码中的半开区间 [begin, end)
  Keyword keyword;       // type == Keyword 时有效
  Punctuator punctuator; // type == Punctuator 时有效
  double number;         // type == Number 时有效
  std::u16string value;  // 标识符名、字符串解码结果、模板 cooked 片段
  std::u16string raw;    // 源码原文（模板片段、字符串原文）
  std::string message;   // type == Invalid 时的错误说明
};
```

注意 `raw` 与 `value` 的区别：字符串 `"a\n"` 的 `value` 是包含真实换行符的两个码元，而 `raw` 保留源码里的反斜杠与 `n`。教学与工具（例如语法高亮、格式化）需要 `raw`，语义分析需要 `value`。

### 1.2 位置信息

`Span` 是 UTF-16 码元下标，左闭右开。所有 Token 都带 `span`，这样诊断信息可以精确地画出代码片段与 `^` 指示：

```
error: missing digits in exponent
 --> tests/fixtures/lex_error.ts:1:11
  |
1 | const x = 1e;
  |           ^^
```

行号/列号由 `SourceFile::lineColumnAt(offset)` 从预计算的 `lineStarts_` 二分查找得到，Lexer 本身不需要维护行列状态。

## 2. 扫描流程

`Lexer::next()` 每次返回一个 Token（包括 EOF）。主干结构是一个独立循环：

```cpp
Token Lexer::next() {
  skipTrivia();                       // 空白、换行、注释
  if (atEnd()) return eofToken();
  // 分发：标识符 / 数字 / 字符串 / 模板 / '{' / '}' / 标点
}
```

关键点：

- **`skipTrivia` 不产生 Token**。注释与空白只影响位置，不进入语法。副作用是 `/* 未闭合` 会生成一个 `Invalid` Token，因为「注释没结束」是必须报告的错误。
- **`{` 与 `}` 特殊处理**。普通情况下它们是标点，但在模板替换 `${ ... }` 内部，`}` 可能意味着「模板字符串继续」。见第 3 节。
- **数字与标识符共享前缀时按最长匹配**。`1e` 是「数字 + 指数缺失」而不是 `1` 和标识符 `e`；`.5` 是数字，`.` 后跟非数字才是成员访问。
- **任何无法识别的字符都生成 `Invalid` Token**，而不是直接抛异常。上层 `tokenize()` 把它转换成 `Diagnostic`，这样一次可以报告多个错误。

### 2.1 标识符与 Unicode

`isIdentifierStart` / `isIdentifierPart` 目前使用近似规则：ASCII 字母、`_`、`$`；码元 ≥ 0x80 的字符只要不是空白/换行就视为标识符的一部分。

这是刻意的简化，原因是完整的 ECMAScript ID_Start / ID_Continue 需要一张巨大的 Unicode 属性表。要正确实现需要引入数据生成脚本或第三方表（违反零依赖约束），因此当前策略是：

- 对绝大多数中文/日文/韩文源码可以正确切分；
- 会在 `docs` 与测试中明确标注这一点；
- 未来若要精确化，可以在构建期生成 UCD 子集表，而不是运行期引入依赖。

### 2.2 数字字面量

支持的形态：

| 形态 | 示例 |
| --- | --- |
| 十进制整数 | `42` |
| 十进制小数 | `3.14`、`.5` |
| 指数 | `1e9`、`2.5E-3` |
| 十六进制 | `0xFF` |
| 八进制 | `0o755` |
| 二进制 | `0b1010` |

**明确拒绝**的形态（给出定位准确的错误，而不是静默降级）：

- BigInt：`123n` → `BigInt literals are not supported yet`
- 数字分隔符：`1_000` → `numeric separators are not supported yet`
- 旧式八进制：`0755` → `legacy octal literals are not supported (use a 0o prefix)`

十进制字面量在扫描阶段完成语法校验，随后交给 `strtod` 做**正确舍入**的转换。M3 修正了早期手写累加实现的问题：`0.000001` 与 `1e-6` 必须是同一个 double，否则 VM 的数值结果会与 JS 不一致。十六/八/二进制仍用整数累加（这些值在 double 范围内可精确表示）。

### 2.3 字符串与转义

字符串字面量支持 `'` 和 `"`，扫描时解码以下转义：

- 单字符：`\n` `\t` `\r` `\b` `\f` `\v` `\0`
- 16 进制：`\xHH`
- Unicode：`\uHHHH`、`\u{...}`（≤ 0x10FFFF，自动生成代理对）
- 行续接：反斜杠 + 换行（`\r\n` / `\r` / `\n` / U+2028 / U+2029），解码结果为空
- 非转义字符：`\q` 保留 `q`（与规范 NonEscapeCharacter 一致）

明确拒绝：八进制转义 `\1`、`\8`、`\9`（严格模式禁用），以及未闭合字符串。未闭合字符串在行尾或 EOF 处报错——这一点与 JavaScript 规范一致：字符串不能跨行，换行必须用 `\` 续接。

### 2.4 注释

- `// ...` 到行尾（U+2028 / U+2029 也算行尾）
- `/* ... */` 允许跨行；未闭合时报 `unterminated block comment`

注释本身不产生 Token，但 `/* */` 的存在会影响 Token 之间的位置，因此空白与注释统一在 `skipTrivia` 中跳过。

## 3. 模板字符串：为什么需要状态栈

模板字符串是 M1 中最不平凡的部分。考虑：

```js
`a${b}c${`d${e}`}f`
```

Lexer 需要区分两种 `}`：

1. 结束 `{ ... }` 块或对象字面量的普通标点；
2. 结束模板替换 `${ ... }`，并且紧跟的文本应当被当作模板继续扫描。

单靠「当前是否在模板里」的布尔量不够，因为替换表达式内部可能再嵌套模板，也可能包含 `{` / `}` 块。解决方案是**模板帧栈**：

```cpp
struct TemplateFrame {
  uint32_t braceDepth; // 当前替换表达式里未闭合的 '{' 数量
};
std::vector<TemplateFrame> templates_;
```

规则：

- 遇到 `` ` `` → 开始模板，`scanTemplatePart` 扫描到 `` ` ``（Tail）或 `${`（Head），随后压入一个 `braceDepth = 0` 的帧。
- 在替换表达式内部遇到 `{` → 栈顶 `braceDepth++`，普通 `{` 标点。
- 遇到 `}`：
  - 栈顶 `braceDepth > 0` → `braceDepth--`，普通 `}` 标点（它闭合的是块/对象）。
  - 栈顶 `braceDepth == 0` → 弹出帧，进入 `lexTemplateContinuation`：扫描模板剩余部分，产生 `TemplateMiddle` 或 `TemplateTail`；若是 `Middle`（遇到 `${`），则再压入新帧。
- 若 `}` 时栈为空 → 普通标点（或后续 parser 报告不匹配）。

上面嵌套例子产生的 Token 序列：

```
TemplateHead   "a"
Identifier     b
TemplateMiddle "c"
TemplateHead   "d"
Identifier     e
TemplateTail   ""
TemplateTail   "f"
```

注意两个 `Tail`：内层模板先结束（`""`），外层模板随后结束（`"f"`）。这正是栈结构自然产生的结果。

模板内容中的换行会被**规范化成 `\n`**，`value` 与 `raw` 都如此处理——这符合模板字符串规范里「源码文本统一规范化为 LF」的要求。

### 3.1 cooked 与 raw

模板片段同样区分 `raw` 与 `value`：

- `raw`：源码原文（转义保留，换行规范化为 LF）
- `value`（cooked）：转义解码后的文本，即运行时 String.raw 与普通模板得到的两种结果

非法转义（例如 `\u{110000}`）会让模板进入「cooked 为 undefined」的规范状态。当前实现选择直接报错，因为尚未实现 tagged template —— 没有地方消费 undefined cooked 值。这条限制在 parser 落地 tagged template 时需要重新审视。

## 4. 错误恢复策略

Lexer 不在第一个错误处停止。`tokenize()` 的循环是：

```cpp
while (!done) {
  Token token = lexer.next();
  if (token.type == Invalid) diagnostics.push_back(...);
  else tokens.push_back(token);
  if (token.type == EndOfFile) done = true;
  if (diagnostics.size() > 1000) break; // 防御：避免错误爆炸
}
```

设计取舍：

- **Invalid Token 不进入 tokens 列表**。parser 不需要处理「坏 Token」，它只看诊断是否为空来决定是否继续。
- **每次错误后至少前进一个码元**。`makeInvalid` 的调用点都会确保 `offset_` 已越过问题字符，因此不会死循环。
- **上限 1000 条诊断**。病态输入（例如几 MB 的乱码）不应该让诊断列表无限增长。
- **EOF 也返回 Token**。parser 需要显式的终止符，而不是靠异常或返回 `nullptr`。

## 5. 用 CLI 观察

M1 新增了 `bmts tokens` 命令，直接把 Token 流打印出来：

```bash
$ ./build/debug/src/bmts tokens examples/hello.ts
2:1       Keyword         class
2:7       Identifier      Greeter
2:15      Punctuator      {
...
8:12      TemplateHead    "你好, "
8:19      Keyword         this
8:28      TemplateTail    "!"
...
14:1      EndOfFile       <eof>
```

`bmts check` 则只报告统计与诊断：

```bash
$ ./build/debug/src/bmts check examples/hello.ts
examples/hello.ts: 214 UTF-16 code units, 14 lines, 48 tokens

$ ./build/debug/src/bmts check tests/fixtures/lex_error.ts
error: missing digits in exponent
 --> tests/fixtures/lex_error.ts:1:11
  |
1 | const x = 1e;
  |           ^^
```

`tokens` 输出的 value 列规则：

- 标识符 / 字符串 / 模板：实际文本
- 关键字 / 标点：枚举名（如 `return`、`Arrow`）
- 数字：保留 17 位有效数字
- EOF：`<eof>`
- Invalid：错误说明

## 6. 明确不支持的语法（M1 版本）

以下 ES2020+ 语法在 Lexer 阶段就会被拒绝，并给出明确错误：

| 语法 | 错误信息 |
| --- | --- |
| `??` | `nullish coalescing (??) is not supported yet` |
| `??=` | `logical assignment (??=) is not supported yet` |
| `?.` | `optional chaining is not supported yet`（`?.5` 例外，按三元表达式处理） |
| `&&=` | `logical assignment (&&=) is not supported yet` |
| `#name` | `private class fields are not supported yet` |
| `@decorator` | `decorators are not supported yet` |

这样做的原因：如果 Lexer 把它们静默拆成 `?` + `?`，parser 会生成误导性的错误信息（例如「`?` 后缺少表达式」），用户很难意识到真正原因是「版本不支持」。**在能准确识别的地方早期拒绝**，是教学项目的可调试性要求。

另外，正则字面量 `/.../` 尚未在 Lexer 中实现。原因是 `/` 是除号还是正则开头，取决于上下文（前一个 Token 是否允许正则），这属于 parser 的职责。M2 的 parser 对正则字面量给出明确诊断（`regular expression literals are not supported yet`）；等 M10 引入 `RegExp` 时再加入 parser 阶段的 re-scan（类似 V8 的 `ScanRegExp`），而不是在 Lexer 中猜测。

## 7. 测试清单

`tests/test_lexer.cpp` 覆盖：

- **Token 切分**：关键字/标识符/标点、Unicode 标识符、大小写敏感
- **数字**：十进制、小数、指数、十六/八/二进制、数值断言、BigInt/分隔符/旧八进制拒绝
- **字符串**：各类转义、`\u{}` 代理对、行续接、非法转义、未闭合
- **注释**：行注释、块注释、未闭合块注释
- **标点**：最长匹配（`>>>=` vs `>>=` vs `>>`）
- **模板**：无替换、单替换、多替换、内部 `{}`、嵌套模板、换行规范化、未闭合、转义错误
- **拒绝语法**：`??`、`?.`、`#`、`@`、`&&=`，以及 `a?.5:b` 不被误判为可选链
- **位置**：`let x;` 的完整 span 序列
- **边界**：空源码、BOM 开头源码

CLI 层面由 `tests/CMakeLists.txt` 中的 `cli.tokens`、`cli.check_lex_error` 等用例验证。

## 8. 下一章

M2 已完成 **Parser + AST + AST 打印**：表达式优先级（三元、赋值、逗号）、语句结构（声明、块、控制流、函数、class）、ASI 与受限产生式、错误恢复、`bmts ast` 打印入口。详见 [02-parser.md](02-parser.md)。

正则字面量的 parser 阶段 re-scan 推迟到 M10（与 `RegExp` 内置对象一起实现）；当前 parser 对 `/.../` 给出明确的「暂不支持」诊断。
