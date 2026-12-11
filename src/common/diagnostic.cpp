#include "common/diagnostic.h"

#include <algorithm>
#include <cstddef>
#include <sstream>
#include <string>
#include <string_view>

#include "common/source.h"
#include "runtime/utf16.h"

namespace bmts {

std::string_view severityName(Severity severity) {
  switch (severity) {
    case Severity::Error:
      return "error";
    case Severity::Warning:
      return "warning";
    case Severity::Note:
      return "note";
  }
  return "error";
}

std::string Diagnostic::render(const SourceFile& source) const {
  const SourceFile::LineColumn position = source.lineColumnAt(span.begin);
  const Span lineSpan = source.lineSpan(position.line);
  const std::u16string_view lineText = source.line(position.line);

  const auto lineLength = static_cast<std::uint32_t>(lineText.size());
  const std::uint32_t beginInLine = span.begin >= lineSpan.begin ? span.begin - lineSpan.begin : 0;
  const std::uint32_t caretOffset = std::min(beginInLine, lineLength);

  const std::uint32_t lineEnd = lineSpan.begin + lineLength;
  const std::uint32_t clampedEnd = std::min(span.end, lineEnd);
  const std::uint32_t caretLength = clampedEnd > span.begin ? clampedEnd - span.begin : 1;

  const std::string lineLabel = std::to_string(position.line);
  const std::string gutter(lineLabel.size(), ' ');

  std::ostringstream out;
  out << severityName(severity) << ": " << message << '\n';
  out << " --> " << source.name() << ':' << position.line << ':' << (beginInLine + 1) << '\n';
  out << gutter << " |\n";
  out << lineLabel << " | " << encodeUtf8(lineText) << '\n';
  out << gutter << " | " << std::string(caretOffset, ' ') << std::string(caretLength, '^')
      << '\n';
  return out.str();
}

}  // namespace bmts
