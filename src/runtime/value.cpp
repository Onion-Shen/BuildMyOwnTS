#include "runtime/value.h"

#include <cmath>

namespace bmts {

bool Value::strictEquals(const Value& other) const {
  if (type_ != other.type_) {
    return false;
  }
  switch (type_) {
    case ValueType::Undefined:
    case ValueType::Uninitialized:
    case ValueType::Null:
      return true;
    case ValueType::Boolean:
      return payload_.boolean == other.payload_.boolean;
    case ValueType::Number:
      return payload_.number == other.payload_.number;
    case ValueType::String:
      return payload_.string->view() == other.payload_.string->view();
    case ValueType::Object:
      return payload_.object == other.payload_.object;
  }
  return false;
}

bool Value::sameValue(const Value& other) const {
  if (type_ != other.type_) {
    return false;
  }
  switch (type_) {
    case ValueType::Undefined:
    case ValueType::Uninitialized:
    case ValueType::Null:
      return true;
    case ValueType::Boolean:
      return payload_.boolean == other.payload_.boolean;
    case ValueType::Number: {
      const double left = payload_.number;
      const double right = other.payload_.number;
      if (std::isnan(left) && std::isnan(right)) {
        return true;
      }
      if (left == 0.0 && right == 0.0) {
        return std::signbit(left) == std::signbit(right);
      }
      return left == right;
    }
    case ValueType::String:
      return payload_.string->view() == other.payload_.string->view();
    case ValueType::Object:
      return payload_.object == other.payload_.object;
  }
  return false;
}

}  // namespace bmts
