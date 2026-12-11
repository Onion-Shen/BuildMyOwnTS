#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <vector>

#include "platform/static_modules.h"
#include "runtime/conversions.h"
#include "vm/vm.h"

// 第一个标准库插件：Math 不再是核内内置，而是通过 install 钩子注入。
// 它只依赖 Vm 的服务面（makeObject/defineProperty/defineGlobal/makeNative），
// 因此可以被静态链接、动态加载，或在宿主启动时按需注册。

namespace {

using bmts::Value;

Value argument(const std::vector<Value>& args, std::size_t index) {
  return index < args.size() ? args[index] : Value::undefined();
}

bool mathFloor(bmts::Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = Value::number(std::floor(bmts::toNumber(argument(args, 0))));
  return true;
}

bool mathCeil(bmts::Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = Value::number(std::ceil(bmts::toNumber(argument(args, 0))));
  return true;
}

bool mathRound(bmts::Vm&, const Value&, std::vector<Value>& args, Value& result) {
  const double value = bmts::toNumber(argument(args, 0));
  result = Value::number(std::floor(value + 0.5));
  return true;
}

bool mathTrunc(bmts::Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = Value::number(std::trunc(bmts::toNumber(argument(args, 0))));
  return true;
}

bool mathAbs(bmts::Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = Value::number(std::fabs(bmts::toNumber(argument(args, 0))));
  return true;
}

bool mathSqrt(bmts::Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = Value::number(std::sqrt(bmts::toNumber(argument(args, 0))));
  return true;
}

bool mathPow(bmts::Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = Value::number(std::pow(bmts::toNumber(argument(args, 0)),
                                  bmts::toNumber(argument(args, 1))));
  return true;
}

bool mathMax(bmts::Vm&, const Value&, std::vector<Value>& args, Value& result) {
  double best = -std::numeric_limits<double>::infinity();
  for (const Value& value : args) {
    const double number = bmts::toNumber(value);
    if (std::isnan(number)) {
      best = number;
      break;
    }
    best = std::max(best, number);
  }
  result = Value::number(best);
  return true;
}

bool mathMin(bmts::Vm&, const Value&, std::vector<Value>& args, Value& result) {
  double best = std::numeric_limits<double>::infinity();
  for (const Value& value : args) {
    const double number = bmts::toNumber(value);
    if (std::isnan(number)) {
      best = number;
      break;
    }
    best = std::min(best, number);
  }
  result = Value::number(best);
  return true;
}

bool mathSign(bmts::Vm&, const Value&, std::vector<Value>& args, Value& result) {
  const double value = bmts::toNumber(argument(args, 0));
  if (std::isnan(value) || value == 0.0) {
    result = Value::number(value);
  } else {
    result = Value::number(value < 0.0 ? -1.0 : 1.0);
  }
  return true;
}

bool mathLog(bmts::Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = Value::number(std::log(bmts::toNumber(argument(args, 0))));
  return true;
}

bool mathExp(bmts::Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = Value::number(std::exp(bmts::toNumber(argument(args, 0))));
  return true;
}

bool mathHypot(bmts::Vm&, const Value&, std::vector<Value>& args, Value& result) {
  double sum = 0.0;
  for (const Value& value : args) {
    const double number = bmts::toNumber(value);
    sum += number * number;
  }
  result = Value::number(std::sqrt(sum));
  return true;
}

bool mathRandom(bmts::Vm&, const Value&, std::vector<Value>&, Value& result) {
  result = Value::number(static_cast<double>(std::rand()) /
                         (static_cast<double>(RAND_MAX) + 1.0));
  return true;
}

bool installMath(bmts::Vm& vm) {
  bmts::GcRecord* math = vm.makeObject();
  const auto define = [&vm, math](std::u16string_view name, bmts::NativeFn function) {
    return vm.defineProperty(math, name, vm.makeNative(name, function));
  };
  if (!vm.defineProperty(math, u"PI", Value::number(std::acos(-1.0))) ||
      !vm.defineProperty(math, u"E", Value::number(std::exp(1.0))) ||
      !define(u"floor", mathFloor) || !define(u"ceil", mathCeil) ||
      !define(u"round", mathRound) || !define(u"trunc", mathTrunc) ||
      !define(u"abs", mathAbs) || !define(u"sqrt", mathSqrt) ||
      !define(u"pow", mathPow) || !define(u"max", mathMax) ||
      !define(u"min", mathMin) || !define(u"sign", mathSign) ||
      !define(u"log", mathLog) || !define(u"exp", mathExp) ||
      !define(u"hypot", mathHypot) || !define(u"random", mathRandom)) {
    return false;
  }
  return vm.defineGlobal(u"Math", Value::object(math));
}

const bmts::NativeModuleDescriptor kMathDescriptor{"stdlib.math", "1.0.0", nullptr,
                                                   &installMath};

}  // namespace

BMTS_STATIC_NATIVE_MODULE(&kMathDescriptor);
