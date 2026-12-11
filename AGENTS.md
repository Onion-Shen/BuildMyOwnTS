# AGENTS.md

本仓库是一个教学导向、从零实现的 **TypeScript 运行时**：C++20 字节码解释器，覆盖 ES6 常用语义，
带精确 GC、原生扩展与 TypeScript 层调试。修改代码时优先保证**语义正确、结构清晰、可测试、可教学**，
而不是堆功能。

当前进度：**M0–M12 全部完成**（M11 交付核内 `Debugger`、`bmts debug` CLI、NDJSON 调试服务器与
Node/TS DAP 适配器；M12 交付 ESM/CommonJS 源码模块、路径与 `package.json` 解析、循环依赖与互操作）。
generator / Promise / Proxy 仍列为 stretch，不要在普通任务里顺手实现。

## 环境与依赖

- CMake ≥ 3.28、Ninja、支持 C++20 的编译器（AppleClang 15+ / Clang 16+ / GCC 12+ / MSVC 19.30+）。
- **零第三方运行库**：核心只使用 C++20 标准库；测试使用仓库内 `tests/harness.h`，不引入 GoogleTest。
- 配置阶段不下载任何东西；没有 vcpkg / Conan。
- Node ≥ 22.18 只用于 `tools/dap-adapter` 的开发与测试（原生类型剥离），
  **解释器核心不得链接、加载或依赖 Node、tsc、DAP**。
- iOS / Android 无法在当前主机验证；涉及这两端的结论必须标注「未验证」。

## 常用命令

```bash
# Debug（Clang/GCC 下 ASan + UBSan；语义与 Release 完全相同）
cmake --preset debug
cmake --build --preset debug
ctest --preset debug

# Release
cmake --preset release
cmake --build --preset release
ctest --preset release

# 单元测试（可传名字子串过滤）
./build/debug/tests/bmts_tests
./build/debug/tests/bmts_tests Debugger

# CLI
./build/debug/src/bmts run tests/fixtures/script.ts
./build/debug/src/bmts disasm tests/fixtures/expressions.ts
./build/debug/src/bmts debug tests/fixtures/debug_app.js
./build/debug/src/bmts --debug-serve tests/fixtures/debug_app.js

# DAP 适配器测试（ctest 的 cli.dap_adapter 会自动探测 Node；也可手动运行）
BMTS_BIN=$PWD/build/debug/src/bmts node --test tools/dap-adapter/test/session.test.ts

# 重新生成 TS 调试夹具的 source map
node tests/fixtures/ts-debug/build-map.mjs
```

提交前至少跑 **Debug 与 Release 两套 `ctest`**。ctest 包含单元测试、CLI golden、
调试器 CLI/NDJSON golden 与 DAP 适配器端到端测试；无 Node 或 Node < 22.18 时适配器测试跳过。

## 构建模式

- **Debug**：`BMTS_SANITIZE=ON`，Clang/GCC 加 `-fsanitize=address,undefined`；MSVC 自动忽略。
- **Release**：优化构建。两者源码相同，**不得**用宏或运行时开关分叉语义、错误处理或调试行为。
- 警告即错误：`-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor -Wold-style-cast -Wcast-qual`。
  不要通过关闭警告或 `#pragma` 绕过问题，先修根因。
- 源码按 UTF-8 保存（MSVC 使用 `/utf-8`），中文注释是刻意的教学材料。

## 架构不变量

管线：`UTF-8 → UTF-16 SourceFile → Lexer → Parser → AST → Compiler → 定宽字节码 → VM`。

- **核心平台无关**：`src/common`、`src/runtime`、`src/syntax`、`src/bytecode`、`src/vm` 不包含操作系统 API；
  文件读取、终端、动态库加载、调试 CLI/服务器只在 `src/platform` 与 `src/main.cpp`。
