#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bmts::jsonlite {

// 调试服务器与 CLI 只需要一个极小的 JSON 实现：解析一行请求、拼装响应。
// 不追求规范全覆盖，但保证字符串转义、整数与嵌套对象/数组可靠。
class Value {
 public:
  enum class Type { Null, Bool, Number, String, Array, Object };

  Type type = Type::Null;
  bool boolean = false;
  double number = 0.0;
  std::string text;
  std::vector<Value> items;
  std::vector<std::pair<std::string, Value>> members;

  [[nodiscard]] bool isNull() const { return type == Type::Null; }
  [[nodiscard]] bool isBool() const { return type == Type::Bool; }
  [[nodiscard]] bool isNumber() const { return type == Type::Number; }
  [[nodiscard]] bool isString() const { return type == Type::String; }
  [[nodiscard]] bool isArray() const { return type == Type::Array; }
  [[nodiscard]] bool isObject() const { return type == Type::Object; }

  // 不存在时返回 nullptr。
  [[nodiscard]] const Value* find(std::string_view key) const;
  [[nodiscard]] std::string stringOr(std::string_view key, std::string fallback = {}) const;
  [[nodiscard]] double numberOr(std::string_view key, double fallback = 0.0) const;
  [[nodiscard]] bool boolOr(std::string_view key, bool fallback = false) const;

  [[nodiscard]] std::string dump() const;
  [[nodiscard]] static std::optional<Value> parse(std::string_view text);
};

Value makeNull();
Value makeBool(bool value);
Value makeNumber(double value);
Value makeString(std::string value);
Value makeArray(std::vector<Value> items = {});
Value makeObject(std::vector<std::pair<std::string, Value>> members = {});
// 以初始化列表构造对象：{ "id", makeNumber(1) }。
Value object(std::initializer_list<std::pair<std::string, Value>> members);

}  // namespace bmts::jsonlite
