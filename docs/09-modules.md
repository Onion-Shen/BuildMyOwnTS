# 09 · 原生模块与插件系统

同一套 ABI 服务三类扩展：

- **平台无关标准库**：启动期安装全局命名空间与原型方法，例如把 `Math`、`JSON`、`console` 从核内迁出；
- **平台插件**：安装文件、终端、动态库等宿主能力，平台代码仍只存在于加载器一侧；
- **按名字取用的三方二进制包**：通过 `require("name")` 取用命名空间导出，形态接近 CommonJS 模块。

本章只讲**二进制插件**：模块以描述符注册，按名字索引，没有路径解析。
从磁盘加载 `.mjs`/`.cjs`/`.js`/`.ts` 源码、解析 `package.json`、处理循环依赖的**源码模块**系统
是另一条链路，见 [docs/12-source-modules.md](12-source-modules.md)。两者共用 `Vm::importModule`：
原生模块名优先命中注册表，未命中才交给宿主加载器。


## 1. ABI 契约

定义在 `src/vm/module.h`：

```cpp
inline constexpr std::uint32_t kNativeModuleAbiVersion = 2;

using NativeModuleInstall = bool (*)(Vm& vm);
using NativeModuleInit = bool (*)(Vm& vm, GcRecord* exports);

struct NativeModuleDescriptor {
  const char* name;
  const char* version;
  NativeModuleInit init = nullptr;        // 首次 require 时执行
  NativeModuleInstall install = nullptr;  // 注册时立即执行一次
};
```

- **版本号必须完全一致**。v2 在描述符末尾加入 `install`，与 v1 二进制不兼容；旧模块在加载阶段被拒绝，而不是在运行期错位。
- `install` 与 `init` 至少有一个非空。`install` 负责启动期全局与原型；`init` 负责按需导出。
- 两者都返回 `false` 表示失败；实现应通过 `vm.throwError` 系列说明原因。若没有抛出，VM 补一个通用错误。
- 回调返回值不必是「是否成功」：VM 只要发现调用期间发生了异常展开，就按失败处理，因此 `return vm.throwTypeError(...)` 同样安全。
- `install` 在脚本执行前完成，安装的全局从第一条指令起就可见；失败不会被脚本的 `try/catch` 捕获。

动态库必须导出两个 C 链接符号：

```cpp
BMTS_MODULE_EXPORT std::uint32_t bmts_native_module_abi();                       // 返回 kNativeModuleAbiVersion
BMTS_MODULE_EXPORT const bmts::NativeModuleDescriptor* bmts_native_module();     // 返回描述符
```

`BMTS_MODULE_EXPORT` 在 Windows 上展开为 `__declspec(dllexport)`，在 Clang/GCC 上显式标注默认可见性。

## 2. 生命周期与顺序

```text
Vm 构造            installBuiltins()     核内最小不变量（原型、迭代符号、输出）
registerModule     install(vm)           启动期全局；每个模块名最多一次
vm.run(...)        main                  脚本开始
require("name")    init(vm, exports)     首次访问；之后返回缓存
```

- **注册即安装**：`registerModule` 调用 `install` 后才返回。静态模块在 `registerStaticModules` 中逐个安装，动态模块在 `loadNativeModule` 中安装。
- **install 只跑一次**：同名重复注册会重置 `require` 缓存，但不会再次执行 `install`；若新描述符给出不同的 `install` 指针，注册直接失败，避免静默替换。
- **可注册依赖**：`install` 内部可以再次调用 `registerModule`；实现先标记再调用、之后通过下标重新定位模块表，因此表重新分配或同名递归安装都不会留下悬空引用。
- **失败可见**：`registerModule` 返回 `bool` 并写入错误字符串；宿主在运行脚本前中止。失败条目从模块表移除，`require` 不会看到半安装状态。
- **GC 纪律**：`install` 期间禁止自动回收（`GcShelter`）；新对象定义到全局后自然进入根集。`init` 的 `exports` 在调用前写入模块表，因此回调或压力 GC 下仍然存活。
- **全局覆盖**：`defineGlobal` 与普通属性定义一样覆盖同名全局。插件应使用独占命名空间；多插件同名冲突不做自动合并。

## 3. 插件 API

