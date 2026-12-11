# BuildMyOwnTS

从零实现的 TypeScript 运行时（C++20）：字节码解释器，跑通 ES6 常用语义，带精确 GC 与原生扩展机制。项目本身是循序渐进的教学工程，每个里程碑都要求**可运行、可测试、有对应文档**。

当前状态：**M12 源码模块**（ESM/CommonJS 双模编译、相对路径与 `node_modules` 解析、`package.json` `exports` 条件与子路径、循环依赖、ESM/CJS 互操作、直接加载无标注 TS 包）。此前 M11 交付 TypeScript 层调试（核内 `Debugger`、`bmts debug`、NDJSON 调试服务器、`tools/dap-adapter` 与 tsc source map 正反映射）。原生模块 ABI 为 v2：启动期 `install` 钩子与插件服务面，标准库、平台插件与三方包共用 `Vm::importModule`；`Math` 已迁为第一方 `stdlib.math` 插件。生成器、`Promise`、`Proxy` 仍列为 stretch。

## 平台与依赖约束

- **零第三方运行库**：解释器核心只使用 C++20 标准库；测试使用仓库内的 harness（`tests/harness.h`），不引入 GoogleTest 等依赖。
- **目标平台**：iOS / Android / Windows / Linux / macOS。核心库（`src/common`、`src/runtime`）不包含平台相关代码。
- **平台差异隔离**：文件读取与终端输出在 CLI 层；动态加载只存在于 `src/platform/native_loader.cpp`，解释器核心不含任何操作系统 API。
- **插件加载策略按平台分化**：桌面与 Android 使用 `dlopen`/`dlsym`（Windows 用 `LoadLibrary`/`GetProcAddress`）；iOS 禁止动态加载第三方代码，使用编译期静态注册的 module 表。插件依赖也由插件自己携带，核心不感知。
- **插件生命周期**：`install(vm)` 在注册时、脚本前安装全局与原型；`init(vm, exports)` 在首次 `require` 时提供命名空间。VM 只向插件暴露对象/属性/全局/调用等服务面，不暴露内部字段。
- **源码模块是宿主能力**：`import`/`require` 的路径解析、`node_modules` 查找与 `package.json` 读取只在 `bmts_host`（`src/platform/module_loader.*`）；核心库不读文件，嵌入方不安装宿主时只保留原生模块表。
- **开发期工具不属于运行时依赖**：tsc、Node 与调试适配器只存在于开发机，解释器核心不链接、不加载它们；运行时仍是零依赖。
- CMake 与 Ninja 只是构建工具，不进入运行时依赖。

## 环境

- CMake ≥ 3.28，Ninja
- 支持 C++20 的编译器（AppleClang 15+ / Clang 16+ / GCC 12+ / MSVC 19.30+）
- 无网络依赖：配置阶段不会下载任何东西

## 快速开始

```bash
# Debug：Clang/GCC 下开启 ASan + UBSan（MSVC 自动忽略），语义与 Release 完全相同
cmake --preset debug
cmake --build --preset debug
ctest --preset debug

# Release：优化构建
cmake --preset release
cmake --build --preset release
ctest --preset release
```

单元测试可直接运行并支持按名字过滤：

```bash
./build/debug/tests/bmts_tests
./build/debug/tests/bmts_tests GcHeap
```

CLI：

