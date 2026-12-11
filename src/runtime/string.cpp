#include "runtime/string.h"

#include <cassert>

#include "runtime/utf16.h"

namespace bmts {

char16_t GcString::codeUnitAt(std::size_t index) const {
  assert(index < text_.size());
  return text_[index];
}

char32_t GcString::codePointAt(std::size_t index) const {
  assert(index < text_.size());
  const char16_t first = text_[index];
  if (isHighSurrogate(first) && index + 1 < text_.size() && isLowSurrogate(text_[index + 1])) {
    return combineSurrogates(first, text_[index + 1]);
  }
  // 与 JS 一致：没有配对时返回该码元自身的值（可能是代理项码点）。
  return first;
}

}  // namespace bmts
