#include <cmath>
#include <cstdint>
#include <vector>

#include "runtime/conversions.h"
#include "vm/module.h"
#include "vm/vm.h"

// 测试用原生模块：演示最小可用的模块实现形态。
// 它不链接 bmts_core，符号在 dlopen 时从宿主可执行文件解析，
// 因此进程里只有一份 VM 实现（两侧类型与 RTTI 完全一致）。

namespace {

using bmts::Value;

double nonNegativeInteger(const Value& value) {
  const double number = bmts::toNumber(value);
  if (!std::isfinite(number)) {
    return 0.0;
  }
  return std::trunc(std::fabs(number));
}

bool gcd(bmts::Vm&, const Value&, std::vector<Value>& args, Value& result) {
  double left = nonNegativeInteger(args.size() > 0 ? args[0] : Value::undefined());
  double right = nonNegativeInteger(args.size() > 1 ? args[1] : Value::undefined());
  while (right != 0.0) {
    const double remainder = std::fmod(left, right);
    left = right;
    right = remainder;
  }
  result = Value::number(left);
  return true;
}

bool clamp(bmts::Vm& vm, const Value&, std::vector<Value>& args, Value& result) {
  if (args.size() < 3) {
    return vm.throwTypeError(u"clamp expects (value, low, high)");
  }
  const double value = bmts::toNumber(args[0]);
  double low = bmts::toNumber(args[1]);
  double high = bmts::toNumber(args[2]);
  if (low > high) {
    const double swap = low;
    low = high;
    high = swap;
  }
  result = Value::number(value < low ? low : (value > high ? high : value));
  return true;
}

bool initialize(bmts::Vm& vm, bmts::GcRecord* exports) {
  bmts::defineModuleFunction(vm, exports, u"gcd", gcd);
  bmts::defineModuleFunction(vm, exports, u"clamp", clamp);
  bmts::defineModuleValue(exports, u"version", vm.makeString(u"1.0.0"));
  return true;
}

bool doubleValue(bmts::Vm&, const Value&, std::vector<Value>& args, Value& result) {
  const Value value = args.empty() ? Value::undefined() : args[0];
  result = Value::number(bmts::toNumber(value) * 2.0);
  return true;
}

// 启动期安装：演示插件在不被 require 的情况下也能向全局注入命名空间。
bool install(bmts::Vm& vm) {
  bmts::GcRecord* info = vm.makeObject();
  return vm.defineProperty(info, u"version", vm.makeString(u"1.0.0")) &&
         vm.defineProperty(info, u"double", vm.makeNative(u"double", doubleValue)) &&
         vm.defineGlobal(u"mathxInfo", Value::object(info));
}

}  // namespace

BMTS_MODULE_EXPORT std::uint32_t bmts_native_module_abi() {
  return bmts::kNativeModuleAbiVersion;
}

BMTS_MODULE_EXPORT const bmts::NativeModuleDescriptor* bmts_native_module() {
  static const bmts::NativeModuleDescriptor descriptor{"mathx", "1.0.0", &initialize,
                                                       &install};
  return &descriptor;
}
