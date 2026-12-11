# 调试器设计草案（TS 层调试）

> 状态：M11 已交付——核内 `Debugger`（断点/单步/异常/求值）、内置 CLI 调试器、
> NDJSON 调试服务器与 Node/TS DAP 适配器均已落地；实现说明与协议细节见
> [11-debugger.md](11-debugger.md)。本文保留最初的分层设计，便于对照取舍。
>
> 目标：在 **TypeScript 源码层面**调试（断点、单步、调用栈、作用域变量、REPL 求值），
> 复用 VS Code、Node 与 tsc 的生态，不给解释器核心增加任何第三方依赖。

## 1. 原则

1. **核内最小接口**：解释器只暴露调试信息表与一个指令钩子；它不知道 DAP、不知道 source map、不知道 Node。
2. **工具在核外**：调试适配器是独立的 Node/TS 程序，tsc 是构建期工具；二者都只存在于开发机。
3. **零开销默认**：不挂调试器时钩子为空，执行路径与现在完全一致（Debug/Release 语义仍然相同）。
4. **可测试**：核心断点/单步逻辑用 C++ 单元测试驱动；适配器用脚本化 DAP 会话做 golden 测试，不依赖 GUI。

## 2. 分层架构

```
┌─────────────────────┐
│ VS Code / 其他 DAP 客户端 │
└──────────┬──────────┘
           │ DAP over stdio（Content-Length 帧）
┌──────────▼──────────┐
│ bmts-dap 适配器        │  Node ≥ 22，TypeScript，仓库内 tools/dap-adapter/
│  · DAP ↔ 内部协议翻译   │
│  · TS ↔ JS source map │
└──────────┬──────────┘
           │ NDJSON over stdio（每行一个 JSON 对象）
┌──────────▼──────────┐
│ bmts --debug-serve    │  C++：DebugInfo + DebugHook + 求值入口
└─────────────────────┘
```

构建期管线：

```
foo.ts ──tsc --sourceMap--> foo.js + foo.js.map ──bmts 编译器--> 字节码 + DebugInfo
```

关键点：

- **tsc 只在前端出现**。解释器读的是 `tsc --target es2015` 产出的 JS；source map 由适配器在启动时读取，VM 永远只认「生成文件的行列」。
- **VM 与适配器之间用极简协议**。适配器是唯一客户端，协议只需要断点、继续、步进、栈、变量、求值、输出几类消息，不受 DAP 规范演化影响。
- **不让 VM 直接说 DAP**。DAP 面大且持续演进，C++ 实现维护成本高；而适配器用 Node 写可以白拿内置 `node:module` 的 SourceMap 解码与 `node:test` 测试设施。

## 3. 前端：用 tsc 当规范化器

解释器只实现 ES6 常用语义，因此：

```bash
tsc --target es2015 --module es2015 --sourceMap \
    --outDir build/ts src/app.ts
```

- **类型剥离与类型检查**由 tsc 完成，解释器不解析类型语法。
- **暂不支持的语法由 tsc 降级**：`?.`、`??`、`??=`、`&&=`、class fields 等会按 es2015 目标输出等价代码。我们在 Lexer 里拒绝这些语法，但在 tsc 产出的 JS 中不会遇到它们。
- `--inlineSources` 可选：把 `.ts` 原文塞进 map，适配器就不依赖源码文件仍在磁盘上；默认关闭，保持 map 小巧。

### 3.1 Source Map v3 要点

- 字段：`version / sources / sourcesContent? / names / mappings / sourceRoot`。
- 行号 **1 基**，列号 **0 基**（规范如此，容易踩坑）。
- `mappings` 是分号分隔的行、逗号分隔的段，段内 base64 VLQ 差分编码。
- Node 内置 `node:module` 的 `SourceMap` 类可直接解析 payload，`findEntry(lineNumber, column)` 使用 **0 基**行号，需要做一次转换。

### 3.2 断点的反向映射

DAP 给的是 **TS 文件 + 行号**；VM 需要 **JS 文件 + 行号**。source map 只提供「生成 → 原始」的正向映射，反向需要自己建索引：

1. 遍历所有 segment，收集 `(source, originalLine, originalColumn) → (generatedLine, generatedColumn)`；
2. 按原始位置排序；
3. 查询 `(file.ts, line)` 时取同一原始行内列最接近且不越过的生成位置。

行级断点不需要列精度，取该原始行第一个 segment 即可。若原始行在 map 中不存在（空行、纯注释、类型声明），断点标记为 unverified 并提示「该行没有可执行代码」。

### 3.3 路径归一化

- 适配器与 VM 之间统一用**绝对路径**，大小写按宿主文件系统策略处理（Windows/macOS 默认不敏感，Linux 敏感）。
- source map 里的 `sources` 可能是相对路径，需按 `sourceRoot` 与 map 所在目录解析。

## 4. 核内：调试信息与钩子

### 4.1 调试信息表

字节码编译器在生成指令时顺带写入：

