#pragma once

#include <cstdint>
#include <string_view>
#include "runtime/value.h"
#include "vm/native.h"

namespace bmts {

class GcRecord;
class Vm;

// 请求模块时的语义：import 得到 ESM 命名空间；require 得到 CJS 的
// module.exports（对 ESM 源码仍是命名空间）。原生模块在 require 下
// 保持原有导出对象，在 import 下包装为带 default 的命名空间。
enum class ModuleLoadMode : std::uint8_t { Import, Require };

// 源码模块加载器（宿主侧）：解析说明符、读文件、编译并执行。
// 解释器核心只依赖这个接口，不接触文件系统；没有安装宿主时，未知模块
// 直接报错。referrer 是发起请求的模块路径（用于相对路径与 node_modules
// 查找），为空表示来自全局 require。
class ModuleHost {
 public:
  virtual ~ModuleHost() = default;
  // 成功时写入 result；失败时应先调用 vm.throwError 系列说明原因。
  // referrer 是宿主路径（UTF-8），因此用窄字符串传递。
  virtual bool loadModule(Vm& vm, std::u16string_view specifier,
                          std::string_view referrer, ModuleLoadMode mode,
                          Value& result) = 0;
};

// 原生模块 ABI 版本。加载器只接受完全一致的版本号：描述符布局、初始化
// 签名一旦变化，旧二进制模块必须在加载阶段被拒绝，而不是在运行期错位。
// v2 在描述符末尾加入 install 钩子，因此与 v1 二进制不兼容。
inline constexpr std::uint32_t kNativeModuleAbiVersion = 2;

// 模块安装：在脚本执行前把全局对象、原型方法或宿主能力装进 VM。
// 这是标准库、平台插件与三方包共用的启动入口；不依赖 require，因此
// 安装的全局在第一条脚本指令前就可见。返回 false 表示失败，可先调用
// vm.throwError 系列说明原因。每个模块名在同一 VM 中最多安装一次。
using NativeModuleInstall = bool (*)(Vm& vm);

// 模块初始化：把导出写进 exports（模块的命名空间对象）。
// 返回 false 表示失败，实现应当已经通过 vm.throwError 系列抛出异常；
// 若没有抛出，require 会补一个通用 Error。初始化只在首次 require 时执行。
// 纯全局插件可以把 init 设为 null，此时 require 得到空命名空间。
using NativeModuleInit = bool (*)(Vm& vm, GcRecord* exports);

// 模块描述符：是加载器与 VM 之间唯一的数据契约。
// 桌面平台由 loader 从动态库符号取得；iOS 等禁止运行期加载的平台改为
// 编译期静态注册（见 platform/static_modules.h），两者进入 VM 后完全同构。
// install 与 init 至少有一个非空；前者管启动期全局，后者管按需命名空间。
struct NativeModuleDescriptor {
  const char* name;                    // require("<name>") 使用的模块名
  const char* version;                 // 模块自身版本，供作者导出
  NativeModuleInit init = nullptr;     // 首次 require 时执行
  NativeModuleInstall install = nullptr;  // 注册时立即执行一次
};

// 模块二进制约定的导出符号（C 链接，避免 C++ 名字改编）：
//   BMTS_MODULE_EXPORT std::uint32_t bmts_native_module_abi();
//   BMTS_MODULE_EXPORT const bmts::NativeModuleDescriptor* bmts_native_module();
#if defined(_WIN32)
#define BMTS_MODULE_EXPORT extern "C" __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define BMTS_MODULE_EXPORT extern "C" __attribute__((visibility("default")))
#else
#define BMTS_MODULE_EXPORT extern "C"
#endif

// 模块作者使用的导出辅助：函数与值都定义为可枚举、可写、可配置，
// 与普通对象字面量的属性形态一致。失败通常意味着 exports 为 null。
bool defineModuleFunction(Vm& vm, GcRecord* exports, std::u16string_view name,
                          NativeFn function);
bool defineModuleValue(GcRecord* exports, std::u16string_view name, const Value& value);

}  // namespace bmts
