#include "vm/vm.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bytecode/closure.h"
#include "runtime/conversions.h"
#include "runtime/object.h"
#include "runtime/string.h"
#include "runtime/utf16.h"

namespace bmts {
namespace {

constexpr std::size_t kMaxStringLength = 1u << 24;

// Symbol.iterator 的字符串近似键；与 VM 的迭代协议保持一致。
constexpr std::u16string_view kIteratorKey = u"@@iterator";

void defineData(GcRecord* target, std::u16string_view key, Value value,
                bool enumerable = false, bool writable = true,
                bool configurable = true) {
  Property property;
  property.value = std::move(value);
  property.enumerable = enumerable;
  property.writable = writable;
  property.configurable = configurable;
  target->defineOwnProperty(std::u16string(key), std::move(property));
}

void defineMethod(Vm& vm, GcRecord* target, std::u16string_view key, NativeFn function) {
  defineData(target, key, vm.makeNative(key, function), false);
}

Value argument(const std::vector<Value>& args, std::size_t index) {
  return index < args.size() ? args[index] : Value::undefined();
}

std::u16string asciiToUtf16(std::string_view text) {
  return std::u16string(text.begin(), text.end());
}

double integerArgument(const std::vector<Value>& args, std::size_t index,
                       double fallback) {
  if (index >= args.size() || args[index].isUndefined()) {
    return fallback;
  }
  const double value = toNumber(args[index]);
  if (std::isnan(value)) {
    return 0.0;
  }
  return std::trunc(value);
}

bool appendValue(Vm& vm, const Value& array, const Value& value) {
  auto* target = array.isObject() ? dynamic_cast<GcArray*>(array.asObject()) : nullptr;
  if (target == nullptr || !target->append(value)) {
    return vm.throwRangeError(u"array length exceeds limit");
  }
  return true;
}

std::size_t arrayLength(const Value& array) {
  auto* target = array.isObject() ? dynamic_cast<GcArray*>(array.asObject()) : nullptr;
  return target != nullptr ? target->length() : 0;
}

bool isTrimSpace(char16_t unit) {
  return unit == u' ' || unit == u'\t' || unit == u'\n' || unit == u'\r' ||
         unit == u'\v' || unit == u'\f' || unit == u'\u00A0' || unit == u'\uFEFF';
}

std::u16string trimmed(std::u16string_view text, bool left = true, bool right = true) {
  std::size_t begin = 0;
  std::size_t end = text.size();
  if (left) {
    while (begin < end && isTrimSpace(text[begin])) {
      ++begin;
    }
  }
  if (right) {
    while (end > begin && isTrimSpace(text[end - 1])) {
      --end;
    }
  }
  return std::u16string(text.substr(begin, end - begin));
}

std::size_t normalizeIndex(double raw, std::size_t length) {
  double index = std::isnan(raw) ? 0.0 : std::trunc(raw);
  if (index < 0.0) {
    index += static_cast<double>(length);
  }
  if (index < 0.0) {
    return 0;
  }
  if (index > static_cast<double>(length)) {
    return length;
  }
  return static_cast<std::size_t>(index);
}

int digitValue(char16_t unit) {
  if (unit >= u'0' && unit <= u'9') {
    return static_cast<int>(unit - u'0');
  }
  if (unit >= u'a' && unit <= u'z') {
    return static_cast<int>(unit - u'a') + 10;
  }
  if (unit >= u'A' && unit <= u'Z') {
    return static_cast<int>(unit - u'A') + 10;
  }
  return -1;
}

char16_t digitChar(int digit) {
  if (digit < 10) {
    return static_cast<char16_t>(u'0' + digit);
  }
  return static_cast<char16_t>(u'a' + (digit - 10));
}

bool arrayLikeLength(Vm& vm, const Value& self, std::size_t& out) {
  Value raw;
  if (!vm.getProperty(self, u"length", raw)) {
    return false;
  }
  const double length = toNumber(raw);
  if (std::isnan(length) || length <= 0.0) {
    out = 0;
    return true;
  }
  const double whole = std::floor(length);
  out = whole >= static_cast<double>(kMaxArrayLength)
            ? kMaxArrayLength
            : static_cast<std::size_t>(whole);
  return true;
}

bool arrayLikeGet(Vm& vm, const Value& self, std::size_t index, Value& out) {
  return vm.getProperty(self, arrayIndexKey(index), out);
}

bool isCallable(const Value& value) {
  // 与 VM 的可调用判断保持一致；这里只需要区分对象是否有 [[Call]]。
  return value.isObject();
}

// 简化 ToPrimitive(string)：对象优先调用自己的 toString。
// Error 因此得到 "Name: message"；没有 toString 的对象退回 "[object Object]"。
bool displayString(Vm& vm, const Value& value, std::u16string& out) {
  if (value.isObject()) {
    Value method;
    if (!vm.getProperty(value, u"toString", method)) {
      return false;
    }
    if (isCallable(method)) {
      Value text;
      if (!vm.callValue(method, value, {}, text)) {
        return false;
      }
      out = text.isString() ? std::u16string(text.asString()->view()) : toString(text);
      return true;
    }
  }
  out = toString(value);
  return true;
}

// ------------------------------------------------------------------ console

bool consoleLog(Vm& vm, const Value&, std::vector<Value>& args, Value& result) {
  std::string line;
  for (std::size_t index = 0; index < args.size(); ++index) {
    if (index > 0) {
      line += ' ';
    }
    std::u16string text;
    if (!displayString(vm, args[index], text)) {
      return false;
    }
    line += encodeUtf8(text);
  }
  line += '\n';
  vm.writeOutput(line);
  result = Value::undefined();
  return true;
}

// ------------------------------------------------------------------- Object

bool objectKeys(Vm& vm, const Value&, std::vector<Value>& args, Value& result) {
  const Value source = argument(args, 0);
  const Value keys = vm.makeArray();
  if (source.isString()) {
    const GcString* text = source.asString();
    for (std::size_t index = 0; index < text->length(); ++index) {
      if (!appendValue(vm, keys, vm.makeString(arrayIndexKey(index)))) {
        return false;
      }
    }
    result = keys;
    return true;
  }
  if (source.isObject()) {
    auto* record = dynamic_cast<GcRecord*>(source.asObject());
    if (record != nullptr) {
      for (const std::u16string& key : record->ownEnumerableKeys()) {
        if (!appendValue(vm, keys, vm.makeString(key))) {
          return false;
        }
      }
    }
  }
  result = keys;
  return true;
}

bool objectAssign(Vm& vm, const Value&, std::vector<Value>& args, Value& result) {
  const Value target = argument(args, 0);
  if (!target.isObject()) {
    return vm.throwTypeError(u"cannot convert undefined or null to object");
  }
  for (std::size_t index = 1; index < args.size(); ++index) {
    const Value source = args[index];
    if (source.isString()) {
      const GcString* text = source.asString();
      for (std::size_t position = 0; position < text->length(); ++position) {
        const Value value = vm.makeString(std::u16string(1, text->codeUnitAt(position)));
        if (!vm.setProperty(target, arrayIndexKey(position), value)) {
          return false;
        }
      }
      continue;
    }
    if (!source.isObject()) {
      continue;
    }
    auto* record = dynamic_cast<GcRecord*>(source.asObject());
    if (record == nullptr) {
      continue;
    }
    for (const std::u16string& key : record->ownEnumerableKeys()) {
      Value value;
      if (!vm.getProperty(source, key, value)) {
        return false;
      }
      if (!vm.setProperty(target, key, value)) {
        return false;
      }
    }
  }
  result = target;
  return true;
}

bool objectCreate(Vm& vm, const Value&, std::vector<Value>& args, Value& result) {
  const Value prototype = argument(args, 0);
  if (!prototype.isObject() && !prototype.isNull()) {
    return vm.throwTypeError(u"object prototype may only be an object or null");
  }
  GcRecord* prototypeRecord =
      prototype.isObject() ? dynamic_cast<GcRecord*>(prototype.asObject()) : nullptr;
  result = Value::object(vm.heap().make<GcRecord>(prototypeRecord));
  return true;
}

bool objectGetPrototypeOf(Vm& vm, const Value&, std::vector<Value>& args,
                          Value& result) {
  GcRecord* prototype = vm.prototypeFor(argument(args, 0));
  result = prototype != nullptr ? Value::object(prototype) : Value::null();
  return true;
}

bool objectHasOwnProperty(Vm& vm, const Value& self, std::vector<Value>& args,
                          Value& result) {
  const std::u16string key = toString(argument(args, 0));
  if (!self.isObject()) {
    return vm.throwTypeError(u"Object.prototype.hasOwnProperty called on non-object");
  }
  auto* record = dynamic_cast<GcRecord*>(self.asObject());
  const bool own = record != nullptr && record->getOwnProperty(key).has_value();
  result = Value::boolean(own);
  return true;
}

// -------------------------------------------------------------------- Array

bool arrayIsArray(Vm&, const Value&, std::vector<Value>& args, Value& result) {
  const Value source = argument(args, 0);
  result = Value::boolean(source.isObject() &&
                          dynamic_cast<GcArray*>(source.asObject()) != nullptr);
  return true;
}

bool arrayFrom(Vm& vm, const Value&, std::vector<Value>& args, Value& result) {
  const Value source = argument(args, 0);
  std::vector<Value> values;
  if (!vm.iterateToArray(source, values)) {
    return false;
  }
  const Value array = vm.makeArray();
  for (const Value& value : values) {
    if (!appendValue(vm, array, value)) {
      return false;
    }
  }
  result = array;
  return true;
}

bool arrayConstructor(Vm& vm, const Value&, std::vector<Value>& args, Value& result) {
  if (args.size() == 1 && args[0].isNumber()) {
    const double raw = args[0].asNumber();
    if (!(raw >= 0.0 && raw <= 4294967295.0) ||
        raw != std::trunc(raw)) {
      return vm.throwRangeError(u"invalid array length");
    }
    if (raw > static_cast<double>(kMaxArrayLength)) {
      return vm.throwRangeError(u"array length exceeds limit");
    }
    const Value array = vm.makeArray();
    Property length;
    length.value = Value::number(raw);
    length.enumerable = false;
    length.writable = true;
    length.configurable = false;
    auto* record = dynamic_cast<GcArray*>(array.asObject());
    if (record == nullptr || !record->defineOwnProperty(u"length", std::move(length))) {
      return vm.throwRangeError(u"invalid array length");
    }
    result = array;
    return true;
  }
  const Value array = vm.makeArray();
  for (const Value& value : args) {
    if (!appendValue(vm, array, value)) {
      return false;
    }
  }
  result = array;
  return true;
}

bool requireReceiverArray(Vm& vm, const Value& self) {
  if (!self.isObject()) {
    return vm.throwTypeError(u"Array method called on non-object");
  }
  return true;
}

bool arrayPush(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  auto* array = dynamic_cast<GcArray*>(self.asObject());
  if (array != nullptr) {
    for (const Value& value : args) {
      if (!array->append(value)) {
        return vm.throwRangeError(u"array length exceeds limit");
      }
    }
    result = Value::number(static_cast<double>(array->length()));
    return true;
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  for (const Value& value : args) {
    if (!vm.setProperty(self, arrayIndexKey(length), value)) {
      return false;
    }
    ++length;
  }
  if (!vm.setProperty(self, u"length", Value::number(static_cast<double>(length)))) {
    return false;
  }
  result = Value::number(static_cast<double>(length));
  return true;
}

bool arrayPop(Vm& vm, const Value& self, std::vector<Value>&, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  if (length == 0) {
    if (!vm.setProperty(self, u"length", Value::number(0.0))) {
      return false;
    }
    result = Value::undefined();
    return true;
  }
  Value value;
  if (!arrayLikeGet(vm, self, length - 1, value)) {
    return false;
  }
  if (!vm.setProperty(self, u"length", Value::number(static_cast<double>(length - 1)))) {
    return false;
  }
  result = value;
  return true;
}

bool arrayJoin(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  const Value separatorArg = argument(args, 0);
  const std::u16string separator =
      separatorArg.isUndefined() ? u"," : toString(separatorArg);
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  std::u16string text;
  for (std::size_t index = 0; index < length; ++index) {
    if (index > 0) {
      text += separator;
    }
    Value value;
    if (!arrayLikeGet(vm, self, index, value)) {
      return false;
    }
    if (!value.isUndefined() && !value.isNull()) {
      std::u16string piece;
      if (!displayString(vm, value, piece)) {
        return false;
      }
      text += piece;
    }
  }
  result = vm.makeString(text);
  return true;
}

bool arraySlice(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  const std::size_t begin =
      normalizeIndex(integerArgument(args, 0, 0.0), length);
  const std::size_t end = args.size() > 1 && !args[1].isUndefined()
                              ? normalizeIndex(toNumber(args[1]), length)
                              : length;
  const Value array = vm.makeArray();
  for (std::size_t index = begin; index < end; ++index) {
    Value value;
    if (!arrayLikeGet(vm, self, index, value)) {
      return false;
    }
    if (!appendValue(vm, array, value)) {
      return false;
    }
  }
  result = array;
  return true;
}

bool arrayIndexOf(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  const Value needle = argument(args, 0);
  const std::size_t begin = normalizeIndex(integerArgument(args, 1, 0.0), length);
  for (std::size_t index = begin; index < length; ++index) {
    Value value;
    if (!arrayLikeGet(vm, self, index, value)) {
      return false;
    }
    if (value.strictEquals(needle)) {
      result = Value::number(static_cast<double>(index));
      return true;
    }
  }
  result = Value::number(-1.0);
  return true;
}

bool arrayIncludes(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  const Value needle = argument(args, 0);
  for (std::size_t index = 0; index < length; ++index) {
    Value value;
    if (!arrayLikeGet(vm, self, index, value)) {
      return false;
    }
    if (value.sameValue(needle)) {
      result = Value::boolean(true);
      return true;
    }
  }
  result = Value::boolean(false);
  return true;
}

bool arrayForEach(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  const Value callback = argument(args, 0);
  if (!isCallable(callback)) {
    return vm.throwTypeError(u"callback is not a function");
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  for (std::size_t index = 0; index < length; ++index) {
    Value value;
    if (!arrayLikeGet(vm, self, index, value)) {
      return false;
    }
    Value ignored;
    if (!vm.callValue(callback, Value::undefined(),
                      {value, Value::number(static_cast<double>(index)), self},
                      ignored)) {
      return false;
    }
  }
  result = Value::undefined();
  return true;
}

bool arrayMap(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  const Value callback = argument(args, 0);
  if (!isCallable(callback)) {
    return vm.throwTypeError(u"callback is not a function");
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  const Value mapped = vm.makeArray();
  for (std::size_t index = 0; index < length; ++index) {
    Value value;
    if (!arrayLikeGet(vm, self, index, value)) {
      return false;
    }
    Value transformed;
    if (!vm.callValue(callback, Value::undefined(),
                      {value, Value::number(static_cast<double>(index)), self},
                      transformed)) {
      return false;
    }
    if (!appendValue(vm, mapped, transformed)) {
      return false;
    }
  }
  result = mapped;
  return true;
}

bool arrayConcat(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  const Value combined = vm.makeArray();
  const auto appendSource = [&vm, &combined](const Value& source) -> bool {
    auto* array = source.isObject() ? dynamic_cast<GcArray*>(source.asObject()) : nullptr;
    if (array == nullptr) {
      return appendValue(vm, combined, source);
    }
    for (std::size_t index = 0; index < array->length(); ++index) {
      if (!appendValue(vm, combined, array->at(index))) {
        return false;
      }
    }
    return true;
  };
  if (!appendSource(self)) {
    return false;
  }
  for (const Value& source : args) {
    if (!appendSource(source)) {
      return false;
    }
  }
  result = combined;
  return true;
}

// 迭代器对象：{ target, index, next }。next 是原生函数，状态存放在对象上，
// 这样自定义迭代器与内置迭代器走同一条协议路径。
bool arrayIteratorNext(Vm& vm, const Value& self, std::vector<Value>&, Value& result) {
  auto* iterator = self.isObject() ? dynamic_cast<GcRecord*>(self.asObject()) : nullptr;
  if (iterator == nullptr) {
    return vm.throwTypeError(u"incompatible iterator receiver");
  }
  const auto target = iterator->lookupProperty(u"target");
  const auto index = iterator->lookupProperty(u"index");
  if (!target.has_value() || !index.has_value() || !index->property.value.isNumber()) {
    return vm.throwTypeError(u"incompatible iterator receiver");
  }
  const std::size_t position =
      static_cast<std::size_t>(index->property.value.asNumber());
  std::size_t length = 0;
  if (!arrayLikeLength(vm, target->property.value, length)) {
    return false;
  }
  auto* step = vm.heap().make<GcRecord>(vm.objectPrototype());
  if (position >= length) {
    defineData(step, u"done", Value::boolean(true), false);
    defineData(step, u"value", Value::undefined(), false);
  } else {
    Value value;
    if (!arrayLikeGet(vm, target->property.value, position, value)) {
      return false;
    }
    defineData(step, u"done", Value::boolean(false), false);
    defineData(step, u"value", value, false);
    defineData(iterator, u"index", Value::number(static_cast<double>(position + 1)),
               false);
  }
  result = Value::object(step);
  return true;
}

bool stringIteratorNext(Vm& vm, const Value& self, std::vector<Value>&, Value& result) {
  auto* iterator = self.isObject() ? dynamic_cast<GcRecord*>(self.asObject()) : nullptr;
  if (iterator == nullptr) {
    return vm.throwTypeError(u"incompatible iterator receiver");
  }
  const auto target = iterator->lookupProperty(u"target");
  const auto index = iterator->lookupProperty(u"index");
  if (!target.has_value() || !index.has_value() || !index->property.value.isNumber() ||
      !target->property.value.isString()) {
    return vm.throwTypeError(u"incompatible iterator receiver");
  }
  const std::u16string_view text = target->property.value.asString()->view();
  std::size_t position = static_cast<std::size_t>(index->property.value.asNumber());
  auto* step = vm.heap().make<GcRecord>(vm.objectPrototype());
  if (position >= text.size()) {
    defineData(step, u"done", Value::boolean(true), false);
    defineData(step, u"value", Value::undefined(), false);
    result = Value::object(step);
    return true;
  }
  std::size_t width = 1;
  const char16_t first = text[position];
  if (isHighSurrogate(first) && position + 1 < text.size() &&
      isLowSurrogate(text[position + 1])) {
    width = 2;
  }
  defineData(step, u"done", Value::boolean(false), false);
  defineData(step, u"value", vm.makeString(text.substr(position, width)), false);
  defineData(iterator, u"index", Value::number(static_cast<double>(position + width)),
             false);
  result = Value::object(step);
  return true;
}

bool createIterator(Vm& vm, const Value& target, NativeFn next, Value& result) {
  auto* iterator = vm.heap().make<GcRecord>(vm.objectPrototype());
  defineData(iterator, u"target", target, false);
  defineData(iterator, u"index", Value::number(0.0), false);
  defineData(iterator, u"next", vm.makeNative(u"next", next), false);
  result = Value::object(iterator);
  return true;
}

bool arrayIteratorFactory(Vm& vm, const Value& self, std::vector<Value>&, Value& result) {
  return createIterator(vm, self, arrayIteratorNext, result);
}

// ------------------------------------------------------------------- String

bool stringIteratorFactory(Vm& vm, const Value& self, std::vector<Value>&,
                           Value& result) {
  return createIterator(vm, self, stringIteratorNext, result);
}

bool requireReceiverString(Vm& vm, const Value& self, const GcString** out) {
  if (!self.isString()) {
    return vm.throwTypeError(u"String method called on non-string");
  }
  *out = self.asString();
  return true;
}

bool stringCharAt(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  const double raw = integerArgument(args, 0, 0.0);
  if (raw < 0.0 || raw >= static_cast<double>(text->length())) {
    result = vm.makeString(u"");
    return true;
  }
  result = vm.makeString(
      std::u16string(1, text->codeUnitAt(static_cast<std::size_t>(raw))));
  return true;
}

bool stringCharCodeAt(Vm& vm, const Value& self, std::vector<Value>& args,
                      Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  const double raw = integerArgument(args, 0, 0.0);
  if (raw < 0.0 || raw >= static_cast<double>(text->length())) {
    result = Value::number(std::numeric_limits<double>::quiet_NaN());
    return true;
  }
  result = Value::number(static_cast<double>(
      text->codeUnitAt(static_cast<std::size_t>(raw))));
  return true;
}

bool stringAt(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  double raw = integerArgument(args, 0, 0.0);
  if (raw < 0.0) {
    raw += static_cast<double>(text->length());
  }
  if (raw < 0.0 || raw >= static_cast<double>(text->length())) {
    result = Value::undefined();
    return true;
  }
  result = vm.makeString(
      std::u16string(1, text->codeUnitAt(static_cast<std::size_t>(raw))));
  return true;
}

bool stringSlice(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  const std::size_t length = text->length();
  const std::size_t begin = normalizeIndex(integerArgument(args, 0, 0.0), length);
  const std::size_t end = args.size() > 1 && !args[1].isUndefined()
                              ? normalizeIndex(toNumber(args[1]), length)
                              : length;
  result = vm.makeString(begin < end ? text->view().substr(begin, end - begin)
                                     : std::u16string_view());
  return true;
}

bool stringSubstring(Vm& vm, const Value& self, std::vector<Value>& args,
                     Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  const std::size_t length = text->length();
  const auto clamp = [length](double raw) -> std::size_t {
    if (std::isnan(raw) || raw <= 0.0) {
      return 0;
    }
    if (raw >= static_cast<double>(length)) {
      return length;
    }
    return static_cast<std::size_t>(std::trunc(raw));
  };
  std::size_t begin = clamp(integerArgument(args, 0, 0.0));
  std::size_t end = args.size() > 1 && !args[1].isUndefined()
                        ? clamp(toNumber(args[1]))
                        : length;
  if (begin > end) {
    std::swap(begin, end);
  }
  result = vm.makeString(text->view().substr(begin, end - begin));
  return true;
}

bool stringIndexOf(Vm& vm, const Value& self, std::vector<Value>& args,
                   Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  const std::u16string needle = toString(argument(args, 0));
  const std::size_t begin =
      normalizeIndex(integerArgument(args, 1, 0.0), text->length());
  const std::size_t found = text->view().find(needle, begin);
  result = Value::number(found == std::u16string_view::npos
                             ? -1.0
                             : static_cast<double>(found));
  return true;
}

bool stringIncludes(Vm& vm, const Value& self, std::vector<Value>& args,
                    Value& result) {
  Value index;
  if (!stringIndexOf(vm, self, args, index)) {
    return false;
  }
  result = Value::boolean(index.asNumber() >= 0.0);
  return true;
}

bool stringStartsWith(Vm& vm, const Value& self, std::vector<Value>& args,
                      Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  const std::u16string needle = toString(argument(args, 0));
  const std::size_t begin =
      normalizeIndex(integerArgument(args, 1, 0.0), text->length());
  result = Value::boolean(text->view().substr(begin).rfind(needle, 0) == 0);
  return true;
}

bool stringEndsWith(Vm& vm, const Value& self, std::vector<Value>& args,
                    Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  const std::u16string needle = toString(argument(args, 0));
  const std::size_t end = args.size() > 1 && !args[1].isUndefined()
                              ? normalizeIndex(toNumber(args[1]), text->length())
                              : text->length();
  const std::u16string_view prefix = text->view().substr(0, end);
  result = Value::boolean(needle.size() <= prefix.size() &&
                          prefix.substr(prefix.size() - needle.size()) == needle);
  return true;
}

bool stringToUpperCase(Vm& vm, const Value& self, std::vector<Value>&, Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  std::u16string out(text->view());
  for (char16_t& unit : out) {
    if (unit >= u'a' && unit <= u'z') {
      unit = static_cast<char16_t>(unit - u'a' + u'A');
    }
  }
  result = vm.makeString(out);
  return true;
}

bool stringToLowerCase(Vm& vm, const Value& self, std::vector<Value>&, Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  std::u16string out(text->view());
  for (char16_t& unit : out) {
    if (unit >= u'A' && unit <= u'Z') {
      unit = static_cast<char16_t>(unit - u'A' + u'a');
    }
  }
  result = vm.makeString(out);
  return true;
}

bool stringTrim(Vm& vm, const Value& self, std::vector<Value>&, Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  result = vm.makeString(trimmed(text->view()));
  return true;
}

bool stringSplit(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  const Value separatorArg = argument(args, 0);
  const double rawLimit = integerArgument(args, 1, 4294967295.0);
  const std::size_t limit = rawLimit <= 0.0
                                ? 0
                                : (rawLimit >= static_cast<double>(kMaxArrayLength)
                                       ? kMaxArrayLength
                                       : static_cast<std::size_t>(rawLimit));
  const Value parts = vm.makeArray();
  if (limit == 0) {
    result = parts;
    return true;
  }
  if (separatorArg.isUndefined()) {
    if (!appendValue(vm, parts, self)) {
      return false;
    }
    result = parts;
    return true;
  }
  const std::u16string separator = toString(separatorArg);
  if (separator.empty()) {
    for (std::size_t index = 0;
         index < text->length() && arrayLength(parts) < limit; ++index) {
      if (!appendValue(vm, parts,
                       vm.makeString(std::u16string(1, text->codeUnitAt(index))))) {
        return false;
      }
    }
    result = parts;
    return true;
  }
  std::size_t start = 0;
  for (;;) {
    if (arrayLength(parts) >= limit) {
      break;
    }
    const std::size_t found = text->view().find(separator, start);
    if (found == std::u16string_view::npos) {
      if (!appendValue(vm, parts,
                       vm.makeString(text->view().substr(start)))) {
        return false;
      }
      break;
    }
    if (!appendValue(vm, parts,
                     vm.makeString(text->view().substr(start, found - start)))) {
      return false;
    }
    start = found + separator.size();
  }
  result = parts;
  return true;
}

bool stringConcat(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  std::u16string out(text->view());
  for (const Value& value : args) {
    out += toString(value);
  }
  result = vm.makeString(out);
  return true;
}

bool stringRepeat(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  const double raw = integerArgument(args, 0, 0.0);
  if (raw < 0.0 || std::isinf(raw)) {
    return vm.throwRangeError(u"invalid count value");
  }
  const std::size_t count =
      raw > static_cast<double>(kMaxStringLength)
          ? kMaxStringLength + 1
          : static_cast<std::size_t>(raw);
  if (count != 0 && text->length() > kMaxStringLength / count) {
    return vm.throwRangeError(u"string length exceeds limit");
  }
  std::u16string out;
  out.reserve(text->length() * count);
  for (std::size_t index = 0; index < count; ++index) {
    out += text->view();
  }
  result = vm.makeString(out);
  return true;
}

// ------------------------------------------------------------------- Number

bool numberToStringMethod(Vm& vm, const Value& self, std::vector<Value>& args,
                          Value& result) {
  if (!self.isNumber()) {
    return vm.throwTypeError(u"Number method called on non-number");
  }
  double radix = integerArgument(args, 0, 10.0);
  if (radix == 10.0) {
    result = vm.makeString(asciiToUtf16(numberToString(self.asNumber())));
    return true;
  }
  if (!(radix >= 2.0 && radix <= 36.0)) {
    return vm.throwRangeError(u"radix must be between 2 and 36");
  }
  const double number = self.asNumber();
  if (!std::isfinite(number)) {
    result = vm.makeString(asciiToUtf16(numberToString(number)));
    return true;
  }
  const int base = static_cast<int>(std::trunc(radix));
  const bool negative = number < 0.0;
  double whole = std::floor(std::fabs(number));
  std::u16string digits;
  if (whole == 0.0) {
    digits.push_back(u'0');
  }
  while (whole >= 1.0) {
    const double remainder = std::fmod(whole, static_cast<double>(base));
    digits.insert(digits.begin(), digitChar(static_cast<int>(remainder)));
    whole = std::floor(whole / static_cast<double>(base));
  }
  if (negative) {
    digits.insert(digits.begin(), u'-');
  }
  result = vm.makeString(digits);
  return true;
}

bool numberToFixed(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!self.isNumber()) {
    return vm.throwTypeError(u"Number method called on non-number");
  }
  const double raw = integerArgument(args, 0, 0.0);
  if (raw < 0.0 || raw > 100.0) {
    return vm.throwRangeError(u"digits must be between 0 and 100");
  }
  std::ostringstream out;
  out << std::fixed << std::setprecision(static_cast<int>(raw)) << self.asNumber();
  result = vm.makeString(asciiToUtf16(out.str()));
  return true;
}

bool numberValueOf(Vm& vm, const Value& self, std::vector<Value>&, Value& result) {
  if (!self.isNumber()) {
    return vm.throwTypeError(u"Number method called on non-number");
  }
  result = self;
  return true;
}

bool booleanToStringMethod(Vm& vm, const Value& self, std::vector<Value>&,
                           Value& result) {
  if (!self.isBoolean()) {
    return vm.throwTypeError(u"Boolean method called on non-boolean");
  }
  result = vm.makeString(self.asBoolean() ? u"true" : u"false");
  return true;
}

bool booleanValueOf(Vm& vm, const Value& self, std::vector<Value>&, Value& result) {
  if (!self.isBoolean()) {
    return vm.throwTypeError(u"Boolean method called on non-boolean");
  }
  result = self;
  return true;
}

// ---------------------------------------------------------------- Error

bool errorToString(Vm& vm, const Value& self, std::vector<Value>&, Value& result) {
  std::u16string name;
  std::u16string message;
  Value part;
  if (!vm.getProperty(self, u"name", part)) {
    return false;
  }
  if (part.isString()) {
    name = std::u16string(part.asString()->view());
  } else if (!part.isUndefined()) {
    name = toString(part);
  }
  if (!vm.getProperty(self, u"message", part)) {
    return false;
  }
  if (part.isString()) {
    message = std::u16string(part.asString()->view());
  } else if (!part.isUndefined()) {
    message = toString(part);
  }
  if (name.empty()) {
    result = vm.makeString(message);
  } else if (message.empty()) {
    result = vm.makeString(name);
  } else {
    result = vm.makeString(name + u": " + message);
  }
  return true;
}

// ---------------------------------------------------------------- Function

bool functionCall(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  std::vector<Value> rest;
  for (std::size_t index = 1; index < args.size(); ++index) {
    rest.push_back(args[index]);
  }
  return vm.callValue(self, argument(args, 0), std::move(rest), result);
}

bool functionApply(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  const Value list = argument(args, 1);
  std::vector<Value> rest;
  if (list.isObject()) {
    std::size_t length = 0;
    if (!arrayLikeLength(vm, list, length)) {
      return false;
    }
    for (std::size_t index = 0; index < length; ++index) {
      Value value;
      if (!arrayLikeGet(vm, list, index, value)) {
        return false;
      }
      rest.push_back(value);
    }
  }
  return vm.callValue(self, argument(args, 0), std::move(rest), result);
}

// -------------------------------------------------------------- 转换函数

// require(name)：先查原生模块，再由宿主加载器解析源码模块。模块名必须是
// 字符串，不做隐式转换；加载与缓存语义由 Vm::importModule 决定。
bool globalRequire(Vm& vm, const Value&, std::vector<Value>& args, Value& result) {
  if (args.empty() || !args[0].isString()) {
    return vm.throwTypeError(u"require expects a module name string");
  }
  return vm.importModule(args[0].asString()->view(), ModuleLoadMode::Require,
                         vm.currentModuleReferrer(), result);
}

bool globalParseInt(Vm&, const Value&, std::vector<Value>& args, Value& result) {
  if (args.empty()) {
    result = Value::number(std::numeric_limits<double>::quiet_NaN());
    return true;
  }
  const std::u16string text = trimmed(toString(args[0]));
  int radix = 10;
  if (args.size() > 1 && !args[1].isUndefined()) {
    const double raw = std::trunc(toNumber(args[1]));
    if (!std::isnan(raw) && raw >= -2147483648.0 && raw <= 2147483647.0) {
      radix = static_cast<int>(raw);
    }
  }
  std::size_t position = 0;
  bool negative = false;
  if (position < text.size() && (text[position] == u'+' || text[position] == u'-')) {
    negative = text[position] == u'-';
    ++position;
  }
  if ((radix == 0 || radix == 16) && position + 1 < text.size() &&
      text[position] == u'0' && (text[position + 1] == u'x' || text[position + 1] == u'X')) {
    radix = 16;
    position += 2;
  }
  if (radix == 0) {
    radix = 10;
  }
  if (radix < 2 || radix > 36) {
    result = Value::number(std::numeric_limits<double>::quiet_NaN());
    return true;
  }
  double value = 0.0;
  bool any = false;
  for (; position < text.size(); ++position) {
    const int digit = digitValue(text[position]);
    if (digit < 0 || digit >= radix) {
      break;
    }
    value = value * static_cast<double>(radix) + static_cast<double>(digit);
    any = true;
  }
  result = Value::number(any ? (negative ? -value : value)
                             : std::numeric_limits<double>::quiet_NaN());
  return true;
}

bool globalParseFloat(Vm&, const Value&, std::vector<Value>& args, Value& result) {
  const std::u16string text = args.empty() ? std::u16string() : toString(args[0]);
  const std::string ascii = encodeUtf8(text);
  const char* begin = ascii.c_str();
  char* end = nullptr;
  const double value = std::strtod(begin, &end);
  if (end == begin) {
    result = Value::number(std::numeric_limits<double>::quiet_NaN());
  } else {
    result = Value::number(value);
  }
  return true;
}

bool globalIsNaN(Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = Value::boolean(std::isnan(toNumber(argument(args, 0))));
  return true;
}

bool globalIsFinite(Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = Value::boolean(std::isfinite(toNumber(argument(args, 0))));
  return true;
}

bool stringCast(Vm& vm, const Value&, std::vector<Value>& args, Value& result) {
  if (args.empty()) {
    result = vm.makeString(u"");
    return true;
  }
  std::u16string text;
  if (!displayString(vm, args[0], text)) {
    return false;
  }
  result = vm.makeString(text);
  return true;
}

bool numberCast(Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = Value::number(args.empty() ? 0.0 : toNumber(args[0]));
  return true;
}

bool booleanCast(Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = Value::boolean(!args.empty() && toBoolean(args[0]));
  return true;
}

bool objectCast(Vm& vm, const Value&, std::vector<Value>& args, Value& result) {
  const Value source = argument(args, 0);
  if (source.isObject()) {
    result = source;
    return true;
  }
  if (source.isString() || source.isNumber() || source.isBoolean()) {
    result = Value::object(vm.heap().make<GcRecord>(vm.prototypeFor(source)));
    return true;
  }
  result = Value::object(vm.heap().make<GcRecord>(vm.objectPrototype()));
  return true;
}

// ---------------------------------------------------------------- Error

bool errorConstructorFactory(Vm& vm, std::u16string_view name,
                             std::vector<Value>& args, Value& result) {
  const Value message = argument(args, 0);
  result = vm.makeError(name, message.isUndefined() ? u"" : toString(message));
  return true;
}

bool errorConstructor(Vm& vm, const Value&, std::vector<Value>& args, Value& result) {
  return errorConstructorFactory(vm, u"Error", args, result);
}

bool typeErrorConstructor(Vm& vm, const Value&, std::vector<Value>& args,
                          Value& result) {
  return errorConstructorFactory(vm, u"TypeError", args, result);
}

bool rangeErrorConstructor(Vm& vm, const Value&, std::vector<Value>& args,
                           Value& result) {
  return errorConstructorFactory(vm, u"RangeError", args, result);
}

bool referenceErrorConstructor(Vm& vm, const Value&, std::vector<Value>& args,
                               Value& result) {
  return errorConstructorFactory(vm, u"ReferenceError", args, result);
}

bool syntaxErrorConstructor(Vm& vm, const Value&, std::vector<Value>& args,
                            Value& result) {
  return errorConstructorFactory(vm, u"SyntaxError", args, result);
}

// ------------------------------------------------------------ M10 扩展内置

bool requireCallback(Vm& vm, const std::vector<Value>& args, Value& callback) {
  callback = argument(args, 0);
  if (!isCallable(callback)) {
    return vm.throwTypeError(u"callback is not a function");
  }
  return true;
}

bool arrayToString(Vm& vm, const Value& self, std::vector<Value>&, Value& result) {
  std::vector<Value> noArguments;
  return arrayJoin(vm, self, noArguments, result);
}

bool objectToString(Vm& vm, const Value&, std::vector<Value>&, Value& result) {
  result = vm.makeString(u"[object Object]");
  return true;
}

bool arrayFilter(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  Value callback;
  if (!requireCallback(vm, args, callback)) {
    return false;
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  const Value filtered = vm.makeArray();
  for (std::size_t index = 0; index < length; ++index) {
    Value value;
    if (!arrayLikeGet(vm, self, index, value)) {
      return false;
    }
    Value keep;
    if (!vm.callValue(callback, Value::undefined(),
                      {value, Value::number(static_cast<double>(index)), self}, keep)) {
      return false;
    }
    if (toBoolean(keep) && !appendValue(vm, filtered, value)) {
      return false;
    }
  }
  result = filtered;
  return true;
}

bool arraySome(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  Value callback;
  if (!requireCallback(vm, args, callback)) {
    return false;
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  for (std::size_t index = 0; index < length; ++index) {
    Value value;
    if (!arrayLikeGet(vm, self, index, value)) {
      return false;
    }
    Value matched;
    if (!vm.callValue(callback, Value::undefined(),
                      {value, Value::number(static_cast<double>(index)), self}, matched)) {
      return false;
    }
    if (toBoolean(matched)) {
      result = Value::boolean(true);
      return true;
    }
  }
  result = Value::boolean(false);
  return true;
}

bool arrayEvery(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  Value callback;
  if (!requireCallback(vm, args, callback)) {
    return false;
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  for (std::size_t index = 0; index < length; ++index) {
    Value value;
    if (!arrayLikeGet(vm, self, index, value)) {
      return false;
    }
    Value matched;
    if (!vm.callValue(callback, Value::undefined(),
                      {value, Value::number(static_cast<double>(index)), self}, matched)) {
      return false;
    }
    if (!toBoolean(matched)) {
      result = Value::boolean(false);
      return true;
    }
  }
  result = Value::boolean(true);
  return true;
}

bool arrayFind(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  Value callback;
  if (!requireCallback(vm, args, callback)) {
    return false;
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  for (std::size_t index = 0; index < length; ++index) {
    Value value;
    if (!arrayLikeGet(vm, self, index, value)) {
      return false;
    }
    Value matched;
    if (!vm.callValue(callback, Value::undefined(),
                      {value, Value::number(static_cast<double>(index)), self}, matched)) {
      return false;
    }
    if (toBoolean(matched)) {
      result = value;
      return true;
    }
  }
  result = Value::undefined();
  return true;
}

bool arrayFindIndex(Vm& vm, const Value& self, std::vector<Value>& args,
                    Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  Value callback;
  if (!requireCallback(vm, args, callback)) {
    return false;
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  for (std::size_t index = 0; index < length; ++index) {
    Value value;
    if (!arrayLikeGet(vm, self, index, value)) {
      return false;
    }
    Value matched;
    if (!vm.callValue(callback, Value::undefined(),
                      {value, Value::number(static_cast<double>(index)), self}, matched)) {
      return false;
    }
    if (toBoolean(matched)) {
      result = Value::number(static_cast<double>(index));
      return true;
    }
  }
  result = Value::number(-1.0);
  return true;
}

bool arrayReduce(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  Value callback;
  if (!requireCallback(vm, args, callback)) {
    return false;
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  std::size_t index = 0;
  Value accumulator;
  if (args.size() > 1) {
    accumulator = args[1];
  } else {
    if (length == 0) {
      return vm.throwTypeError(u"reduce of empty array with no initial value");
    }
    if (!arrayLikeGet(vm, self, 0, accumulator)) {
      return false;
    }
    index = 1;
  }
  for (; index < length; ++index) {
    Value value;
    if (!arrayLikeGet(vm, self, index, value)) {
      return false;
    }
    if (!vm.callValue(callback, Value::undefined(),
                      {accumulator, value, Value::number(static_cast<double>(index)),
                       self},
                      accumulator)) {
      return false;
    }
  }
  result = accumulator;
  return true;
}

bool arrayReduceRight(Vm& vm, const Value& self, std::vector<Value>& args,
                      Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  Value callback;
  if (!requireCallback(vm, args, callback)) {
    return false;
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  std::size_t count = length;
  Value accumulator;
  if (args.size() > 1) {
    accumulator = args[1];
  } else {
    if (length == 0) {
      return vm.throwTypeError(u"reduce of empty array with no initial value");
    }
    if (!arrayLikeGet(vm, self, length - 1, accumulator)) {
      return false;
    }
    count = length - 1;
  }
  for (std::size_t index = count; index > 0; --index) {
    Value value;
    if (!arrayLikeGet(vm, self, index - 1, value)) {
      return false;
    }
    if (!vm.callValue(callback, Value::undefined(),
                      {accumulator, value,
                       Value::number(static_cast<double>(index - 1)), self},
                      accumulator)) {
      return false;
    }
  }
  result = accumulator;
  return true;
}

// JS 默认排序按 ToString 的 UTF-16 码元序；显式比较器返回负数表示 a 在前。
bool arraySort(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  const bool custom = !argument(args, 0).isUndefined();
  const Value comparator = argument(args, 0);
  if (custom && !isCallable(comparator)) {
    return vm.throwTypeError(u"comparator is not a function");
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  std::vector<Value> values;
  values.reserve(length);
  for (std::size_t index = 0; index < length; ++index) {
    Value value;
    if (!arrayLikeGet(vm, self, index, value)) {
      return false;
    }
    values.push_back(value);
  }
  bool failed = false;
  std::stable_sort(values.begin(), values.end(),
                   [&](const Value& left, const Value& right) {
                     if (failed) {
                       return false;
                     }
                     if (custom) {
                       Value outcome;
                       if (!vm.callValue(comparator, Value::undefined(), {left, right},
                                         outcome)) {
                         failed = true;
                         return false;
                       }
                       const double rank = toNumber(outcome);
                       if (std::isnan(rank)) {
                         return false;
                       }
                       return rank < 0.0;
                     }
                     return toString(left) < toString(right);
                   });
  if (failed) {
    return false;
  }
  for (std::size_t index = 0; index < values.size(); ++index) {
    if (!vm.setProperty(self, arrayIndexKey(index), values[index])) {
      return false;
    }
  }
  result = self;
  return true;
}

bool arrayReverse(Vm& vm, const Value& self, std::vector<Value>&, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  for (std::size_t index = 0; index < length / 2; ++index) {
    const std::size_t opposite = length - 1 - index;
    Value left;
    Value right;
    if (!arrayLikeGet(vm, self, index, left) ||
        !arrayLikeGet(vm, self, opposite, right)) {
      return false;
    }
    if (!vm.setProperty(self, arrayIndexKey(index), right) ||
        !vm.setProperty(self, arrayIndexKey(opposite), left)) {
      return false;
    }
  }
  result = self;
  return true;
}

bool arrayFill(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  std::size_t length = 0;
  if (!arrayLikeLength(vm, self, length)) {
    return false;
  }
  const Value value = argument(args, 0);
  const std::size_t begin = normalizeIndex(integerArgument(args, 1, 0.0), length);
  const std::size_t end =
      args.size() > 2 && !args[2].isUndefined()
          ? normalizeIndex(toNumber(args[2]), length)
          : length;
  for (std::size_t index = begin; index < end; ++index) {
    if (!vm.setProperty(self, arrayIndexKey(index), value)) {
      return false;
    }
  }
  result = self;
  return true;
}

bool appendFlattened(Vm& vm, const Value& source, double depth, const Value& out) {
  std::size_t length = 0;
  if (!arrayLikeLength(vm, source, length)) {
    return false;
  }
  for (std::size_t index = 0; index < length; ++index) {
    Value value;
    if (!arrayLikeGet(vm, source, index, value)) {
      return false;
    }
    const auto* nested =
        value.isObject() ? dynamic_cast<const GcArray*>(value.asObject()) : nullptr;
    if (nested != nullptr && depth > 0.0) {
      if (!appendFlattened(vm, value, depth - 1.0, out)) {
        return false;
      }
      continue;
    }
    if (!appendValue(vm, out, value)) {
      return false;
    }
  }
  return true;
}

bool arrayFlat(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  if (!requireReceiverArray(vm, self)) {
    return false;
  }
  double depth = integerArgument(args, 0, 1.0);
  if (!(depth > 0.0)) {
    depth = 0.0;
  }
  const Value flat = vm.makeArray();
  if (!appendFlattened(vm, self, depth, flat)) {
    return false;
  }
  result = flat;
  return true;
}

bool stringTrimStart(Vm& vm, const Value& self, std::vector<Value>&, Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  result = vm.makeString(trimmed(text->view(), true, false));
  return true;
}

bool stringTrimEnd(Vm& vm, const Value& self, std::vector<Value>&, Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  result = vm.makeString(trimmed(text->view(), false, true));
  return true;
}

bool stringCodePointAt(Vm& vm, const Value& self, std::vector<Value>& args,
                       Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  const double raw = integerArgument(args, 0, 0.0);
  if (raw < 0.0 || raw >= static_cast<double>(text->length())) {
    result = Value::undefined();
    return true;
  }
  result = Value::number(static_cast<double>(
      text->codePointAt(static_cast<std::size_t>(raw))));
  return true;
}

bool stringLastIndexOf(Vm& vm, const Value& self, std::vector<Value>& args,
                       Value& result) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  const std::u16string needle = toString(argument(args, 0));
  const double raw = args.size() > 1 && !args[1].isUndefined()
                         ? toNumber(args[1])
                         : static_cast<double>(text->length());
  double position = std::isnan(raw) ? 0.0 : std::trunc(raw);
  if (position < 0.0) {
    position += static_cast<double>(text->length());
  }
  if (position < 0.0) {
    result = Value::number(-1.0);
    return true;
  }
  const std::size_t start = position > static_cast<double>(text->length())
                                ? text->length()
                                : static_cast<std::size_t>(position);
  const std::size_t found = text->view().rfind(needle, start);
  result = Value::number(found == std::u16string_view::npos
                             ? -1.0
                             : static_cast<double>(found));
  return true;
}

// 只展开 $&（整个匹配）与 $$（字面量 $）；捕获组尚未实现，故没有 $1。
std::u16string expandReplacement(std::u16string_view replacement,
                                 std::u16string_view match) {
  std::u16string out;
  for (std::size_t index = 0; index < replacement.size(); ++index) {
    if (replacement[index] == u'$' && index + 1 < replacement.size()) {
      const char16_t next = replacement[index + 1];
      if (next == u'$') {
        out.push_back(u'$');
        ++index;
        continue;
      }
      if (next == u'&') {
        out.append(match);
        ++index;
        continue;
      }
    }
    out.push_back(replacement[index]);
  }
  return out;
}

bool stringReplaceImpl(Vm& vm, const Value& self, std::vector<Value>& args,
                       Value& result, bool replaceAll) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  const std::u16string needle = toString(argument(args, 0));
  const Value replacement = argument(args, 1);
  const bool functional = isCallable(replacement);
  const std::u16string replacementText =
      functional ? std::u16string() : toString(replacement);
  const std::u16string_view source = text->view();
  std::u16string out;
  std::size_t position = 0;
  for (;;) {
    const std::size_t found = source.find(needle, position);
    if (found == std::u16string_view::npos) {
      break;
    }
    out.append(source.substr(position, found - position));
    if (functional) {
      Value produced;
      if (!vm.callValue(replacement, Value::undefined(),
                        {vm.makeString(needle), Value::number(static_cast<double>(found)),
                         self},
                        produced)) {
        return false;
      }
      out += toString(produced);
    } else {
      out += expandReplacement(replacementText, needle);
    }
    position = found + needle.size();
    if (!replaceAll) {
      break;
    }
    if (needle.empty()) {
      if (position >= source.size()) {
        break;
      }
      out.push_back(source[position]);
      ++position;
    }
  }
  out.append(source.substr(position));
  result = vm.makeString(out);
  return true;
}

bool stringReplace(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  return stringReplaceImpl(vm, self, args, result, false);
}

bool stringReplaceAll(Vm& vm, const Value& self, std::vector<Value>& args,
                      Value& result) {
  return stringReplaceImpl(vm, self, args, result, true);
}

bool stringPadImpl(Vm& vm, const Value& self, std::vector<Value>& args, Value& result,
                   bool atStart) {
  const GcString* text = nullptr;
  if (!requireReceiverString(vm, self, &text)) {
    return false;
  }
  const double raw = toNumber(argument(args, 0));
  if (std::isnan(raw) || raw <= 0.0) {
    result = self;
    return true;
  }
  if (raw > static_cast<double>(kMaxStringLength)) {
    return vm.throwRangeError(u"padding exceeds the string length limit");
  }
  const std::size_t target = static_cast<std::size_t>(std::floor(raw));
  if (target <= text->length()) {
    result = self;
    return true;
  }
  const Value padArgument = argument(args, 1);
  const std::u16string pad =
      padArgument.isUndefined() ? std::u16string(1, u' ') : toString(padArgument);
  if (pad.empty()) {
    result = self;
    return true;
  }
  const std::size_t needed = target - text->length();
  std::u16string padding;
  padding.reserve(needed);
  while (padding.size() < needed) {
    const std::size_t take = std::min(pad.size(), needed - padding.size());
    padding.append(pad, 0, take);
  }
  std::u16string out;
  if (atStart) {
    out = padding;
    out.append(text->view());
  } else {
    out.assign(text->view());
    out += padding;
  }
  result = vm.makeString(out);
  return true;
}

bool stringPadStart(Vm& vm, const Value& self, std::vector<Value>& args,
                    Value& result) {
  return stringPadImpl(vm, self, args, result, true);
}

bool stringPadEnd(Vm& vm, const Value& self, std::vector<Value>& args, Value& result) {
  return stringPadImpl(vm, self, args, result, false);
}

bool numberIsInteger(Vm&, const Value&, std::vector<Value>& args, Value& result) {
  const double value = args.empty() ? std::numeric_limits<double>::quiet_NaN()
                                    : toNumber(args[0]);
  result = Value::boolean(std::isfinite(value) && std::trunc(value) == value);
  return true;
}

bool numberIsFinite(Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = Value::boolean(!args.empty() && args[0].isNumber() &&
                          std::isfinite(args[0].asNumber()));
  return true;
}

bool numberIsNaN(Vm&, const Value&, std::vector<Value>& args, Value& result) {
  result = Value::boolean(!args.empty() && args[0].isNumber() &&
                          std::isnan(args[0].asNumber()));
  return true;
}

bool objectValues(Vm& vm, const Value&, std::vector<Value>& args, Value& result) {
  const Value target = argument(args, 0);
  auto* record =
      target.isObject() ? dynamic_cast<GcRecord*>(target.asObject()) : nullptr;
  const Value values = vm.makeArray();
  if (record != nullptr) {
    for (const std::u16string& key : record->ownEnumerableKeys()) {
      Value value;
      if (!vm.getProperty(target, key, value)) {
        return false;
      }
      if (!appendValue(vm, values, value)) {
        return false;
      }
    }
  } else if (!target.isNull() && !target.isUndefined()) {
    return vm.throwTypeError(u"cannot convert to object");
  }
  result = values;
  return true;
}

bool objectEntries(Vm& vm, const Value&, std::vector<Value>& args, Value& result) {
  const Value target = argument(args, 0);
  auto* record =
      target.isObject() ? dynamic_cast<GcRecord*>(target.asObject()) : nullptr;
  const Value entries = vm.makeArray();
  if (record != nullptr) {
    for (const std::u16string& key : record->ownEnumerableKeys()) {
      Value value;
      if (!vm.getProperty(target, key, value)) {
        return false;
      }
      const Value pair = vm.makeArray();
      if (!appendValue(vm, pair, vm.makeString(key)) ||
          !appendValue(vm, pair, value) || !appendValue(vm, entries, pair)) {
        return false;
      }
    }
  } else if (!target.isNull() && !target.isUndefined()) {
    return vm.throwTypeError(u"cannot convert to object");
  }
  result = entries;
  return true;
}

bool objectIs(Vm&, const Value&, std::vector<Value>& args, Value& result) {
  const Value left = argument(args, 0);
  const Value right = argument(args, 1);
  result = Value::boolean(left.sameValue(right));
  return true;
}

// ---------------------------------------------------------------- JSON

std::u16string jsonQuote(std::u16string_view text) {
  std::u16string out;
  out.push_back(u'"');
  for (const char16_t unit : text) {
    switch (unit) {
      case u'"':
        out.append(u"\\\"");
        break;
      case u'\\':
        out.append(u"\\\\");
        break;
      case u'\b':
        out.append(u"\\b");
        break;
      case u'\f':
        out.append(u"\\f");
        break;
      case u'\n':
        out.append(u"\\n");
        break;
      case u'\r':
        out.append(u"\\r");
        break;
      case u'\t':
        out.append(u"\\t");
        break;
      default:
        if (unit < 0x20) {
          constexpr char16_t kHex[] = u"0123456789abcdef";
          out.append(u"\\u00");
          out.push_back(kHex[(unit >> 4) & 0xF]);
          out.push_back(kHex[unit & 0xF]);
        } else {
          out.push_back(unit);
        }
        break;
    }
  }
  out.push_back(u'"');
  return out;
}

constexpr std::size_t kMaxJsonDepth = 256;

bool jsonSerialize(Vm& vm, const Value& value, std::u16string_view gap,
                   std::size_t depth, std::u16string& out,
                   std::vector<const GcRecord*>& ancestors, bool& present) {
  present = true;
  if (value.isUndefined()) {
    present = false;
    return true;
  }
  if (value.isNull()) {
    out.append(u"null");
    return true;
  }
  if (value.isBoolean()) {
    out.append(value.asBoolean() ? u"true" : u"false");
    return true;
  }
  if (value.isNumber()) {
    const double number = value.asNumber();
    if (!std::isfinite(number)) {
      out.append(u"null");
    } else {
      out += asciiToUtf16(numberToString(number));
    }
    return true;
  }
  if (value.isString()) {
    out += jsonQuote(value.asString()->view());
    return true;
  }
  auto* record = dynamic_cast<GcRecord*>(value.asObject());
  if (record == nullptr || dynamic_cast<GcClosure*>(record) != nullptr ||
      dynamic_cast<GcNativeFunction*>(record) != nullptr) {
    // 函数（闭包/原生）无法序列化；对象里整条属性会被省略。
    present = false;
    return true;
  }
  if (depth >= kMaxJsonDepth) {
    (void)vm.throwTypeError(u"maximum JSON nesting depth exceeded");
    return false;
  }
  for (const GcRecord* seen : ancestors) {
    if (seen == record) {
      (void)vm.throwTypeError(u"converting circular structure to JSON");
      return false;
    }
  }
  ancestors.push_back(record);
  const bool pretty = !gap.empty();
  const auto indent = [&](std::size_t level) {
    for (std::size_t line = 0; line < level; ++line) {
      out += gap;
    }
  };
  const auto* array = dynamic_cast<const GcArray*>(record);
  if (array != nullptr) {
    out.push_back(u'[');
    for (std::size_t index = 0; index < array->length(); ++index) {
      if (index > 0) {
        out.push_back(u',');
      }
      if (pretty) {
        out.push_back(u'\n');
        indent(depth + 1);
      }
      bool elementPresent = true;
      if (!jsonSerialize(vm, array->at(index), gap, depth + 1, out, ancestors,
                         elementPresent)) {
        return false;
      }
      if (!elementPresent) {
        out.append(u"null");
      }
    }
    if (pretty && array->length() > 0) {
      out.push_back(u'\n');
      indent(depth);
    }
    out.push_back(u']');
    ancestors.pop_back();
    return true;
  }
  std::vector<std::pair<std::u16string, std::u16string>> members;
  for (const std::u16string& key : record->ownEnumerableKeys()) {
    Value member;
    if (!vm.getProperty(value, key, member)) {
      return false;
    }
    std::u16string encoded;
    bool memberPresent = true;
    if (!jsonSerialize(vm, member, gap, depth + 1, encoded, ancestors,
                       memberPresent)) {
      return false;
    }
    if (memberPresent) {
      members.emplace_back(key, std::move(encoded));
    }
  }
  out.push_back(u'{');
  for (std::size_t index = 0; index < members.size(); ++index) {
    if (index > 0) {
      out.push_back(u',');
    }
    if (pretty) {
      out.push_back(u'\n');
      indent(depth + 1);
    }
    out += jsonQuote(members[index].first);
    out.push_back(u':');
    if (pretty) {
      out.push_back(u' ');
    }
    out += members[index].second;
  }
  if (pretty && !members.empty()) {
    out.push_back(u'\n');
    indent(depth);
  }
  out.push_back(u'}');
  ancestors.pop_back();
  return true;
}

bool jsonStringify(Vm& vm, const Value&, std::vector<Value>& args, Value& result) {
  if (args.size() > 1) {
    const Value replacer = args[1];
    const bool replacerArray =
        replacer.isObject() && dynamic_cast<GcArray*>(replacer.asObject()) != nullptr;
    if (isCallable(replacer) || replacerArray) {
      return vm.throwTypeError(u"JSON.stringify replacer is not supported yet");
    }
  }
  std::u16string gap;
  if (args.size() > 2 && !args[2].isUndefined()) {
    if (args[2].isNumber()) {
      const double raw = std::trunc(args[2].asNumber());
      if (raw > 0.0) {
        gap.assign(static_cast<std::size_t>(std::min(raw, 10.0)), u' ');
      }
    } else if (args[2].isString()) {
      gap.assign(args[2].asString()->view().substr(0, 10));
    }
  }
  std::u16string out;
  std::vector<const GcRecord*> ancestors;
  bool present = true;
  if (!jsonSerialize(vm, argument(args, 0), gap, 0, out, ancestors, present)) {
    return false;
  }
  result = present ? vm.makeString(out) : Value::undefined();
  return true;
}

class JsonReader {
 public:
  JsonReader(Vm& vm, std::u16string_view text) : vm_(vm), text_(text) {}

  bool parse(Value& out) {
    skipSpace();
    if (!parseValue(out, 0)) {
      return false;
    }
    skipSpace();
    if (position_ != text_.size()) {
      return fail(u"unexpected trailing characters");
    }
    return true;
  }

 private:
  bool fail(std::u16string_view detail) {
    std::u16string message = u"JSON.parse: ";
    message += detail;
    message += u" at position ";
    message += asciiToUtf16(std::to_string(position_));
    // throwError 的返回值表示“是否被处理器接住”，不是“解析成功”；
    // 这里必须无条件返回 false，否则解析器会在异常展开后继续读输入。
    (void)vm_.throwError(u"SyntaxError", message);
    return false;
  }

  void skipSpace() {
    while (position_ < text_.size() && (text_[position_] == u' ' ||
                                        text_[position_] == u'\t' ||
                                        text_[position_] == u'\n' ||
                                        text_[position_] == u'\r')) {
      ++position_;
    }
  }

  bool literal(std::u16string_view expected, const Value& value, Value& out) {
    if (text_.substr(position_, expected.size()) != expected) {
      return fail(u"unexpected token");
    }
    position_ += expected.size();
    out = value;
    return true;
  }

  bool parseValue(Value& out, std::size_t depth) {
    if (depth > kMaxJsonDepth) {
      return fail(u"maximum nesting depth exceeded");
    }
    if (position_ >= text_.size()) {
      return fail(u"unexpected end of input");
    }
    const char16_t unit = text_[position_];
    if (unit == u'{') {
      return parseObject(out, depth);
    }
    if (unit == u'[') {
      return parseArray(out, depth);
    }
    if (unit == u'"') {
      std::u16string text;
      if (!parseString(text)) {
        return false;
      }
      out = vm_.makeString(text);
      return true;
    }
    if (unit == u't') {
      return literal(u"true", Value::boolean(true), out);
    }
    if (unit == u'f') {
      return literal(u"false", Value::boolean(false), out);
    }
    if (unit == u'n') {
      return literal(u"null", Value::null(), out);
    }
    if (unit == u'-' || (unit >= u'0' && unit <= u'9')) {
      return parseNumber(out);
    }
    return fail(u"unexpected token");
  }

  bool parseHex4(char32_t& out) {
    if (position_ + 4 > text_.size()) {
      return fail(u"incomplete unicode escape");
    }
    char32_t value = 0;
    for (int index = 0; index < 4; ++index) {
      const char16_t unit = text_[position_++];
      int digit = -1;
      if (unit >= u'0' && unit <= u'9') {
        digit = unit - u'0';
      } else if (unit >= u'a' && unit <= u'f') {
        digit = unit - u'a' + 10;
      } else if (unit >= u'A' && unit <= u'F') {
        digit = unit - u'A' + 10;
      }
      if (digit < 0) {
        return fail(u"invalid unicode escape");
      }
      value = value * 16 + static_cast<char32_t>(digit);
    }
    out = value;
    return true;
  }

  bool parseString(std::u16string& out) {
    ++position_;  // 开引号
    while (position_ < text_.size()) {
      const char16_t unit = text_[position_++];
      if (unit == u'"') {
        return true;
      }
      if (unit != u'\\') {
        if (unit < 0x20) {
          return fail(u"control character in string");
        }
        out.push_back(unit);
        continue;
      }
      if (position_ >= text_.size()) {
        return fail(u"unterminated escape sequence");
      }
      const char16_t escape = text_[position_++];
      switch (escape) {
        case u'"':
        case u'\\':
        case u'/':
          out.push_back(escape);
          break;
        case u'b':
          out.push_back(u'\b');
          break;
        case u'f':
          out.push_back(u'\f');
          break;
        case u'n':
          out.push_back(u'\n');
          break;
        case u'r':
          out.push_back(u'\r');
          break;
        case u't':
          out.push_back(u'\t');
          break;
        case u'u': {
          char32_t code = 0;
          if (!parseHex4(code)) {
            return false;
          }
          out.push_back(static_cast<char16_t>(code));
          break;
        }
        default:
          return fail(u"invalid escape sequence");
      }
    }
    return fail(u"unterminated string");
  }

  bool parseNumber(Value& out) {
    const std::size_t start = position_;
    if (position_ < text_.size() && text_[position_] == u'-') {
      ++position_;
    }
    while (position_ < text_.size() && text_[position_] >= u'0' &&
           text_[position_] <= u'9') {
      ++position_;
    }
    if (position_ < text_.size() && text_[position_] == u'.') {
      ++position_;
      while (position_ < text_.size() && text_[position_] >= u'0' &&
             text_[position_] <= u'9') {
        ++position_;
      }
    }
    if (position_ < text_.size() &&
        (text_[position_] == u'e' || text_[position_] == u'E')) {
      ++position_;
      if (position_ < text_.size() &&
          (text_[position_] == u'+' || text_[position_] == u'-')) {
        ++position_;
      }
      while (position_ < text_.size() && text_[position_] >= u'0' &&
             text_[position_] <= u'9') {
        ++position_;
      }
    }
    std::string ascii;
    ascii.reserve(position_ - start);
    for (std::size_t index = start; index < position_; ++index) {
      ascii.push_back(static_cast<char>(text_[index]));
    }
    char* end = nullptr;
    const double value = std::strtod(ascii.c_str(), &end);
    if (end == nullptr || *end != '\0') {
      return fail(u"invalid number");
    }
    out = Value::number(value);
    return true;
  }

  bool parseArray(Value& out, std::size_t depth) {
    ++position_;  // [
    const Value array = vm_.makeArray();
    skipSpace();
    if (position_ < text_.size() && text_[position_] == u']') {
      ++position_;
      out = array;
      return true;
    }
    for (;;) {
      skipSpace();
      Value element;
      if (!parseValue(element, depth + 1)) {
        return false;
      }
      if (!appendValue(vm_, array, element)) {
        return false;
      }
      skipSpace();
      if (position_ >= text_.size()) {
        return fail(u"unterminated array");
      }
      const char16_t unit = text_[position_++];
      if (unit == u']') {
        out = array;
        return true;
      }
      if (unit != u',') {
        return fail(u"expected ',' or ']'");
      }
    }
  }

  bool parseObject(Value& out, std::size_t depth) {
    ++position_;  // {
    auto* object = vm_.heap().make<GcRecord>(vm_.objectPrototype());
    const Value value = Value::object(object);
    skipSpace();
    if (position_ < text_.size() && text_[position_] == u'}') {
      ++position_;
      out = value;
      return true;
    }
    for (;;) {
      skipSpace();
      if (position_ >= text_.size() || text_[position_] != u'"') {
        return fail(u"expected property name");
      }
      std::u16string key;
      if (!parseString(key)) {
        return false;
      }
      skipSpace();
      if (position_ >= text_.size() || text_[position_] != u':') {
        return fail(u"expected ':'");
      }
      ++position_;
      skipSpace();
      Value member;
      if (!parseValue(member, depth + 1)) {
        return false;
      }
      Property property;
      property.value = member;
      property.enumerable = true;
      property.writable = true;
      property.configurable = true;
      object->defineOwnProperty(key, std::move(property));
      skipSpace();
      if (position_ >= text_.size()) {
        return fail(u"unterminated object");
      }
      const char16_t unit = text_[position_++];
      if (unit == u'}') {
        out = value;
        return true;
      }
      if (unit != u',') {
        return fail(u"expected ',' or '}'");
      }
    }
  }

  Vm& vm_;
  std::u16string_view text_;
  std::size_t position_ = 0;
};

bool jsonParse(Vm& vm, const Value&, std::vector<Value>& args, Value& result) {
  if (args.size() > 1 && !args[1].isUndefined()) {
    return vm.throwTypeError(u"JSON.parse reviver is not supported yet");
  }
  std::u16string text;
  const Value source = argument(args, 0);
  if (source.isString()) {
    text.assign(source.asString()->view());
  } else {
    text = toString(source);
  }
  JsonReader reader(vm, text);
  return reader.parse(result);
}

}  // namespace

GcRecord* Vm::prototypeFor(const Value& value) const {
  if (value.isObject()) {
    auto* record = dynamic_cast<GcRecord*>(value.asObject());
    return record != nullptr ? record->prototype() : nullptr;
  }
  if (value.isString()) {
    return stringPrototype_;
  }
  if (value.isNumber()) {
    return numberPrototype_;
  }
  if (value.isBoolean()) {
    return booleanPrototype_;
  }
  return nullptr;
}

void Vm::installBuiltins() {
  objectPrototype_ = heap_.make<GcRecord>(nullptr);
  functionPrototype_ = heap_.make<GcRecord>(objectPrototype_);
  arrayPrototype_ = heap_.make<GcRecord>(objectPrototype_);
  stringPrototype_ = heap_.make<GcRecord>(objectPrototype_);
  numberPrototype_ = heap_.make<GcRecord>(objectPrototype_);
  booleanPrototype_ = heap_.make<GcRecord>(objectPrototype_);
  errorPrototype_ = heap_.make<GcRecord>(objectPrototype_);
  typeErrorPrototype_ = heap_.make<GcRecord>(errorPrototype_);
  rangeErrorPrototype_ = heap_.make<GcRecord>(errorPrototype_);
  referenceErrorPrototype_ = heap_.make<GcRecord>(errorPrototype_);
  syntaxErrorPrototype_ = heap_.make<GcRecord>(errorPrototype_);
  global_ = heap_.make<GcRecord>(objectPrototype_);
  iteratorSymbol_ = makeString(u"@@iterator");

  // 原型方法。
  defineMethod(*this, objectPrototype_, u"hasOwnProperty", objectHasOwnProperty);
  defineMethod(*this, objectPrototype_, u"toString", objectToString);
  defineMethod(*this, functionPrototype_, u"call", functionCall);
  defineMethod(*this, functionPrototype_, u"apply", functionApply);

  defineMethod(*this, arrayPrototype_, u"push", arrayPush);
  defineMethod(*this, arrayPrototype_, u"pop", arrayPop);
  defineMethod(*this, arrayPrototype_, u"join", arrayJoin);
  defineMethod(*this, arrayPrototype_, u"slice", arraySlice);
  defineMethod(*this, arrayPrototype_, u"indexOf", arrayIndexOf);
  defineMethod(*this, arrayPrototype_, u"includes", arrayIncludes);
  defineMethod(*this, arrayPrototype_, u"forEach", arrayForEach);
  defineMethod(*this, arrayPrototype_, u"map", arrayMap);
  defineMethod(*this, arrayPrototype_, u"filter", arrayFilter);
  defineMethod(*this, arrayPrototype_, u"some", arraySome);
  defineMethod(*this, arrayPrototype_, u"every", arrayEvery);
  defineMethod(*this, arrayPrototype_, u"find", arrayFind);
  defineMethod(*this, arrayPrototype_, u"findIndex", arrayFindIndex);
  defineMethod(*this, arrayPrototype_, u"reduce", arrayReduce);
  defineMethod(*this, arrayPrototype_, u"reduceRight", arrayReduceRight);
  defineMethod(*this, arrayPrototype_, u"sort", arraySort);
  defineMethod(*this, arrayPrototype_, u"reverse", arrayReverse);
  defineMethod(*this, arrayPrototype_, u"fill", arrayFill);
  defineMethod(*this, arrayPrototype_, u"flat", arrayFlat);
  defineMethod(*this, arrayPrototype_, u"toString", arrayToString);
  defineMethod(*this, arrayPrototype_, u"concat", arrayConcat);
  defineMethod(*this, arrayPrototype_, kIteratorKey, arrayIteratorFactory);

  defineMethod(*this, stringPrototype_, u"charAt", stringCharAt);
  defineMethod(*this, stringPrototype_, u"charCodeAt", stringCharCodeAt);
  defineMethod(*this, stringPrototype_, u"at", stringAt);
  defineMethod(*this, stringPrototype_, u"slice", stringSlice);
  defineMethod(*this, stringPrototype_, u"substring", stringSubstring);
  defineMethod(*this, stringPrototype_, u"indexOf", stringIndexOf);
  defineMethod(*this, stringPrototype_, u"includes", stringIncludes);
  defineMethod(*this, stringPrototype_, u"startsWith", stringStartsWith);
  defineMethod(*this, stringPrototype_, u"endsWith", stringEndsWith);
  defineMethod(*this, stringPrototype_, u"toUpperCase", stringToUpperCase);
  defineMethod(*this, stringPrototype_, u"toLowerCase", stringToLowerCase);
  defineMethod(*this, stringPrototype_, u"trim", stringTrim);
  defineMethod(*this, stringPrototype_, u"trimStart", stringTrimStart);
  defineMethod(*this, stringPrototype_, u"trimEnd", stringTrimEnd);
  defineMethod(*this, stringPrototype_, u"codePointAt", stringCodePointAt);
  defineMethod(*this, stringPrototype_, u"lastIndexOf", stringLastIndexOf);
  defineMethod(*this, stringPrototype_, u"replace", stringReplace);
  defineMethod(*this, stringPrototype_, u"replaceAll", stringReplaceAll);
  defineMethod(*this, stringPrototype_, u"padStart", stringPadStart);
  defineMethod(*this, stringPrototype_, u"padEnd", stringPadEnd);
  defineMethod(*this, stringPrototype_, u"split", stringSplit);
  defineMethod(*this, stringPrototype_, u"concat", stringConcat);
  defineMethod(*this, stringPrototype_, u"repeat", stringRepeat);
  defineMethod(*this, stringPrototype_, kIteratorKey, stringIteratorFactory);

  defineMethod(*this, numberPrototype_, u"toString", numberToStringMethod);
  defineMethod(*this, numberPrototype_, u"toFixed", numberToFixed);
  defineMethod(*this, numberPrototype_, u"valueOf", numberValueOf);

  defineMethod(*this, booleanPrototype_, u"toString", booleanToStringMethod);
  defineMethod(*this, booleanPrototype_, u"valueOf", booleanValueOf);
  defineMethod(*this, errorPrototype_, u"toString", errorToString);

  defineData(errorPrototype_, u"name", makeString(u"Error"));
  defineData(errorPrototype_, u"message", makeString(u""));
  defineData(typeErrorPrototype_, u"name", makeString(u"TypeError"));
  defineData(rangeErrorPrototype_, u"name", makeString(u"RangeError"));
  defineData(referenceErrorPrototype_, u"name", makeString(u"ReferenceError"));
  defineData(syntaxErrorPrototype_, u"name", makeString(u"SyntaxError"));

  // 构造函数。
  const Value objectConstructor = makeNative(u"Object", objectCast);
  const Value arrayConstructorValue = makeNative(u"Array", arrayConstructor);
  const Value stringConstructor = makeNative(u"String", stringCast);
  const Value numberConstructor = makeNative(u"Number", numberCast);
  const Value booleanConstructor = makeNative(u"Boolean", booleanCast);
  const Value errorConstructorValue = makeNative(u"Error", errorConstructor);
  const Value typeErrorConstructorValue = makeNative(u"TypeError", typeErrorConstructor);
  const Value rangeErrorConstructorValue = makeNative(u"RangeError", rangeErrorConstructor);
  const Value referenceErrorConstructorValue =
      makeNative(u"ReferenceError", referenceErrorConstructor);
  const Value syntaxErrorConstructorValue =
      makeNative(u"SyntaxError", syntaxErrorConstructor);

  const auto linkConstructor = [](GcRecord* prototype, const Value& constructor) {
    defineData(prototype, u"constructor", constructor, false, true, true);
    defineData(dynamic_cast<GcRecord*>(constructor.asObject()), u"prototype",
               Value::object(prototype), false, false, false);
  };
  linkConstructor(objectPrototype_, objectConstructor);
  linkConstructor(arrayPrototype_, arrayConstructorValue);
  linkConstructor(stringPrototype_, stringConstructor);
  linkConstructor(numberPrototype_, numberConstructor);
  linkConstructor(booleanPrototype_, booleanConstructor);
  linkConstructor(errorPrototype_, errorConstructorValue);
  linkConstructor(typeErrorPrototype_, typeErrorConstructorValue);
  linkConstructor(rangeErrorPrototype_, rangeErrorConstructorValue);
  linkConstructor(referenceErrorPrototype_, referenceErrorConstructorValue);
  linkConstructor(syntaxErrorPrototype_, syntaxErrorConstructorValue);

  // 构造函数的静态方法。
  defineMethod(*this, dynamic_cast<GcRecord*>(objectConstructor.asObject()), u"keys",
               objectKeys);
  defineMethod(*this, dynamic_cast<GcRecord*>(objectConstructor.asObject()), u"assign",
               objectAssign);
  defineMethod(*this, dynamic_cast<GcRecord*>(objectConstructor.asObject()), u"create",
               objectCreate);
  defineMethod(*this, dynamic_cast<GcRecord*>(objectConstructor.asObject()),
               u"getPrototypeOf", objectGetPrototypeOf);
  defineMethod(*this, dynamic_cast<GcRecord*>(objectConstructor.asObject()), u"values",
               objectValues);
  defineMethod(*this, dynamic_cast<GcRecord*>(objectConstructor.asObject()), u"entries",
               objectEntries);
  defineMethod(*this, dynamic_cast<GcRecord*>(objectConstructor.asObject()), u"is",
               objectIs);
  defineMethod(*this, dynamic_cast<GcRecord*>(arrayConstructorValue.asObject()),
               u"isArray", arrayIsArray);
  defineMethod(*this, dynamic_cast<GcRecord*>(arrayConstructorValue.asObject()),
               u"from", arrayFrom);
  {
    auto* numberObject = dynamic_cast<GcRecord*>(numberConstructor.asObject());
    defineMethod(*this, numberObject, u"isInteger", numberIsInteger);
    defineMethod(*this, numberObject, u"isFinite", numberIsFinite);
    defineMethod(*this, numberObject, u"isNaN", numberIsNaN);
    defineData(numberObject, u"MAX_SAFE_INTEGER", Value::number(9007199254740991.0));
    defineData(numberObject, u"MIN_SAFE_INTEGER", Value::number(-9007199254740991.0));
    defineData(numberObject, u"EPSILON", Value::number(2.220446049250313e-16));
  }

  // JSON。
  auto* json = heap_.make<GcRecord>(objectPrototype_);
  defineMethod(*this, json, u"parse", jsonParse);
  defineMethod(*this, json, u"stringify", jsonStringify);

  // console。
  auto* console = heap_.make<GcRecord>(objectPrototype_);
  defineMethod(*this, console, u"log", consoleLog);
  defineMethod(*this, console, u"error", consoleLog);

  // Symbol.iterator 用 "@@iterator" 字符串近似：属性键目前只有字符串一种。
  auto* symbol = heap_.make<GcRecord>(objectPrototype_);
  defineData(symbol, u"iterator", iteratorSymbol_);

  // 全局属性。
  defineData(global_, u"undefined", Value::undefined(), false, false, false);
  defineData(global_, u"NaN", Value::number(std::numeric_limits<double>::quiet_NaN()),
             false, false, false);
  defineData(global_, u"Infinity",
             Value::number(std::numeric_limits<double>::infinity()), false, false,
             false);
  defineData(global_, u"console", Value::object(console));
  defineData(global_, u"JSON", Value::object(json));
  defineData(global_, u"Symbol", Value::object(symbol));
  defineData(global_, u"Object", objectConstructor);
  defineData(global_, u"Array", arrayConstructorValue);
  defineData(global_, u"String", stringConstructor);
  defineData(global_, u"Number", numberConstructor);
  defineData(global_, u"Boolean", booleanConstructor);
  defineData(global_, u"Error", errorConstructorValue);
  defineData(global_, u"TypeError", typeErrorConstructorValue);
  defineData(global_, u"RangeError", rangeErrorConstructorValue);
  defineData(global_, u"ReferenceError", referenceErrorConstructorValue);
  defineData(global_, u"SyntaxError", syntaxErrorConstructorValue);
  defineData(global_, u"parseInt", makeNative(u"parseInt", globalParseInt));
  defineData(global_, u"parseFloat", makeNative(u"parseFloat", globalParseFloat));
  defineData(global_, u"isNaN", makeNative(u"isNaN", globalIsNaN));
  defineData(global_, u"isFinite", makeNative(u"isFinite", globalIsFinite));
  defineData(global_, u"require", makeNative(u"require", globalRequire));
}

}  // namespace bmts
