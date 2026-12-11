#include "platform/json_lite.h"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bmts::jsonlite {
namespace {

void appendUtf8(std::string& out, char32_t codePoint) {
  if (codePoint <= 0x7F) {
    out.push_back(static_cast<char>(codePoint));
  } else if (codePoint <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
    out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
  } else if (codePoint <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
    out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
    out.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
  }
}

void writeEscaped(std::string& out, std::string_view text) {
  out += '"';
  for (const char raw : text) {
    const auto unit = static_cast<unsigned char>(raw);
    switch (unit) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      default:
        if (unit < 0x20) {
          static constexpr char kHex[] = "0123456789abcdef";
          out += "\\u00";
          out += kHex[(unit >> 4) & 0xF];
          out += kHex[unit & 0xF];
        } else {
          out.push_back(static_cast<char>(unit));
        }
        break;
    }
  }
  out += '"';
}

void writeNumber(std::string& out, double value) {
  if (!std::isfinite(value)) {
    out += "null";
    return;
  }
  if (value == std::floor(value) && std::fabs(value) < 1e15) {
    out += std::to_string(static_cast<long long>(value));
    return;
  }
  std::ostringstream stream;
  stream << std::setprecision(17) << value;
  out += stream.str();
}

void dumpInto(std::string& out, const Value& value) {
  switch (value.type) {
    case Value::Type::Null:
      out += "null";
      return;
    case Value::Type::Bool:
      out += value.boolean ? "true" : "false";
      return;
    case Value::Type::Number:
      writeNumber(out, value.number);
      return;
    case Value::Type::String:
      writeEscaped(out, value.text);
      return;
    case Value::Type::Array:
      out += '[';
      for (std::size_t index = 0; index < value.items.size(); ++index) {
        if (index > 0) {
          out += ',';
        }
        dumpInto(out, value.items[index]);
      }
      out += ']';
      return;
    case Value::Type::Object:
      out += '{';
      for (std::size_t index = 0; index < value.members.size(); ++index) {
        if (index > 0) {
          out += ',';
        }
        writeEscaped(out, value.members[index].first);
        out += ':';
        dumpInto(out, value.members[index].second);
      }
      out += '}';
      return;
  }
}

class Parser {
 public:
  explicit Parser(std::string_view text) : text_(text) {}

  std::optional<Value> parseDocument() {
    skipSpace();
    std::optional<Value> value = parseValue(0);
    if (!value.has_value()) {
      return std::nullopt;
    }
    skipSpace();
    if (position_ != text_.size()) {
      return std::nullopt;
    }
    return value;
  }

 private:
  void skipSpace() {
    while (position_ < text_.size()) {
      const unsigned char unit = static_cast<unsigned char>(text_[position_]);
      if (unit == ' ' || unit == '\t' || unit == '\r' || unit == '\n') {
        ++position_;
      } else {
        break;
      }
    }
  }

  bool consume(char expected) {
    if (position_ < text_.size() && text_[position_] == expected) {
      ++position_;
      return true;
    }
    return false;
  }

  std::optional<Value> parseValue(int depth) {
    if (depth > 64) {
      return std::nullopt;
    }
    skipSpace();
    if (position_ >= text_.size()) {
      return std::nullopt;
    }
    const char unit = text_[position_];
    if (unit == '{') {
      return parseObject(depth);
    }
    if (unit == '[') {
      return parseArray(depth);
    }
    if (unit == '"') {
      std::string text;
      if (!parseString(text)) {
        return std::nullopt;
      }
      return makeString(std::move(text));
    }
    if (unit == 't' && text_.substr(position_, 4) == "true") {
      position_ += 4;
      return makeBool(true);
    }
    if (unit == 'f' && text_.substr(position_, 5) == "false") {
      position_ += 5;
      return makeBool(false);
    }
    if (unit == 'n' && text_.substr(position_, 4) == "null") {
      position_ += 4;
      return makeNull();
    }
    return parseNumber();
  }

  std::optional<Value> parseObject(int depth) {
    ++position_;  // {
    Value result = makeObject();
    skipSpace();
    if (consume('}')) {
      return result;
    }
    while (true) {
      skipSpace();
      std::string key;
      if (!parseString(key)) {
        return std::nullopt;
      }
      skipSpace();
      if (!consume(':')) {
        return std::nullopt;
      }
      std::optional<Value> value = parseValue(depth + 1);
      if (!value.has_value()) {
        return std::nullopt;
      }
      result.members.emplace_back(std::move(key), std::move(*value));
      skipSpace();
      if (consume(',')) {
        continue;
      }
      if (consume('}')) {
        return result;
      }
      return std::nullopt;
    }
  }

  std::optional<Value> parseArray(int depth) {
    ++position_;  // [
    Value result = makeArray();
    skipSpace();
    if (consume(']')) {
      return result;
    }
    while (true) {
      std::optional<Value> value = parseValue(depth + 1);
      if (!value.has_value()) {
        return std::nullopt;
      }
      result.items.push_back(std::move(*value));
      skipSpace();
      if (consume(',')) {
        continue;
      }
      if (consume(']')) {
        return result;
      }
      return std::nullopt;
    }
  }

