#include "common/source.h"

#include <algorithm>
#include <cassert>
#include <utility>

#include "runtime/utf16.h"

namespace bmts {

SourceFile::SourceFile(std::string name, std::u16string text)
    : name_(std::move(name)), text_(std::move(text)) {
  lineStarts_.push_back(0);
  for (std::size_t index = 0; index < text_.size(); ++index) {
    const char16_t unit = text_[index];
    if (unit == u'\r') {
      if (index + 1 < text_.size() && text_[index + 1] == u'\n') {
        ++index;
      }
      lineStarts_.push_back(static_cast<std::uint32_t>(index + 1));
    } else if (unit == u'\n' || unit == u'\u2028' || unit == u'\u2029') {
      lineStarts_.push_back(static_cast<std::uint32_t>(index + 1));
    }
  }
}

SourceFile SourceFile::fromUtf8(std::string name, std::string_view bytes,
                                std::vector<std::uint32_t>* invalidOffsets) {
  Utf8DecodeResult decoded = decodeUtf8(bytes);
  if (invalidOffsets != nullptr) {
    *invalidOffsets = std::move(decoded.invalidOffsets);
  }
  return SourceFile(std::move(name), std::move(decoded.text));
}

std::uint32_t SourceFile::length() const {
  return static_cast<std::uint32_t>(text_.size());
}

std::uint32_t SourceFile::lineCount() const {
  return static_cast<std::uint32_t>(lineStarts_.size());
}

SourceFile::LineColumn SourceFile::lineColumnAt(std::uint32_t offset) const {
  if (offset > length()) {
    offset = length();
  }
  // lineStarts_[0] == 0，所以 upper_bound 的结果至少比 begin 大 1。
  const auto it = std::upper_bound(lineStarts_.begin(), lineStarts_.end(), offset);
  const auto index = static_cast<std::size_t>(it - lineStarts_.begin()) - 1;
  return LineColumn{
      .line = static_cast<std::uint32_t>(index + 1),
      .column = static_cast<std::uint32_t>(offset - lineStarts_[index] + 1),
  };
}

Span SourceFile::lineSpan(std::uint32_t lineNumber) const {
  assert(lineNumber >= 1 && lineNumber <= lineCount());
  const std::uint32_t begin = lineStarts_[lineNumber - 1];
  const std::uint32_t end = lineNumber < lineCount() ? lineStarts_[lineNumber] : length();
  return Span{begin, end};
}

std::u16string_view SourceFile::line(std::uint32_t lineNumber) const {
  const Span span = lineSpan(lineNumber);
  std::uint32_t begin = span.begin;
  std::uint32_t end = span.end;

  if (end > begin && text_[end - 1] == u'\n') {
    --end;
  }
  if (end > begin && text_[end - 1] == u'\r') {
    --end;
  }
  if (end > begin) {
    const char16_t last = text_[end - 1];
    if (last == u'\u2028' || last == u'\u2029') {
      --end;
    }
  }

  return std::u16string_view(text_).substr(begin, static_cast<std::size_t>(end - begin));
}

}  // namespace bmts
