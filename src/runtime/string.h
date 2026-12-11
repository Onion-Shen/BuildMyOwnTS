#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "runtime/gc.h"

namespace bmts {

// GC 托管的字符串。内容始终保持为 UTF-16 码元序列，孤立代理项原样保留；
// 只有跨越 UTF-8 边界时才做替换。
class GcString final : public GcObject {
 public:
  explicit GcString(std::u16string_view text) : text_(text) {}

  [[nodiscard]] std::u16string_view view() const { return text_; }
  [[nodiscard]] std::size_t length() const { return text_.size(); }

  // 对应 JS 的 charCodeAt / codePointAt。索引越界属于调用方错误。
  [[nodiscard]] char16_t codeUnitAt(std::size_t index) const;
  [[nodiscard]] char32_t codePointAt(std::size_t index) const;

  [[nodiscard]] bool equals(std::u16string_view other) const { return text_ == other; }

 private:
  std::u16string text_;
};

}  // namespace bmts
