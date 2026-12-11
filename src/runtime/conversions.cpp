#include "runtime/conversions.h"

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <optional>
#include <string_view>

#include "runtime/utf16.h"

namespace bmts {
namespace {

bool isJsWhitespace(char16_t unit) {
  switch (unit) {
    case u' ':
    case u'\t':
    case u'\n':
    case u'\r':
    case u'\v':
    case u'\f':
    case u'\u00A0':
    case u'\uFEFF':
      return true;
    default:
      return false;
  }
}

std::u16string_view trimWhitespace(std::u16string_view text) {
  std::size_t begin = 0;
  std::size_t end = text.size();
  while (begin < end && isJsWhitespace(text[begin])) {
    ++begin;
  }
  while (end > begin && isJsWhitespace(text[end - 1])) {
    --end;
  }
  return text.substr(begin, end - begin);
}

int digitValue(char16_t unit, int radix) {
  int value = -1;
  if (unit >= u'0' && unit <= u'9') {
    value = unit - u'0';
  } else if (unit >= u'a' && unit <= u'z') {
    value = 10 + (unit - u'a');
  } else if (unit >= u'A' && unit <= u'Z') {
    value = 10 + (unit - u'A');
  }
  return value < radix ? value : -1;
}

// 简化版 ToNumber(string)：支持十进制（含指数）、0x/0b/0o 前缀与 Infinity。
// 其他写法（例如 "inf"、带空格的内部空白）一律 NaN，与 JS 一致到常见用例。
double stringToNumber(std::u16string_view text) {
  text = trimWhitespace(text);
  if (text.empty()) {
    return 0.0;
  }
  if (text == u"Infinity" || text == u"+Infinity") {
    return INFINITY;
  }
  if (text == u"-Infinity") {
    return -INFINITY;
  }

  if (text.size() > 2 && text[0] == u'0') {
    int radix = 0;
    switch (text[1]) {
      case u'x':
      case u'X':
        radix = 16;
        break;
      case u'b':
      case u'B':
        radix = 2;
        break;
      case u'o':
      case u'O':
        radix = 8;
        break;
      default:
        break;
    }
    if (radix != 0) {
      double value = 0.0;
      for (std::size_t index = 2; index < text.size(); ++index) {
        const int digit = digitValue(text[index], radix);
        if (digit < 0) {
          return std::nan("");
        }
        value = value * radix + digit;
      }
      return value;
    }
  }

  // strtod 比手写解析更稳；先限定字符集，避免它接受 "inf"/"nan"/十六进制。
  std::string ascii;
  ascii.reserve(text.size());
  for (const char16_t unit : text) {
    const bool allowed = (unit >= u'0' && unit <= u'9') || unit == u'.' || unit == u'e' ||
                         unit == u'E' || unit == u'+' || unit == u'-';
    if (!allowed) {
      return std::nan("");
    }
    ascii.push_back(static_cast<char>(unit));
  }
  char* end = nullptr;
  const double value = std::strtod(ascii.c_str(), &end);
  if (end == nullptr || end != ascii.c_str() + ascii.size()) {
    return std::nan("");
  }
  return value;
}

std::optional<int> comparePrimitives(const Value& left, const Value& right) {
  if (left.isString() && right.isString()) {
    const std::u16string_view a = left.asString()->view();
    const std::u16string_view b = right.asString()->view();
    const int result = a.compare(b);
    return result < 0 ? -1 : (result > 0 ? 1 : 0);
  }
  const double a = toNumber(left);
  const double b = toNumber(right);
  if (std::isnan(a) || std::isnan(b)) {
    return std::nullopt;
  }
  if (a < b) {
    return -1;
  }
  if (a > b) {
    return 1;
  }
  return 0;
}

}  // namespace

bool toBoolean(const Value& value) {
  switch (value.type()) {
    case ValueType::Undefined:
    case ValueType::Uninitialized:
    case ValueType::Null:
      return false;
    case ValueType::Boolean:
      return value.asBoolean();
    case ValueType::Number: {
      const double number = value.asNumber();
      return !std::isnan(number) && number != 0.0;
    }
    case ValueType::String:
      return !value.asString()->view().empty();
    case ValueType::Object:
      return true;
  }
  return false;
}

double toNumber(const Value& value) {
  switch (value.type()) {
    case ValueType::Undefined:
    case ValueType::Uninitialized:
      return std::nan("");
    case ValueType::Null:
      return 0.0;
    case ValueType::Boolean:
      return value.asBoolean() ? 1.0 : 0.0;
    case ValueType::Number:
      return value.asNumber();
    case ValueType::String:
      return stringToNumber(value.asString()->view());
    case ValueType::Object:
      // M6 之前没有可执行的 ToPrimitive；返回 NaN 而不是猜测。
      return std::nan("");
  }
  return std::nan("");
}

std::u16string toString(const Value& value) {
  switch (value.type()) {
    case ValueType::Undefined:
    case ValueType::Uninitialized:
      return u"undefined";
    case ValueType::Null:
      return u"null";
    case ValueType::Boolean:
      return value.asBoolean() ? u"true" : u"false";
    case ValueType::Number: {
      const std::string text = numberToString(value.asNumber());
      return std::u16string(text.begin(), text.end());
    }
    case ValueType::String:
      return std::u16string(value.asString()->view());
    case ValueType::Object:
      return u"[object Object]";
  }
  return u"undefined";
}

std::u16string typeOf(const Value& value) {
  switch (value.type()) {
    case ValueType::Undefined:
    case ValueType::Uninitialized:
      return u"undefined";
    case ValueType::Null:
      return u"object";
    case ValueType::Boolean:
      return u"boolean";
    case ValueType::Number:
      return u"number";
    case ValueType::String:
      return u"string";
    case ValueType::Object:
      return u"object";
  }
  return u"undefined";
}

std::string numberToString(double value) {
  if (std::isnan(value)) {
    return "NaN";
  }
  if (std::isinf(value)) {
    return value > 0.0 ? "Infinity" : "-Infinity";
  }
  if (value == 0.0) {
    return "0";  // String(-0) 也是 "0"
  }

  char buffer[64];
  const std::to_chars_result converted =
      std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::scientific);
  const std::string scientific(buffer, converted.ptr);

