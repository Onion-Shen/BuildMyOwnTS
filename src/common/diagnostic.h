#pragma once

#include <string>
#include <string_view>

#include "common/span.h"

namespace bmts {

class SourceFile;

enum class Severity { Error, Warning, Note };

[[nodiscard]] std::string_view severityName(Severity severity);

struct Diagnostic {
  Severity severity = Severity::Error;
  std::string message;
  Span span;

  // 渲染成带行号与脱字符的文本；脱字符落在 span.begin 所在行的对应列。
  // M0 按“一个码元一列”对齐，宽字符（CJK、emoji）会让下划线轻微错位。
  [[nodiscard]] std::string render(const SourceFile& source) const;
};

}  // namespace bmts
