# 11 · 调试器（CLI、NDJSON 与 DAP）

本阶段把「字节码行表 + 指令钩子」补成可用的调试栈：

```
VS Code ──DAP──> tools/dap-adapter（Node/TS） ──NDJSON──> bmts --debug-serve
                          │
                          └── 读取 tsc 生成的 .js.map，做 TS ↔ JS 行列换算

bmts debug <file>   ← 无 Node 环境的最小 CLI 调试器，与服务器共用核内 Debugger
```

核内只认识「生成文件的行号」；TS 行列、DAP、source map 全部在核外。不挂调试器时
`DebugHook` 为空指针，执行路径与普通运行完全一致，Debug/Release 语义相同。

## 1. 核内：调试信息与钩子

### 1.1 行表

每个 `FunctionProto` 自带压缩行表（`DebugInfo`）：

```cpp
struct DebugLineEntry {
  std::uint32_t codeOffset;  // 指令下标
  std::uint32_t line;        // 生成文件行，1 基
  std::uint32_t column;      // 生成文件列，0 基
};
```

编译器只在「行或列发生变化」时记录一条；`lineFor(pc)` 用二分查找取不大于 `pc` 的最近
条目，`resolveOffset(line)` 返回函数内第一条位于该行的指令。断点是否可执行就由后者判断。

`debugger;` 语句编译为 `DEBUG_BREAK` 指令：本身无操作，挂上钩子时会停在这条语句**之后**，
恢复执行不会重复命中。

### 1.2 钩子

```cpp
class DebugHook {
 public:
  virtual bool onInstruction(const Vm& vm, std::uint32_t pc);  // 每条指令执行前
  virtual bool onThrow(const Vm& vm);                           // 尝试展开之前
  virtual bool onDebugBreak(const Vm& vm);                      // debugger; 之后
};
```

返回 `true` 时 VM 进入 `RunStatus::Paused`：`onInstruction` 停在当前 pc 之前，
`onThrow`/`onDebugBreak` 把 pc 回退一条，恢复后重新执行。`vm.frameAt(i)` 可读函数、pc 与
栈基址；暂停状态由 `Debugger`（`src/vm/debugger.*`）独占，读线程只投递命令。

### 1.3 断点与单步

- 断点键是 **文件名 + 行号**，只接受运行中模块的生成文件；不可执行行返回 unverified。
- 暂停后继续执行时，按「行」跳过当前暂停位置的多条指令，而不是按 pc：同一行的后续指令
  不应再次触发同一断点。
- 跳过状态跨帧保留：`Over` 钻进被调函数后，返回调用行时不会再次命中调用行上的断点。
- 步进规则：`Into` 在「深度变小或行变化」时停；`Over` 在「深度变小，或同深度换行」时停；
  `Out` 在「深度变小」时停。命中一次后自动回到 `Continue`。
- 异常断点只在显式 `THROW` 时触发，停在展开之前；`debugger;` 的暂停理由记为 `debugger`。

### 1.4 暂停时的检查与求值

`Debugger::locals` 遍历当前帧的命名槽位；数组与普通对象生成句柄（单调递增整数），
`properties(handle)` 按需展开。句柄登记为 GC 根，继续执行时清空，避免无限增长。

`evaluate` 使用现有 Lexer/Parser 以表达式模式解析，在暂停帧的槽位、upvalue 与全局中求值。
执行前后对 `frames_`、`handlers_`、`stack_`、`paused_`、`error_`、`lastResult_` 做快照与恢复，
因此求值不会改变暂停状态。支持的子集：

- 字面量、模板字符串、标识符、`this`、括号、数组/对象字面量（含展开）；
- 一元/二元/逻辑/条件/序列/成员访问与函数调用；
- `typeof` 对未声明标识符返回 `"undefined"`。

不支持赋值、自增自减、`new`、`super`、函数/类字面量、`delete`、`in`、`instanceof`；
调用可能产生副作用，与主流调试器一致，文档中明确提示。

## 2. CLI 调试器

```bash
bmts debug tests/fixtures/debug_app.js
bmts debug --batch commands.txt tests/fixtures/debug_app.js   # 脚本化，供 golden 测试
```

命令：`break <line>` / `break <file>:<line>`、`run`、`continue`（`c`）、`next`（`n`）、
`step`（`s`）、`finish`（`f`）、`bt`、`frame <n>`、`locals`（`l`）、`print <expr>`（`p`）、
`list [line]`、`quit`。

```text
(bmts) break 6
breakpoint 1 at tests/fixtures/debug_app.js:6
(bmts) run
paused at tests/fixtures/debug_app.js:6
    6 | let total = add(items.length);
(bmts) step
paused at tests/fixtures/debug_app.js:2 (step)
    2 |   let b = a + 1;
(bmts) bt
#0  add  tests/fixtures/debug_app.js:2
#1  main  tests/fixtures/debug_app.js:6
(bmts) print items.length
3
(bmts) continue
```

`tests/fixtures/debug_expected.txt` 是逐字节 golden；`tests/run_debug_case.cmake` 会把临时目录
的绝对路径归一化成 `tests/fixtures/`，因此 golden 可跨机器比较。

## 3. NDJSON 调试服务器

`bmts --debug-serve <file>`：stdout 每行一个 JSON 对象，stdin 读请求。选择 NDJSON 是为了
跨平台、可直接 `tee` 观察、实现成本低。

请求：`{"id":1,"method":"...","params":{...}}`；响应：`{"id":1,"result":{...}}` 或
`{"id":1,"error":"..."}`；事件没有 `id`：`{"event":"stopped","params":{...}}`。