```cpp
struct DebugLineEntry {
  uint32_t codeOffset;     // 指令下标
  uint32_t line;           // 生成文件行，1 基
  uint32_t column;         // 生成文件列，0 基
};

// 每个 FunctionProto 自带行表；M3 已按此实现（M4 再加入函数级 slotNames，
// 供 Locals 视图与反汇编显示）。
class DebugInfo {
 public:
  void record(uint32_t codeOffset, uint32_t line, uint32_t column);
  // 查 pc 对应的源码位置（取不大于 pc 的最近条目）。
  std::optional<DebugLineEntry> lineFor(uint32_t codeOffset) const;
  // 返回函数内第一条位于 jsLine 的指令偏移，找不到返回空。
  std::optional<uint32_t> resolveOffset(uint32_t line) const;
  const std::vector<DebugLineEntry>& entries() const;
};
```

设计取舍：

- **只存 JS 位置**。TS 位置由适配器通过 source map 换算，VM 不引入 source map 依赖。
- **按位置变化压缩**。只为「行/列发生变化」的指令记录一条，等价于 Lua 的 lineinfo；单步判断用二分查找。
- **语句边界标记**。编译器在开始编译一条语句时记录边界（可与行表合并），单步只停在边界上，避免在一行内的多个子表达式之间反复停留。

### 4.2 指令钩子

```cpp
class DebugHook {
 public:
  // 每条指令执行前调用；返回 true 表示在此暂停（pc 尚未执行）。
  virtual bool onInstruction(const Vm& vm, uint32_t pc) = 0;
  virtual ~DebugHook() = default;
};
```

M3 已实现：挂钩后 `run` 在返回 `true` 的指令前停下（`RunStatus::Paused`），`resume()` 从同一 pc 继续；`frameAt(i)` 可读函数、pc 与栈基址。`StepMode`、断点集合与异步暂停请求已在 M11 的 `Debugger` 中补齐。

钩子职责：

- 命中断点集合 → 暂停；
- 单步状态机：`Into` 在任意语句边界停；`Over` 在调用深度 ≤ 起始深度时停；`Out` 在深度 < 起始深度时停；
- 响应异步暂停请求。

不挂调试器时 `hook == nullptr`，只多一次空指针判断。

### 4.3 暂停与恢复

- 脚本运行在主线程；适配器通过 stdin 发来的控制消息由**独立读线程**解析，写入 `std::atomic` 标志（暂停请求）或加锁的命令队列。
- VM 在每条指令（或每 N 条指令 / 每个后向跳转）检查标志，决定是否进入暂停循环。
- 暂停循环里处理：取栈、取变量、求值、继续/步进；所有 VM 状态由主线程独占，读线程只投递命令。

### 4.4 求值（REPL 与 Watch）

暂停时执行表达式：

1. 用现有 Lexer/Parser 以「表达式模式」解析输入；
2. 用现有编译器编译成字节码；
3. 在当前 frame 的作用域链下执行，结果压在临时栈顶；
4. 返回 `Value`，对象按 M6 已落地的 `GcRecord`/`GcArray` 对象模型展开。

M5 已交付函数级 `slotNames`、upvalue 表与调用帧链，因此局部变量与闭包环境对调试器可见；M11 已落地「按当前 frame 求值」：用现有 Parser 解析表达式，在暂停帧的槽位、upvalue 与全局中执行，并在前后快照/恢复 VM 状态。求值可能有副作用，这一点在 [11-debugger.md](11-debugger.md) 中明确说明（与主流调试器一致）。

### 4.5 与 GC 的交互

- 暂停时活动 frame 原本就是 GC 根，无需特殊处理；
- 求值产生的临时对象挂在 VM 栈上，同样被根扫描覆盖；
- 适配器通过**句柄**（单调递增 ID）引用值，不持有裸指针；句柄表在 VM 侧，继续执行时清空临时句柄。

## 5. 适配器与协议

### 5.1 DAP 子集

| 请求 | 说明 |
| --- | --- |
| `initialize` / `configurationDone` / `disconnect` | 生命周期 |
| `launch` | 启动 `bmts --debug-serve`，传入脚本路径与工作目录 |
| `setBreakpoints` | TS 文件 + 行号，返回 verified/unverified |
| `setExceptionBreakpoints` | 异常语义已在 M7 落地；DAP 侧已在 M11 启用 |
| `threads` | 单线程（`main`） |
| `stackTrace` / `scopes` / `variables` | 栈与变量树 |
| `continue` / `next` / `stepIn` / `stepOut` / `pause` | 执行控制 |
| `evaluate` | REPL、Watch、悬停求值 |

事件：`initialized`、`stopped`（reason: breakpoint / step / pause / entry / exception）、`output`、`exited`、`terminated`。

### 5.2 内部协议（adapter ↔ VM）

按行分隔的 JSON（NDJSON），stdout 只跑协议，脚本输出通过 `output` 事件转发：

```json
{"id":1,"method":"setBreakpoints","params":{"file":"/abs/app.js","lines":[12,15]}}
{"id":1,"result":{"breakpoints":[{"line":12,"verified":true,"message":""},{"line":15,"verified":false,"message":"no executable code at this line"}]}}
{"event":"stopped","params":{"reason":"breakpoint","file":"/abs/app.js","line":12,"column":4,"depth":1}}
```