```bash
./build/debug/src/bmts version
./build/debug/src/bmts check examples/hello.ts   # 统计 + 诊断
./build/debug/src/bmts tokens examples/hello.ts  # 打印 Token 流
./build/debug/src/bmts ast examples/hello.ts     # 打印 AST
./build/debug/src/bmts disasm tests/fixtures/expressions.ts  # 反汇编字节码
./build/debug/src/bmts run tests/fixtures/script.ts          # 执行脚本
./build/debug/src/bmts run tests/fixtures/functions.ts       # 执行含闭包/递归的脚本
./build/debug/src/bmts run tests/fixtures/objects.ts         # 对象/数组/原型链/for-of
./build/debug/src/bmts run tests/fixtures/classes.ts         # class/构造器/静态方法
./build/debug/src/bmts run tests/fixtures/es6.ts             # 继承/super/默认参数/展开/JSON
./build/debug/src/bmts run tests/fixtures/exceptions.ts      # try/catch/finally 与 TDZ
./build/debug/src/bmts run tests/fixtures/builtins.ts        # 内置方法、迭代协议与展开
./build/debug/src/bmts run --module build/debug/tests/libbmts_test_mathx.so \
  tests/fixtures/native_module.ts                            # 加载原生扩展并 require("mathx")
./build/debug/src/bmts run tests/fixtures/modules/entry_esm.mjs       # ESM 导入/导出
./build/debug/src/bmts run tests/fixtures/modules/entry_cjs.cjs       # CommonJS require
./build/debug/src/bmts run tests/fixtures/modules/pkg/entry.mjs       # package.json exports 与子路径
./build/debug/src/bmts run tests/fixtures/modules/entry_cycle.mjs     # 循环依赖
./build/debug/src/bmts eval "0.1 + 0.2"          # 求值并打印结果
./build/debug/src/bmts debug tests/fixtures/debug_app.js          # 交互式 CLI 调试器
./build/debug/src/bmts --debug-serve tests/fixtures/debug_app.js   # NDJSON 调试服务器（供适配器）
```

Lexer 见 [docs/01-lexer.md](docs/01-lexer.md)，Parser 与 AST 见 [docs/02-parser.md](docs/02-parser.md)，字节码/编译器/VM 见 [docs/03-bytecode.md](docs/03-bytecode.md)，变量/作用域/控制流见 [docs/04-scopes.md](docs/04-scopes.md)，函数/调用帧/闭包见 [docs/05-closures.md](docs/05-closures.md)，对象/原型/class 见 [docs/06-objects.md](docs/06-objects.md)，异常/内置对象/迭代协议见 [docs/07-builtins.md](docs/07-builtins.md)，GC 根扫描/灰色栈/安全点见 [docs/08-gc.md](docs/08-gc.md)，原生模块/插件 ABI、启动安装、加载与静态注册见 [docs/09-modules.md](docs/09-modules.md)，继承/super/默认参数/展开/JSON 见 [docs/10-es6.md](docs/10-es6.md)，调试器与 DAP 适配器见 [docs/11-debugger.md](docs/11-debugger.md)，ESM/CommonJS 源码模块、路径解析、`package.json` 与互操作见 [docs/12-source-modules.md](docs/12-source-modules.md)。

## 调试与工具链

TypeScript 层调试采用「核内最小钩子 + 核外 Node/TS 适配器」方案：

- `tsc --sourceMap` 作为前端规范化器：类型剥离、类型检查，并把暂不支持的语法降级成 ES2015；
- 解释器只读 JS，核内提供「字节码偏移 → JS 行列」的调试信息表与指令钩子，不感知 DAP 与 source map；
- 调试适配器（`tools/dap-adapter`，Node/TS，M11 已交付）用 DAP 对接 VS Code，自行解码 Source Map v3 并做 TS ↔ JS 反向映射，不引入 npm 依赖；
- 无 Node 环境由内置的 `bmts debug` CLI 调试器兜底；
- 不挂调试器时钩子为空，执行路径与普通运行完全一致。

完整设计（协议、断点反向映射、单步状态机、测试策略）见 [docs/debugger-design.md](docs/debugger-design.md)，实现与使用说明见 [docs/11-debugger.md](docs/11-debugger.md)。

## 里程碑

