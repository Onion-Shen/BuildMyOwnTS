#pragma once

#include <string>
#include <utility>
#include <vector>

#include "runtime/object.h"

namespace bmts {

class Vm;

// 原生函数：内置库与扩展模块共享的调用入口。回调沿用 VM 的调用约定：
// self 是方法接收者（普通调用为 undefined），args 按值传入；返回 false
// 表示已经抛出异常（可能被调用方捕获，也可能已经未捕获地终止执行）。
using NativeFn = bool (*)(Vm& vm, const Value& self, std::vector<Value>& args,
                          Value& result);

// 原生函数也是 GcRecord：可以有属性（如 Math.max），构造器还带 prototype，
// 因此 instanceof 与 new 不需要为它单开一条路径。
class GcNativeFunction final : public GcRecord {
 public:
  GcNativeFunction(std::u16string name, NativeFn function, GcRecord* prototype = nullptr)
      : GcRecord(prototype), name(std::move(name)), function(function) {}

  std::u16string name;
  NativeFn function = nullptr;
};

}  // namespace bmts