| 方法 | 参数 | 结果 |
| --- | --- | --- |
| `initialize` | – | `{file, lines}`；编译失败返回 `error` |
| `setBreakpoints` | `{file, lines}` | `{breakpoints:[{line,verified,message}]}`（整文件替换） |
| `setExceptionBreakpoints` | `{filters:["all"|"uncaught"]}` | `{ok:true}` |
| `run` | `{stopOnEntry}` | `{ok:true}`，随后发出 `stopped`/`exited`/`terminated` |
| `continue` / `next` / `stepIn` / `stepOut` | – | `{ok:true}` |
| `pause` | – | `{ok:true}`；读线程异步处理，执行线程下一次检查时停下 |
| `stackTrace` | – | `{frames:[{index,name,file,line,column}]}` |
| `scopes` | `{frameId}` | `{scopes:[{name,variablesReference}]}`，帧引用 = 1000000 + frameId |
| `variables` | `{variablesReference}` | `{variables:[{name,value,type,variablesReference}]}` |
| `evaluate` | `{expression}` | `{value,type,variablesReference}` |
| `threads` | – | `{threads:[{id:1,name:"main"}]}` |
| `disconnect` | – | `{ok:true}`，会话结束 |

事件：`stopped {reason,file,line,column,depth}`、`output {category,text}`、
`exited {code}`、`terminated`。`pause` 单独由读线程处理，避免执行线程正卡在 `resume` 里。

## 4. DAP 适配器

位置：`tools/dap-adapter/`，Node ≥ 22.18，TypeScript 源码由 Node 原生类型剥离直接运行，
**不引入任何 npm 依赖**。

```
main.ts          DAP 帧读写与消息队列
lib/dap.ts       Content-Length 帧解析/序列化
lib/vm-client.ts 子进程 + NDJSON 请求/响应关联
lib/source-map.ts Source Map v3 解码、正反映射、断点滑动查询
lib/session.ts   DAP 语义翻译（断点、栈、变量、求值、执行控制）
```

### 4.1 启动与路径

```bash
BMTS_BIN=/abs/build/debug/src/bmts node tools/dap-adapter/main.ts
```

`launch.json` 形状示例（`type` 需要在 DAP 客户端一侧注册为 `bmts`；仓库只交付适配器，不含 VS Code 扩展）：

```json
{
  "type": "bmts",
  "request": "launch",
  "name": "Debug TS with bmts",
  "program": "${workspaceFolder}/out/app.js",
  "cwd": "${workspaceFolder}",
  "stopOnEntry": false,
  "runtime": "/abs/path/build/debug/src/bmts"
}
```

`program` 可以指向 `.ts`，适配器会要求同目录的 `.js` 已由 `tsc --sourceMap` 生成；
`.js.map` 存在时启用 TS ↔ JS 映射。适配器与 VM 之间统一使用绝对路径，
比较时按宿主文件系统策略处理大小写（Linux 敏感，macOS/Windows 不敏感）。

### 4.2 断点反向映射与滑动

source map 只提供「生成 → 原始」映射，反向索引由适配器在加载时构建：
按原始 `(source, line)` 收集生成行，取最小生成位置。`setBreakpoints` 的流程：

1. 逐行查询反向索引；该行无映射时，向后找同文件最近的可映射行（最多 100 行）；
2. 把映射后的 JS 行合并后整体发给 VM（VM 的断点是整文件替换）；
3. VM 标记 unverified 时继续后移重试，最多 25 轮；
4. 返回 DAP 断点：`line` 是可执行行，`message` 说明「moved to line N: no executable code…」。

### 4.3 栈与变量

VM 报告生成文件位置，适配器用 `SourceMap.findEntry` 换回 TS 源文件与行列（DAP 列 1 基）。
帧 id 从 1 开始；`scopes` 顶部帧可求值。变量与对象句柄直接透传 VM 的 `variablesReference`。

### 4.4 事件与能力

转发 `stopped`（breakpoint/step/pause/entry/exception，`debugger` 归一为 breakpoint）、
`output`（stdout/stderr）、`exited`、`terminated`。能力声明：支持 `configurationDone`、
悬停求值、异常断点过滤器；不支持条件断点、logpoint、attach、terminate 与 restart。

## 5. 限制

- 单步粒度按**行**；同一行的多个语句一起执行。
- 断点只对入口模块生效；被导入模块执行时钩子被临时关闭，断点返回 unverified。跨模块断点表尚未实现，见 [docs/12-source-modules.md](12-source-modules.md)。
- 求值仅支持暂停帧顶部，且语法子集有限；副作用会保留在程序状态中。
- 异常断点只在显式 `THROW` 触发；原生错误路径不经过该钩子。
- 不做远程调试、edit-and-continue、条件断点与异步栈拼接。
- iOS/Android 构建无法在当前主机验证，调试器只覆盖桌面 CLI。

## 6. 测试

| 层 | 方式 |
| --- | --- |
| DebugInfo | `tests/test_bytecode.cpp` 的行表单测 |
| Debugger 状态机 | `tests/test_debugger.cpp`：断点、Into/Over/Out、`debugger;`、异常、句柄 |
| CLI | ctest `cli.debug_batch`：批处理命令 + 路径归一化 golden |
| NDJSON 服务器 | ctest `cli.debug_server`：脚本化输入与输出 golden |
| DAP 适配器 | `tools/dap-adapter/test/session.test.ts`（ctest `cli.dap_adapter`）：真实 bmts 子进程、TS 断点映射与滑动、Into/Over/Out、异常断点、输出转发、栈/变量展开、暂停帧求值 |

适配器测试在 CMake 配置时探测 Node；缺失或低于 22.18 时跳过，不影响无 Node 环境。
`tests/fixtures/ts-debug/app.js.map` 由同目录的 `build-map.mjs` 生成（`.ts` 与 `.js` 行号
一一对应），测试不依赖现场运行 tsc。