| 阶段 | 内容 | 状态 |
| --- | --- | --- |
| M0 | 工程骨架：UTF-16 SourceFile、诊断渲染、Value、GC 堆、零依赖测试 harness、CLI | 完成 |
| M1 | Lexer（Token/关键字/标点、数字与字符串字面量、模板字符串状态栈、错误恢复、`bmts tokens`） | 完成 |
| M2 | Parser + AST + AST 打印（ES6 常用子集、ASI、错误恢复、`bmts ast`） | 完成 |
| M3 | 字节码格式、编译器（表达式子集）、反汇编器、VM 栈与 frame、调试信息表与指令钩子 | 完成 |
| M4 | 变量、作用域、控制流 | 完成 |
| M5 | 函数、闭包、upvalue、`this` | 完成 |
| M6 | 对象模型、原型链、ES6 class | 完成 |
| M7 | 内置对象、迭代协议、异常展开 | 完成 |
| M8 | GC 正式版：根扫描、压力测试、灰色栈 | 完成 |
| M9 | 原生扩展 ABI：C++ 模块 + TS 声明 + 平台化加载（iOS 静态注册） | 完成 |
| M10 | ES6 覆盖面补齐：`extends`/`super`、默认参数、展开、常用内置方法与 JSON；generator/Promise/Proxy 列为 stretch | 完成 |
| M11 | 工具链：TS 层调试（`Debugger` + `bmts debug` + NDJSON 服务器 + DAP 适配器 + source map） | 完成 |
| M12 | 源码模块：ESM/CJS、路径与 `package.json` 解析、循环依赖、互操作、无标注 TS 包 | 完成 |

## 设计约定

- **语义以 UTF-16 码元为准**：`length`、下标、`charCodeAt` 与 JS 一致；只在 UTF-8 边界做替换。
- **Value 使用 tagged union**，不做 NaN-boxing；后者留作性能优化章节。
- **GC 是精确标记-清除**：根集由 VM 栈、frame、全局与显式 root slot 组成，GC 本身不感知解释器；自动回收只在指令安全点触发，原生函数回调期间由 shelter 暂停。
- **字节码固定宽度**：`pc` 就是指令下标，跳转存绝对目标；调试行表按源码位置变化压缩，每行可反查首条指令。
- **变量在编译期解析为槽位**：`var` 提升到函数作用域，`let`/`const` 属于块作用域；槽位区位于帧值栈底部，进入帧时 `var` 槽位初始化为 `undefined`，词法槽位填入「未初始化」哨兵以实现运行期 TDZ。被内层函数引用的槽位升级为堆上的 cell，闭包通过 upvalue 列表共享它；多帧调用使用 `CALL argc`/`RETURN` 与独立槽位表。未声明的名字解析到全局对象。
- **对象统一继承 `GcRecord`**：属性按插入顺序存放，原型链查找共享一套实现；数组是带空洞位图的 `GcRecord` 子类，闭包也带对象属性。`this` 由调用指令决定（普通调用 `undefined`、方法调用接收者、`new` 实例），箭头函数保持词法 `this`。
- **Debug 与 Release 语义一致**：Debug 只多 ASan/UBSan 与诊断输出，不改变行为。
- **教学优先**：每条字节码指令都要能用反汇编器观察栈效果；文档与测试随里程碑同步提交。

## 目录

```
src/common/   源码与诊断（SourceFile、Span、Diagnostic）
src/runtime/  UTF-16、Value、GC、字符串、对象与数组
src/syntax/   Token、Lexer、AST、Parser、AST 打印
src/bytecode/ 字节码格式、编译器和反汇编器
src/vm/       栈式虚拟机、帧与调试钩子、原生模块注册表
plugins/      第一方插件（stdlib.math；与核心分离编译）
src/platform/ 静态模块表、动态库加载器、源码模块加载器（路径/package.json）、CLI/NDJSON 调试器
src/main.cpp  CLI（version / check / tokens / ast / disasm / run / eval / debug / --debug-serve）
types/        TypeScript 声明（全局 require、示例模块声明）
tools/        DAP 适配器（Node/TS，开发期工具，不进入运行时）
tests/        单元测试、零依赖 harness 与 CLI 集成测试
examples/     教学示例脚本
docs/         分章节教学文档
```