`Vm` 对插件暴露的是稳定服务面，而不是内部字段：

| 能力 | 方法 |
| --- | --- |
| 分配对象 | `makeObject(prototype = nullptr)`（null 表示 `Object.prototype`）、`makeArray()`、`makeString()`、`makeError()` |
| 分配函数 | `makeNative(name, fn, prototype = nullptr)` |
| 定义属性 | `defineProperty(target, key, value, enumerable = false, writable = true, configurable = true)` |
| 定义全局 | `defineGlobal(key, value, ...)` |
| 读取原型 | `objectPrototype()`、`arrayPrototype()`、`prototypeFor(value)` |
| 属性与调用 | `getProperty`、`setProperty`、`callValue`、`iterateToArray` |
| 错误 | `throwError` / `throwTypeError` / `throwRangeError` / `throwReferenceError` |
| 宿主输出 | `writeOutput(text)`、`setOutput(sink)` |
| 迭代键 | `iteratorSymbol()`（当前是字符串 `@@iterator`） |

启动期安装命名空间的典型形态：

```cpp
bool installStats(bmts::Vm& vm) {
  bmts::GcRecord* stats = vm.makeObject();
  if (!vm.defineProperty(stats, u"sum", vm.makeNative(u"sum", sum)) ||
      !vm.defineProperty(stats, u"version", vm.makeString(u"1.0.0")) ||
      !vm.defineGlobal(u"Stats", bmts::Value::object(stats))) {
    return false;
  }
  return true;
}

static const bmts::NativeModuleDescriptor kStats{"stats", "1.0.0", nullptr, &installStats};
```

构造函数与原型同样由这套 API 组合：创建原生构造器，向构造器定义 `prototype`，向原型定义 `constructor` 与方法。

**核内保留的最小不变量**：`Object`/`Function`/`Array`/`String`/`Number`/`Boolean`/`Error` 原型、迭代键与输出通道仍由 `Vm::installBuiltins` 建立。它们被解释器本身依赖，不能作为插件移除；其余命名空间与原型方法都可以迁到插件。

仓库里的 `plugins/stdlib/math.cpp` 是第一个按此形态迁出的标准库命名空间：它用 `BMTS_STATIC_NATIVE_MODULE` 加入默认插件表，install 时创建 `Math` 对象并定义常量与方法。CLI 的 `run`/`eval`/`debug` 与测试在构造 VM 后调用 `registerStaticModules`，因此 `Math` 仍然默认可用；直接用 `Vm` 的嵌入方必须显式注册插件。

## 4. require 语义

- 参数必须是字符串；其他类型抛 `TypeError`，不做隐式转换。
- 未注册的名字抛 `ReferenceError: cannot find module '...'`。
- 首次 `require` 创建 `exports`（普通对象，原型是 `Object.prototype`）、执行 `init`、缓存结果；后续调用返回同一个对象，`init` 只跑一次。
- `init == nullptr` 的纯安装插件仍可被 `require`，得到稳定的空命名空间；通常脚本只需直接使用它安装的全局。
- 同名重新 `registerModule` 会清空缓存，下一次 `require` 用新的 `init` 重建。
- **GC 根**：`exports` 在 `init` 执行前就写入模块表，`Vm::trace` 会访问每一项的 `exports`。因此 `init` 内部即使发生回收，命名空间对象也是活的；脚本长期持有的导出函数自然通过 `exports` 可达。

## 5. 平台化加载

核心库（`bmts_core`）与 VM 不含任何操作系统 API：

| 平台 | 机制 | 位置 |
| --- | --- | --- |
| macOS / Linux | `dlopen` + `dlsym` | `src/platform/native_loader.cpp` |
| Windows | `LoadLibraryA` + `GetProcAddress` | 同上（需导入库，见限制） |
| iOS | 编译期静态表 `BMTS_STATIC_NATIVE_MODULE` | `src/platform/static_modules.h` |

桌面加载流程：

1. `dlopen(path, RTLD_NOW | RTLD_LOCAL)`；失败把 `dlerror()` 原样带回。
2. 取 `bmts_native_module_abi`，校验版本。
3. 取 `bmts_native_module`，校验名字且 `install`/`init` 至少一个非空。
4. `vm.registerModule(descriptor, &error)`；成功才继续，失败把错误交回宿主。
5. 句柄保留到进程结束。若 `install` 失败，句柄也不卸载——它可能已经导出指向自身代码的全局，卸载会留下悬空函数指针。