  std::size_t position = 0;
  const bool negative = scientific[0] == '-';
  if (negative) {
    ++position;
  }
  const std::size_t exponentMark = scientific.find('e', position);
  std::string digits;
  for (std::size_t index = position; index < exponentMark; ++index) {
    if (scientific[index] != '.') {
      digits.push_back(scientific[index]);
    }
  }
  const int exponent = std::stoi(scientific.substr(exponentMark + 1));

  std::string out;
  if (negative) {
    out.push_back('-');
  }
  const int point = exponent + 1;  // 小数点前的位数
  if (exponent >= 21 || exponent <= -7) {
    out.push_back(digits[0]);
    if (digits.size() > 1) {
      out.push_back('.');
      out += digits.substr(1);
    }
    out.push_back('e');
    out.push_back(exponent >= 0 ? '+' : '-');
    out += std::to_string(exponent >= 0 ? exponent : -exponent);
  } else if (point <= 0) {
    out += "0.";
    out.append(static_cast<std::size_t>(-point), '0');
    out += digits;
  } else if (static_cast<std::size_t>(point) >= digits.size()) {
    out += digits;
    out.append(static_cast<std::size_t>(point) - digits.size(), '0');
  } else {
    out += digits.substr(0, static_cast<std::size_t>(point));
    out.push_back('.');
    out += digits.substr(static_cast<std::size_t>(point));
  }
  return out;
}

bool looseEquals(const Value& left, const Value& right) {
  if (left.type() == right.type()) {
    return left.strictEquals(right);
  }
  const bool leftNullish = left.isNull() || left.isUndefined();
  const bool rightNullish = right.isNull() || right.isUndefined();
  if (leftNullish || rightNullish) {
    return leftNullish && rightNullish;
  }
  if (left.isNumber() && right.isString()) {
    return left.asNumber() == toNumber(right);
  }
  if (left.isString() && right.isNumber()) {
    return toNumber(left) == right.asNumber();
  }
  if (left.isBoolean() || right.isBoolean()) {
    return looseEquals(Value::number(toNumber(left)), Value::number(toNumber(right)));
  }
  return false;
}

bool lessThan(const Value& left, const Value& right) {
  const std::optional<int> comparison = comparePrimitives(left, right);
  return comparison.has_value() && *comparison < 0;
}

bool lessEqual(const Value& left, const Value& right) {
  const std::optional<int> comparison = comparePrimitives(left, right);
  return comparison.has_value() && *comparison <= 0;
}

}  // namespace bmts