选择 NDJSON 的理由：跨平台（不依赖 socket/额外 fd）、易调试（可直接 `tee` 看日志）、实现成本低（JSON 字符串内的换行会被转义，行边界可靠）。

### 5.3 变量句柄

- `variablesReference` 由 VM 生成并维护，适配器透传；
- `0` 表示不可展开；
- 停在断点时清空上一轮的句柄，避免无限增长。

### 5.4 断点滑动

若 TS 行映射到的 JS 行没有可执行指令（例如该行被 tsc 拆成多行/合并），适配器按「同函数内最近的下一条可执行行」修正，并在 `breakpoint` 的 `message` 字段说明移动原因。VM 只接受精确的可执行行，不自行猜测。

## 6. 兜底：`bmts debug` 内置 CLI 调试器

不依赖 Node 的最小可用调试器，用于：

- 无 VS Code 的环境（CI、远程 shell）；
- 核心调试引擎的集成测试入口；
- 教学：直接观察断点命中与单步。

```text
$ bmts debug build/ts/app.js
(bmts) break 12
breakpoint 1 at build/ts/app.js:12
(bmts) run
paused at build/ts/app.js:12
   12 |   const total = items.length;
(bmts) bt
#0  main  build/ts/app.js:12
(bmts) next
paused at build/ts/app.js:13
(bmts) print items.length
3
(bmts) continue
program exited with code 0
```

命令集：`break` / `run` / `continue` / `next` / `step` / `finish` / `bt` / `frame` / `locals` / `print` / `list` / `quit`。

> 说明：CLI 调试器与 DAP 适配器共享「断点解析 + 单步」的核内实现，区别只在谁提供前端映射。
> M11 的 CLI 直接调试生成文件；TS 行列换算目前只在 DAP 适配器中实现。

## 7. 测试策略

| 层 | 方式 |
| --- | --- |
| DebugInfo（行表、解析） | C++ 单元测试：构造字节码，断言 `resolveOffset` / `lineFor` |
| 单步状态机 | C++ 单元测试：假的 `DebugHook` + 脚本化事件驱动，不碰 IO |
| 暂停/恢复并发 | 压力测试：高频暂停请求，验证无丢失、无死锁（Debug 构建 + ASan/Tsan 可选） |
| CLI 调试器 | ctest golden 测试：`bmts debug --batch <commands.txt>`，比对输出 |
| 适配器 | `node:test` + DAP 帧读写，脚本化会话，比对 golden JSON；ctest 中通过 `find_program(NODE)` 探测，缺失时跳过 |
| TS 映射端到端 | 预生成并提交 `tests/fixtures/ts-debug/*.js` 与 `.js.map`（附 `build-map.mjs` 与 tsc 等价命令），测试不依赖现场运行 tsc |

不引入 npm 依赖：适配器只用 Node 标准库（`node:module`、`node:test`、`node:readline`）。

## 8. 里程碑拆分

| 阶段 | 交付 |
| --- | --- |
| M3 | 字节码调试信息表（行表 + 函数元数据）、`DebugHook` 接口、空钩子零开销路径 | **已交付**：每个 `FunctionProto` 的压缩行表、`lineFor` / `resolveOffset`、暂停/恢复钩子；单步与断点集合仍待后续 |
| M5 | 函数原型、槽位名与 upvalue 表进入调试元数据 | **已交付**：每个 `FunctionProto` 独立行表、`slotNames`/`capturedSlots`/`upvalues`，`frameAt` 可遍历调用帧 |
| M7 | 异常语义（`THROW`、处理器栈、未捕获错误） | **已交付**：解释器侧异常展开；异常断点与 CLI 调试器最小版本随 M11 落地 |
| M11 | DAP 适配器（Node/TS）、source map 正反向映射、VS Code `launch.json` 样例、golden 会话测试 | **已交付**：核内 `Debugger`、`bmts debug`、`bmts --debug-serve`、`tools/dap-adapter` 与 ctest/`node:test` 测试；细节见 [11-debugger.md](11-debugger.md) |

跨里程碑约束（应加入「新增功能检查清单」）：

- 每新增一种 AST 节点/字节码指令，必须同时更新调试信息的生成与测试；
- 调试路径不得改变执行语义：钩子为空时行为与无调试器完全一致；
- 任何调试功能不得让核心依赖 Node、tsc 或平台 API。

## 9. 非目标与开放问题

**非目标**：

- 不支持 CDP / Chrome DevTools（协议面大、需要 WebSocket；ROI 低于 DAP）；
- 不做远程网络调试（默认仅 stdio；若未来需要，必须显式开启并带令牌）；
- 不做 DAP 全覆盖（补全、Profiler、内存视图等）；
- 不做 edit-and-continue / 热重载。

**开放问题**：

- 条件断点与 logpoint：依赖 `evaluate`，M5 之后再定；
- async 栈：Promise/generator 属于 M10 stretch，栈拼接方案届时再设计；
- 列级断点精度：tsc 会把多个表达式映射到同一生成列，是否需要列级匹配待实测；
- Windows 下 source map 路径大小写与 `\` 分隔符的归一化细节，需要一条专门的测试线。