宿主可执行文件用 CMake 的 `ENABLE_EXPORTS` 导出符号，并以 `$<LINK_LIBRARY:WHOLE_ARCHIVE,bmts_core>` 链接核心库——静态库默认只拉入被引用的成员，整体归档保证模块能用到的所有运行时符号都在宿主里。模块本身**不链接** `bmts_core`，避免进程里出现两份 VM 类型（RTTI 与动态转换会失配）。

iOS 没有运行期加载，模块编进主程序即可：

```cpp
#include "platform/static_modules.h"

static const bmts::NativeModuleDescriptor kMathDescriptor{
    "mathx", "1.0.0", &initialize, &installMathx};
BMTS_STATIC_NATIVE_MODULE(&kMathDescriptor);
```

宿主启动时调用一次：

```cpp
std::string error;
if (!bmts::registerStaticModules(vm, &error)) {
  // 安装失败，必须在执行脚本前处理
}
```

CLI 的 `run`/`eval`/`debug`/`--debug-serve` 已自动调用。静态表用函数局部静态量持有，跨翻译单元初始化顺序安全。

## 6. CLI 用法

```bash
bmts run --module /path/to/libmathx.so script.ts
bmts run --module a.so --module b.so script.ts   # 可重复
```

加载或安装失败（文件不存在、缺符号、ABI 不匹配、install 失败）在运行脚本前报错并以非零码退出：

```
bmts: cannot load module '/path/libx.so': missing symbol bmts_native_module
bmts: cannot load module '/path/libx.so': module 'x' failed to install
```

## 7. TypeScript 声明

`types/require.d.ts` 声明全局 `require(name: string): any`；`types/mathx.d.ts` 是示例模块的声明文件。模块作者可以照抄这个形态，在发布二进制的同时发布 `.d.ts`：

```ts
declare module "mathx" {
  export function gcd(a: number, b: number): number;
  export const version: string;
}
```

## 8. 测试覆盖

- `tests/test_module.cpp`：注册与缓存、未注册名字、非字符串参数、`init` 主动抛错、`init` 静默失败、压力 GC、静态注册；`install` 在注册时执行且只执行一次、安装全局与原生方法、纯安装模块的 `require`、安装失败/抛错的错误传播、同名不同 install 的冲突拒绝、install 中注册依赖插件、静态 install 在脚本前生效。
- `plugins/stdlib/math.cpp`：第一方标准库插件；`test_vm` 与 CLI 通过 `registerStaticModules` 注册后继续覆盖全部 Math 行为，验证迁移没有改变语义。
- `cli.run_native_module`：真实构建 `MODULE` 动态库（`tests/native/mathx_module.cpp`），同时验证 `install` 注入的全局 `mathxInfo` 与 `require("mathx")` 导出。
- `cli.run_native_module_missing`：路径不存在时必须在执行脚本前失败。

`mathx` 模块在安装期提供 `mathxInfo.version` 与 `mathxInfo.double(x)`，导出 `gcd(a, b)`、`clamp(value, low, high)` 与 `version`；CLI 夹具输出 `1.0.0 / 8 / 6 / 10 / 1.0.0 / 21`。

## 9. 限制

- 原生模块不做路径解析、自动查找或热重载；模块表只按名字索引。源码模块的路径解析与循环依赖见 [docs/12-source-modules.md](12-source-modules.md)。
- 模块只卸载于进程退出；没有 `unload`，避免悬空函数指针。
- `install` 只能使用 VM 服务面，不能回调脚本函数；此时还没有调用帧。`init` 中回调脚本函数同样属于未支持用法。
- 安装期定义的全局无法回滚；失败后宿主应立即中止，不能继续执行脚本。
- Windows 的动态库需要导入库（`__declspec(dllexport)` + `.lib`）才能解析宿主符号；在补齐共享核心库方案前，Windows 建议用静态注册。
- Android 走与 Linux 相同的 `dlopen` 路径，但本机没有交叉编译环境，未在本仓库验证；iOS 与 Android 构建需在对应工具链下另行验证。