- **原生模块与插件**：动态加载只存在于 `src/platform/native_loader.cpp`；iOS 使用编译期静态注册表。
  宿主导出完整 ABI（`WHOLE_ARCHIVE`），模块自身不静态链接核心库，避免两份 VM 类型。
  ABI v2 的 `install` 在注册时、脚本前执行，用于安装全局与原型；`init` 只服务 `require`。
  标准库、平台插件与三方包共用这一入口；`Vm` 只暴露 `makeObject`/`defineProperty`/`defineGlobal`
  等服务面，插件不得依赖内部字段。第一方标准库插件放在 `plugins/`，与核心分离编译
  （`plugins/stdlib/math.cpp` 是模板）；原型、迭代键与输出通道是核内最小不变量，不能整体迁出。
- **源码模块是宿主能力**：`import`/`require` 的路径解析、`node_modules` 查找与 `package.json`
  读取只在 `bmts_host`（`src/platform/module_loader.*`）；`bmts_core` 不得读文件。编译器只发射
  `ImportModule`/`CopyExports`，多模块执行靠每帧/每闭包的模块指针；被加载模块的常量与缓存导出
  必须登记为 GC 根。原生模块名优先于磁盘解析。语义与限制见 `docs/12-source-modules.md`。
- **精确 GC**：根集由 VM 栈、frame、全局与显式 root 组成；只在指令安全点触发自动回收；
  新增容器或缓存持有可能被回收的对象时，必须让它成为 GC 根或登记扫描。
- **固定宽度字节码**：`pc` 即指令下标，跳转存绝对目标；新增指令必须同步 `opCodeName` 与反汇编器。
- **调试信息随指令生成**：编译器记录「字节码偏移 → 生成文件行列」的压缩行表；新增语句/指令若影响可停位置，
  必须保证行表正确，否则断点与单步会失真。
- **钩子零开销**：`DebugHook` 为空时不改变执行路径；调试路径不得改变程序语义。
- **VM 只认识生成文件的行列**：source map、TS 行列、DAP 全部在核外适配器；不要把这些概念塞进核心。
- **调试协议单一来源**：`bmts --debug-serve` 的 NDJSON 字段变化必须同时更新适配器、golden 与文档。
- **调试器只覆盖入口模块**：被导入模块执行时临时关闭钩子；不要把跨模块断点表当成已实现。

## 代码约定

- 命名空间 `bmts`；文件名小写 snake_case；头文件用 `#pragma once`。
- 优先值语义、`std::optional`、小函数；不要为假想需求提前抽象。
- 需要类型转换时使用显式转换；`-Wold-style-cast` / `-Wconversion` 下 C 风格转换会直接失败。
- 错误路径区分：词法/语法错误生成带 span 的 `Diagnostic` 并由 CLI 渲染；
  运行期错误走 VM 的 `throw*Error`；不要静默降级或吞掉诊断。
- 注释服务教学：解释「为什么、不变量、边界」，不要复述代码；新增算法在 `docs/` 中留说明。
- 不引入运行时依赖；新增开发期依赖需先说明理由并保持可选。

## 调试器约定

- 断点键是**生成文件 + 行号**；VM 只接受当前运行模块的文件与可执行行。
- 继续执行时按**行**跳过当前暂停位置，不按 pc 重复触发；跨帧保留跳过状态，避免返回调用行时重击断点。
- 步进语义：`Into` 深度变小或换行即停；`Over` 深度变小或同深度换行即停；`Out` 深度变小即停。
- 异常断点只在显式 `THROW` 指令触发，暂停在展开之前；`debugger;` 编译为 `DEBUG_BREAK`，停在该语句之后。
- 暂停帧求值是受限子集：不支持赋值/自增/`new`/`super`/函数与类字面量等；可能有副作用，不得静默扩大语义。
- 适配器是开发期工具：TS 源码只用可擦除语法（Node 类型剥离不支持 `enum`、`namespace`、构造参数属性），
  零 npm 依赖，DAP 写 stdout，诊断日志写 stderr。
- 断点滑动只发生在适配器：从 TS 行找到最近的生成行，再用 VM 的 verified 结果重试；不要假装 unverified 为 verified。

