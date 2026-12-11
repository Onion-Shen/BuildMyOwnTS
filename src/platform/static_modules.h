#pragma once

#include <string>

#include "vm/module.h"

namespace bmts {

class Vm;

// 静态模块表：给禁止运行期动态加载的平台（iOS）以及「编译进主程序」的
// 场景使用。注册发生在静态初始化期，真正进入 VM 由宿主调用
// registerStaticModules；两者都不依赖操作系统 API。
void addStaticModule(const NativeModuleDescriptor* descriptor);
// 逐个注册并执行 install；首个失败即停止，错误写入 error（若提供）。
[[nodiscard]] bool registerStaticModules(Vm& vm, std::string* error = nullptr);

}  // namespace bmts

#define BMTS_DETAIL_CAT_(a, b) a##b
#define BMTS_DETAIL_CAT(a, b) BMTS_DETAIL_CAT_(a, b)

// 在模块实现所在的翻译单元里静态注册。因为表用函数局部静态量持有，
// 跨翻译单元的初始化顺序不会造成问题。
#define BMTS_STATIC_NATIVE_MODULE(descriptorPtr)                                  \
  [[maybe_unused]] static const bool BMTS_DETAIL_CAT(bmts_static_module_, __LINE__) = \
      (::bmts::addStaticModule(descriptorPtr), true)
