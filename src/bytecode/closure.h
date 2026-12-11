#pragma once

#include <utility>
#include <vector>

#include "bytecode/bytecode.h"
#include "runtime/object.h"
#include "runtime/value.h"

namespace bmts {

// 被闭包捕获的变量必须比栈帧活得久，因此槽位里放的不是 Value，而是一个
// 堆上 cell；闭包持有 cell 指针，外层函数返回后变量仍然可达。
class GcCell final : public GcObject {
 public:
  explicit GcCell(Value initial) : value(std::move(initial)) {}

  void trace(GcVisitor& visitor) const override;

  Value value;
};

// 运行期函数值：指向模块内的 FunctionProto（所属模块必须比闭包活得久），
// 并持有捕获到的 cell。闭包本身也是 GC 对象；module 用于在执行帧里找到
// 常量表与其它函数原型（多模块时不能用 VM 的「当前模块」）。
class GcClosure final : public GcRecord {
 public:
  GcClosure(const BytecodeModule* module, const FunctionProto* function,
            std::vector<GcCell*> upvalues, GcRecord* prototype = nullptr)
      : GcRecord(prototype),
        module(module),
        function(function),
        upvalues(std::move(upvalues)) {}

  void trace(GcVisitor& visitor) const override;

  const BytecodeModule* module = nullptr;
  const FunctionProto* function = nullptr;
  std::vector<GcCell*> upvalues;
  // 类方法的 home object：实例方法/构造器是类原型，静态方法/类本身是构造器。
  // super 查找从它的原型开始；普通函数为 null。
  GcRecord* homeObject = nullptr;
};

}  // namespace bmts