## 测试要求

- C++ 测试使用仓库 harness：在 `tests/test_*.cpp` 中用 `BMTS_TEST(suite, name)` 注册，
  由 `tests/CMakeLists.txt` 加入 `bmts_tests`；不要引入 GoogleTest 等依赖。
- 适配器测试使用 `node:test`：`tools/dap-adapter/test/*.test.ts`，驱动真实 `bmts --debug-serve`。
- 新功能至少覆盖：正常路径、边界（空输入/空匹配/Unicode/越界）、错误路径；GC 相关改动加压力或根扫描测试。
- 新增 CLI/调试输出时优先加 golden（ctest）而不是脆弱的正则断言；golden 中不得出现绝对路径，
  `tests/run_debug_case.cmake` 负责把 fixture 目录归一化为 `tests/fixtures/`。
- 不要为了让测试通过而放宽断言；先确认是测试期望错还是实现错。
- 修改构建参数、CMake 目标或 `tests/CMakeLists.txt` 后，Debug 与 Release 都要重新配置并跑全量 ctest。

## 新增语法 / 功能检查清单

1. `src/syntax/lexer.*`、`token.*`：新增 Token 或字面量规则，错误信息带 span。
2. `src/syntax/ast.*`、`parser.*`、`ast_printer.*`：节点、优先级、打印。
3. `src/bytecode/compiler.*`、`bytecode.*`、`disassembler.*`：字节码、跳转修正、行表、反汇编名称。
4. `src/vm/vm.*`：执行语义、异常展开、GC 安全点与根；必要时更新 `debugger.*` 的暂停位置。
5. `src/vm/builtins.*`、`object.*`、`string.*`：内置对象/原型/迭代协议；保持属性顺序与 ES 语义。
6. `src/vm/module.h`、`vm.*`：插件 ABI 变化必须提升 `kNativeModuleAbiVersion`，同步加载器、静态注册、
   测试模块与文档；install 在脚本前执行，失败不得被脚本捕获。
7. `src/platform/*`：仅在语义需要平台能力时改动；不要把平台细节带入核心。改源码模块解析、
   模块模式判定或 CJS 绑定时，同步 `docs/12-source-modules.md`、`tests/test_modules.cpp` 与
   `tests/fixtures/modules/`，并确认循环依赖与压力 GC 用例仍然通过。
8. `tools/dap-adapter/*`：若调试协议或可停位置变化，同步适配器与测试。
9. `tests/`：单元测试 + CLI/调试 golden；适配器改动跑 `node:test`。
10. `docs/`、`README.md`：更新语法表、限制、示例与里程碑状态。

## 里程碑

| 阶段 | 内容 | 状态 |
| --- | --- | --- |
| M0–M2 | 工程骨架、Lexer、Parser/AST 打印 | 完成 |
| M3–M5 | 字节码/VM、变量与控制流、函数与闭包 | 完成 |
| M6–M7 | 对象模型/class、内置对象与异常 | 完成 |
| M8 | 精确 GC（根扫描、灰色栈、压力测试） | 完成 |
| M9 | 原生扩展 ABI 与平台化加载（iOS 静态注册） | 完成 |
| M10 | ES6 覆盖面补齐（继承、默认参数、展开、JSON 等） | 完成 |
| M11 | TS 层调试（Debugger、CLI、NDJSON、DAP 适配器、source map） | 完成 |
| M12 | 源码模块（ESM/CJS、路径与 `package.json`、循环依赖、互操作、无标注 TS 包） | 完成 |

## Git 与交付

- **未收到明确要求时不要提交**；不要改写历史、不要强推。
- `build/`、缓存与产物由 `.gitignore` 排除；`tests/fixtures/ts-debug/*.js.map` 是受控夹具，需要提交。
- 交付说明中区分「已验证」（本机 Debug/Release ctest）与「未验证」（iOS/Android、未安装 tsc 时的真实
  tsc source map 生成）。
