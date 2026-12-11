# 12 · 源码模块：ESM、CommonJS 与三方包

[docs/09-modules.md](09-modules.md) 讲的是**二进制插件**：C++ 动态库或静态注册表按名字提供
`install`/`init`。本章讲另一条链路——**源码模块**：解释器像 Node 一样从磁盘解析 `import`/`require`，
加载 `.mjs`/`.cjs`/`.js`/`.ts` 文件、读取 `package.json`、处理循环依赖。

两者共用 `Vm::importModule` 这个入口，但边界清晰：

| 形态 | 身份 | 解析方式 | 典型用途 |
| --- | --- | --- | --- |
| 原生模块（09 章） | 二进制描述符 | 按注册名精确匹配 | 标准库、平台能力、C++ 扩展 |
| 源码模块（本章） | 文件路径 | 相对路径 / `node_modules` / `package.json` | 三方 JS/TS 包、项目内多文件 |

原生模块优先：名字命中注册表时不会再走磁盘（`Vm::importModule` 先查模块表，再交给宿主加载器）。
核心库仍然**不读文件**；解析与编译发生在 `src/platform/module_loader.cpp`（`bmts_host` 目标）。

## 1. 支持的语法

**导入**（仅顶层，嵌套 `import` 报错）：

```js
import "side-effect-only";                 // 只求值
import value from "./a.mjs";               // default
import { a, b as c } from "./a.mjs";       // 命名
import * as ns from "./a.mjs";             // 命名空间
import value, { a } from "./a.mjs";        // 混合
```

**导出**：

```js
export const x = 1;                        // 声明式
export function f() {}
export class K {}
export { x as y };                         // 本地别名
export { z } from "./z.mjs";               // 转发
export * from "./all.mjs";                 // 星号转发（跳过 default）
export * as all from "./all.mjs";          // 命名空间转发
export default expression;
export default function () {}
export default class {}
```

导入绑定按 `const` 词法绑定处理：不可重新赋值；值是模块求值时的一次**快照**，
不是 ESM 标准的 live binding（见 §6）。

未支持：动态 `import()`、`import.meta`、顶层 `await`、JSON 模块、`import type`。
遇到时给出带位置的明确诊断，不静默降级。`import type` 的提示是“先运行 tsc”。

## 2. 模块模式判定

编译前先决定用哪种模式编译：

| 输入 | 判定 |
| --- | --- |
| `.mjs` / `.mts` | ESM |
| `.cjs` / `.cts` | CommonJS |
| `.js` | 最近 `package.json` 的 `"type"`；缺省 CommonJS |
| `.ts`（被导入） | 最近 `"type"`；缺省 ESM |
| `.ts`（入口） | 同上；但顶部没有 import/export 时保持 Script |

入口的 Script 兜底是刻意的：单文件 `bmts run script.ts` 不需要模块槽位，保持既有行为；
一旦顶层出现 import/export 就自动升级为 ESM。

三种模式的差异：

| 模式 | `this`（顶层） | 顶层 `return` | 模块变量 |
| --- | --- | --- | --- |
| Script | `undefined` | 否 | 无 |
| ESM | `undefined` | 否 | `exports` 隐藏槽 |
| CommonJS | `module.exports` | 是 | `exports`、`module`、`__filename`、`__dirname` |

## 3. 解析规则

`ModuleLoader::resolve` 的查找顺序：

1. 绝对路径；
2. 以 `.` 开头的相对路径（相对**引用方模块**所在目录）；
3. 裸说明符：从引用方目录逐级向上找 `node_modules/<pkg>`，支持 `@scope/pkg` 与子路径
   （`pkg/sub` 记为 `./sub`）。

命中文件或目录后：

- 文件按原路径接受；无扩展名时依次尝试 `.ts .js .mjs .cjs .mts .cts`；
- 目录先读 `package.json`：
  - `"exports"`：按条件挑目标，支持字符串、数组、条件对象（`import` / `require` / `node` / `default`
    按顺序匹配）以及简单 `"./*"` 通配（目标中的 `*` 替换为匹配段）；
  - `"module"`：仅 `import` 路径使用；
  - `"main"`；
  - 最后回退到 `index.<ext>`。

解析结果做 `weakly_canonical` 归一化，**缓存按真实路径**，因此 `a/../b.mjs` 与 `b.mjs`
不会重复执行。相对路径的基准是引用方模块的文件名（`Vm::currentModuleReferrer`），
因此 `node_modules` 包内部的 `require("./helper.cjs")` 解析到包内文件，而不是入口目录。

未找到时抛 `Error: cannot find module '<specifier>' imported from '<referrer>'`。

## 4. 编译与求值顺序

`Compiler` 在 ESM/CJS 模式下分配隐藏槽位（`exports`，CJS 另有 `module`/`filename`/`dirname`），
然后按固定顺序发射指令：

```text
1. 安装模块槽位与 CJS 绑定
2. var 提升 / 导入与词法预声明
3. 实例化并导出函数声明          ← 循环依赖能看到函数
4. 模块请求：import / export ... from（深度优先求值）
5. 模块体（跳过已处理的声明）
6. 本地 export { a as b } 别名
7. push undefined / return
```

第 3 步在模块请求之前，是循环依赖可工作的关键：`cycle_a` 在自身尚未求值时，
`cycle_b` 已经能通过部分命名空间拿到 `a` 导出的**函数**。变量（`const`/`let`/`class`）
则要等模块体执行到相应语句后才出现在命名空间里；在此之前读到的是 `undefined`（快照语义）。

