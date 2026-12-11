#pragma once

#include <cassert>
#include <cstdint>

#include "runtime/gc.h"
#include "runtime/string.h"

namespace bmts {

enum class ValueType : std::uint8_t {
  Undefined,
  Null,
  Boolean,
  Number,
  String,
  Object,
  // 内部哨兵：let/const 槽位在声明执行前处于「未初始化」状态。
  // 它不会出现在用户可见的值里；读取时由 VM 转成 ReferenceError。
  Uninitialized,
};

// 解释器值。M0 使用 tagged union：足够快、调试友好；NaN-boxing 留作后期
// 的性能优化章节，不在教学主线里提前引入位运算技巧。
//
// 注意：Value 本身不是 GC 根。持有 Value 的栈槽/变量必须注册为 root 才能
// 保证其中的字符串/对象存活，这是 M3 起 VM 的职责。
class Value {
 public:
  constexpr Value() = default;

  static constexpr Value undefined() { return Value(); }

  static constexpr Value uninitialized() {
    Payload payload;
    return Value(ValueType::Uninitialized, payload);
  }

  static constexpr Value null() {
    Payload payload;
    return Value(ValueType::Null, payload);
  }

  static constexpr Value boolean(bool value) {
    Payload payload;
    payload.boolean = value;
    return Value(ValueType::Boolean, payload);
  }

  static constexpr Value number(double value) {
    Payload payload;
    payload.number = value;
    return Value(ValueType::Number, payload);
  }

  static Value string(GcString* value) {
    assert(value != nullptr);
    Payload payload;
    payload.string = value;
    return Value(ValueType::String, payload);
  }

  static Value object(GcObject* value) {
    assert(value != nullptr);
    Payload payload;
    payload.object = value;
    return Value(ValueType::Object, payload);
  }

  [[nodiscard]] constexpr ValueType type() const { return type_; }
  [[nodiscard]] constexpr bool isUndefined() const { return type_ == ValueType::Undefined; }
  [[nodiscard]] constexpr bool isNull() const { return type_ == ValueType::Null; }
  [[nodiscard]] constexpr bool isBoolean() const { return type_ == ValueType::Boolean; }
  [[nodiscard]] constexpr bool isNumber() const { return type_ == ValueType::Number; }
  [[nodiscard]] constexpr bool isString() const { return type_ == ValueType::String; }
  [[nodiscard]] constexpr bool isObject() const { return type_ == ValueType::Object; }
  [[nodiscard]] constexpr bool isUninitialized() const {
    return type_ == ValueType::Uninitialized;
  }

  [[nodiscard]] bool asBoolean() const {
    assert(isBoolean());
    return payload_.boolean;
  }

  [[nodiscard]] double asNumber() const {
    assert(isNumber());
    return payload_.number;
  }

  [[nodiscard]] GcString* asString() const {
    assert(isString());
    return payload_.string;
  }

  [[nodiscard]] GcObject* asObject() const {
    assert(isObject());
    return payload_.object;
  }

  // JS `===`：NaN 不等于自身，+0 与 -0 相等，字符串按内容比较。
  [[nodiscard]] bool strictEquals(const Value& other) const;

  // Object.is：NaN 等于自身，+0 与 -0 不等。
  [[nodiscard]] bool sameValue(const Value& other) const;

 private:
  union Payload {
    constexpr Payload() : number(0.0) {}
    bool boolean;
    double number;
    GcString* string;
    GcObject* object;
  };

  constexpr Value(ValueType type, Payload payload) : type_(type), payload_(payload) {}

  ValueType type_ = ValueType::Undefined;
  Payload payload_;
};

}  // namespace bmts