  bool parseString(std::string& out) {
    if (position_ >= text_.size() || text_[position_] != '"') {
      return false;
    }
    ++position_;
    while (position_ < text_.size()) {
      const char unit = text_[position_++];
      if (unit == '"') {
        return true;
      }
      if (unit != '\\') {
        out.push_back(unit);
        continue;
      }
      if (position_ >= text_.size()) {
        return false;
      }
      const char escape = text_[position_++];
      switch (escape) {
        case '"':
          out.push_back('"');
          break;
        case '\\':
          out.push_back('\\');
          break;
        case '/':
          out.push_back('/');
          break;
        case 'b':
          out.push_back('\b');
          break;
        case 'f':
          out.push_back('\f');
          break;
        case 'n':
          out.push_back('\n');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'u': {
          char32_t codePoint = 0;
          if (!parseHex4(codePoint)) {
            return false;
          }
          if (codePoint >= 0xD800 && codePoint <= 0xDBFF && position_ + 6 <= text_.size() &&
              text_[position_] == '\\' && text_[position_ + 1] == 'u') {
            const std::size_t saved = position_;
            position_ += 2;
            char32_t low = 0;
            if (parseHex4(low) && low >= 0xDC00 && low <= 0xDFFF) {
              codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (low - 0xDC00);
            } else {
              position_ = saved;
            }
          }
          appendUtf8(out, codePoint);
          break;
        }
        default:
          return false;
      }
    }
    return false;
  }

  bool parseHex4(char32_t& out) {
    if (position_ + 4 > text_.size()) {
      return false;
    }
    char32_t value = 0;
    for (int index = 0; index < 4; ++index) {
      const char unit = text_[position_++];
      value <<= 4;
      if (unit >= '0' && unit <= '9') {
        value |= static_cast<char32_t>(unit - '0');
      } else if (unit >= 'a' && unit <= 'f') {
        value |= static_cast<char32_t>(unit - 'a' + 10);
      } else if (unit >= 'A' && unit <= 'F') {
        value |= static_cast<char32_t>(unit - 'A' + 10);
      } else {
        return false;
      }
    }
    out = value;
    return true;
  }

  std::optional<Value> parseNumber() {
    const std::size_t start = position_;
    if (position_ < text_.size() && text_[position_] == '-') {
      ++position_;
    }
    bool digits = false;
    while (position_ < text_.size() &&
           std::isdigit(static_cast<unsigned char>(text_[position_])) != 0) {
      ++position_;
      digits = true;
    }
    if (position_ < text_.size() && text_[position_] == '.') {
      ++position_;
      while (position_ < text_.size() &&
             std::isdigit(static_cast<unsigned char>(text_[position_])) != 0) {
        ++position_;
        digits = true;
      }
    }
    if (!digits) {
      return std::nullopt;
    }
    if (position_ < text_.size() &&
        (text_[position_] == 'e' || text_[position_] == 'E')) {
      ++position_;
      if (position_ < text_.size() &&
          (text_[position_] == '+' || text_[position_] == '-')) {
        ++position_;
      }
      while (position_ < text_.size() &&
             std::isdigit(static_cast<unsigned char>(text_[position_])) != 0) {
        ++position_;
      }
    }
    const std::string number(text_.substr(start, position_ - start));
    return makeNumber(std::strtod(number.c_str(), nullptr));
  }

  std::string_view text_;
  std::size_t position_ = 0;
};

}  // namespace

const Value* Value::find(std::string_view key) const {
  for (const auto& member : members) {
    if (member.first == key) {
      return &member.second;
    }
  }
  return nullptr;
}

std::string Value::stringOr(std::string_view key, std::string fallback) const {
  const Value* found = find(key);
  return found != nullptr && found->isString() ? found->text : std::move(fallback);
}

double Value::numberOr(std::string_view key, double fallback) const {
  const Value* found = find(key);
  return found != nullptr && found->isNumber() ? found->number : fallback;
}

bool Value::boolOr(std::string_view key, bool fallback) const {
  const Value* found = find(key);
  return found != nullptr && found->isBool() ? found->boolean : fallback;
}

std::string Value::dump() const {
  std::string out;
  dumpInto(out, *this);
  return out;
}

std::optional<Value> Value::parse(std::string_view text) {
  Parser parser(text);
  return parser.parseDocument();
}

Value makeNull() { return Value{}; }

Value makeBool(bool value) {
  Value result;
  result.type = Value::Type::Bool;
  result.boolean = value;
  return result;
}

Value makeNumber(double value) {
  Value result;
  result.type = Value::Type::Number;
  result.number = value;
  return result;
}

Value makeString(std::string value) {
  Value result;
  result.type = Value::Type::String;
  result.text = std::move(value);
  return result;
}

Value makeArray(std::vector<Value> items) {
  Value result;
  result.type = Value::Type::Array;
  result.items = std::move(items);
  return result;
}

Value makeObject(std::vector<std::pair<std::string, Value>> members) {
  Value result;
  result.type = Value::Type::Object;
  result.members = std::move(members);
  return result;
}

Value object(std::initializer_list<std::pair<std::string, Value>> members) {
  Value result;
  result.type = Value::Type::Object;
  result.members.assign(members.begin(), members.end());
  return result;
}

}  // namespace bmts::jsonlite