`export default class` / `export default function` 先创建局部绑定再写入 `default`；
`export *` 使用 `CopyExports` 指令复制来源命名空间的自有可枚举键，显式跳过 `default`。

## 5. 运行期：缓存、循环与 GC

`ModuleLoader` 维护 `path → Entry` 缓存，`Entry` 记录：

- `esm`：该文件按 ESM 还是 CJS 编译；
- `module`：`BytecodeModule`，所有权在加载器的 `modules_` 中；
- `namespaceValue`：ESM 命名空间对象（CJS 被 `import` 时也会懒包装一份）；
- `moduleObject`：CJS 的 `module` 对象。

求值流程：

1. 缓存命中直接返回导出（正在求值的模块也会命中，这就是循环依赖的部分导出）；
2. 未命中则读文件、UTF-8 解码、词法/语法/编译，失败渲染最多 5 条诊断并抛 `SyntaxError`；
3. 插入缓存（标记加载中）→ 把模块常量与导出对象登记为 VM 根 → `executeModuleMain`；
4. 失败时删除缓存条目以便重试；模块对象仍留在 `modules_`，因此 VM 根不会悬空。

GC 纪律：所有被加载模块的字节码常量通过 `Vm::addModuleRoot` 参与扫描；缓存里的命名空间、
`module.exports` 通过 `Vm::addValueRoot` 保活。导入方持有的是普通 `Value`，照常由栈与帧保护。
压力 GC 下模块测试必须仍然通过（`test_modules.cpp` 的 `stressGc` 路径）。

## 6. ESM / CommonJS 互操作

按 Node 的常见规则做了简化：

| 场景 | 结果 |
| --- | --- |
| `require` 一个 CJS 文件 | 返回原始 `module.exports` |
| `require` 一个 ESM 文件 | 返回命名空间对象（简化；Node 会报错） |
| `import` 一个 CJS 文件 | 包装为命名空间：`default` = `module.exports`，其余自有可枚举属性是命名导出，属性只读 |
| `import` 一个原生模块 | 同上，包装 `require` 得到的导出对象 |
| `import` 一个 ESM 文件 | 直接返回命名空间 |

CJS 文件被导入后，`namespaceValue` 会缓存在条目里，重复 `import` 返回同一个包装对象。

**快照而不是 live binding**：`import { x }` 在模块请求阶段把当前值写入 const 槽位；
之后导出方再修改 `x`，导入方看不到。需要持续同步时，导出对象/函数而不是原始值。
这条差异写进文档而不是悄悄模仿——它影响语义，必须让读者知道。

## 7. TypeScript 包

第三方包可以直接发布 **JS**，也可以发布**可擦除语法的 TS**（没有类型标注、`enum`、`namespace`、
构造参数属性等）。解释器按源码编译：

- `index.ts` 只有 `export const` / 函数 / 类等运行期语法 → 直接可用；
- 带类型标注、泛型、`interface` 等 → 词法/语法报错，提示先运行 `tsc`；
- `.mts`/`.cts` 与 `.mjs`/`.cjs` 同理；
- 不读取 `types`/`typings`，不加载 `.d.ts`，不做类型检查。

`tests/fixtures/modules/ts` 演示了“包内直接放无标注 `.ts`”的最小形态。

## 8. 分层与嵌入

- `bmts_core`（`common`/`runtime`/`syntax`/`bytecode`/`vm`）不知道文件系统；
- `bmts_host`（`src/platform/module_loader.*`、`json_lite`）负责路径、`package.json`、读文件与编译；
- CLI/调试器创建 `ModuleLoader`、`setEntryPath` 后调用 `Vm::setModuleHost`。

嵌入方若不需要源码模块，可以不安装宿主：此时非原生说明符得到
`ReferenceError: cannot find module '...'`。原生模块表仍然独立工作。

## 9. 调试器限制

加载器在执行被导入模块时临时关闭调试钩子：当前调试器只面向“入口模块 + 生成文件行号”，
尚未建立跨模块断点表。因此 v1 的断点与单步只覆盖入口文件；导入模块照常运行，但不会暂停。
这属于调试器限制，不影响模块语义。

## 10. 测试覆盖

- `tests/test_modules.cpp`：默认/命名/命名空间导入、`export *`、`export * as`、本地别名、
  `export default class`、CJS `require`、CJS→ESM 与 ESM→CJS 互操作、循环依赖看到提升函数、
  `exports` 条件与子路径、scoped 包、包内相对 `require`、无标注 TS 包、缺失模块报错、
  入口模式判定；包测试在压力 GC 下运行。
- CLI：`cli.run_modules_*`、`cli.disasm_modules_esm`（`IMPORT_MODULE`）、
  `cli.run_modules_missing`（非零退出）。
- `tests/test_parser.cpp`：顶层 `import` 通过、嵌套 `import` 报错、`import type` 提示 tsc。

## 11. 限制

- 没有动态 `import()`、`import.meta`、顶层 `await`、JSON 模块、`node:` 内置模块；
- 没有 live binding、TDZ 跨模块检查与命名空间不可变性之外的高级 ESM 校验；
- `exports` 只支持字符串、数组、条件对象与单个 `*` 通配；不支持 `imports`（`#`）、
  条件嵌套的复杂模式或 `null` 目标；
- 不做热重载；缓存以进程为生命周期；
- 不读取 `.d.ts`，不做类型检查；
- 调试器不进入被导入模块（见 §9）；
- 平台代码仍只在 `src/platform`；iOS/Android 的文件系统行为未在本机验证。
