#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "common/span.h"

namespace bmts {

// 已解码的源文件。
//
// JS 语义以 UTF-16 码元为单位定义，所以源码在边界处一次性解码，之后所有
// 偏移（Span、行号列号）都以码元计数，不再出现字节/码点/码元混用。
class SourceFile {
 public:
  struct LineColumn {
    std::uint32_t line = 1;    // 从 1 开始
    std::uint32_t column = 1;  // 从 1 开始，单位是 UTF-16 码元

    constexpr bool operator==(const LineColumn&) const = default;
  };

  SourceFile(std::string name, std::u16string text);

  // 解码失败时用 U+FFFD 替换，并把替换位置写入 invalidOffsets。
  static SourceFile fromUtf8(std::string name, std::string_view bytes,
                             std::vector<std::uint32_t>* invalidOffsets = nullptr);

  [[nodiscard]] const std::string& name() const { return name_; }
  [[nodiscard]] const std::u16string& text() const { return text_; }
  [[nodiscard]] std::uint32_t length() const;
  [[nodiscard]] std::uint32_t lineCount() const;

  // 偏移超出文件范围时钳制到 [0, length]。
  [[nodiscard]] LineColumn lineColumnAt(std::uint32_t offset) const;

  // lineNumber 从 1 开始。line() 不含行终止符，lineSpan() 含。
  // 行终止符遵循 ECMAScript：\n、\r、\r\n、U+2028、U+2029。
  [[nodiscard]] std::u16string_view line(std::uint32_t lineNumber) const;
  [[nodiscard]] Span lineSpan(std::uint32_t lineNumber) const;

 private:
  std::string name_;
  std::u16string text_;
  std::vector<std::uint32_t> lineStarts_;
};

}  // namespace bmts
