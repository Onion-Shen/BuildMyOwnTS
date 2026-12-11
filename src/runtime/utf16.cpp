#include "runtime/utf16.h"

#include <cstddef>

namespace bmts {
namespace {

constexpr char16_t kReplacement = 0xFFFD;
constexpr char32_t kMaxCodePoint = 0x10FFFF;

void appendCodePoint(std::string& out, char32_t codePoint) {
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

}  // namespace

Utf8DecodeResult decodeUtf8(std::string_view bytes) {
  Utf8DecodeResult result;
  result.text.reserve(bytes.size());

  std::size_t index = 0;
  while (index < bytes.size()) {
    const auto lead = static_cast<unsigned char>(bytes[index]);

    if (lead < 0x80) {
      result.text.push_back(static_cast<char16_t>(lead));
      ++index;
      continue;
    }

    std::size_t length = 0;
    char32_t codePoint = 0;
    char32_t minimum = 0;
    if (lead >= 0xC2 && lead <= 0xDF) {
      length = 2;
      codePoint = static_cast<char32_t>(lead & 0x1F);
      minimum = 0x80;
    } else if (lead >= 0xE0 && lead <= 0xEF) {
      length = 3;
      codePoint = static_cast<char32_t>(lead & 0x0F);
      minimum = 0x800;
    } else if (lead >= 0xF0 && lead <= 0xF4) {
      length = 4;
      codePoint = static_cast<char32_t>(lead & 0x07);
      minimum = 0x10000;
    } else {
      result.invalidOffsets.push_back(static_cast<std::uint32_t>(result.text.size()));
      result.text.push_back(kReplacement);
      ++index;
      continue;
    }

    if (index + length > bytes.size()) {
      result.invalidOffsets.push_back(static_cast<std::uint32_t>(result.text.size()));
      result.text.push_back(kReplacement);
      ++index;
      continue;
    }

    bool valid = true;
    for (std::size_t offset = 1; offset < length; ++offset) {
      const auto byte = static_cast<unsigned char>(bytes[index + offset]);
      if ((byte & 0xC0) != 0x80) {
        valid = false;
        break;
      }
      codePoint = (codePoint << 6) | static_cast<char32_t>(byte & 0x3F);
    }

    // 拒绝过长编码、代理项区间以及超过 U+10FFFF 的码点。
    if (!valid || codePoint < minimum || codePoint > kMaxCodePoint || isSurrogate(codePoint)) {
      result.invalidOffsets.push_back(static_cast<std::uint32_t>(result.text.size()));
      result.text.push_back(kReplacement);
      ++index;
      continue;
    }

    if (codePoint <= 0xFFFF) {
      result.text.push_back(static_cast<char16_t>(codePoint));
    } else {
      const char32_t rest = codePoint - 0x10000;
      result.text.push_back(static_cast<char16_t>(0xD800 + (rest >> 10)));
      result.text.push_back(static_cast<char16_t>(0xDC00 + (rest & 0x3FF)));
    }
    index += length;
  }

  return result;
}

std::string encodeUtf8(std::u16string_view text, std::uint32_t* errors) {
  std::string out;
  out.reserve(text.size());

  for (std::size_t index = 0; index < text.size(); ++index) {
    char32_t codePoint = text[index];
    if (isHighSurrogate(codePoint)) {
      if (index + 1 < text.size() && isLowSurrogate(text[index + 1])) {
        codePoint = combineSurrogates(codePoint, text[index + 1]);
        ++index;
      } else {
        if (errors != nullptr) {
          ++*errors;
        }
        codePoint = kReplacement;
      }
    } else if (isLowSurrogate(codePoint)) {
      if (errors != nullptr) {
        ++*errors;
      }
      codePoint = kReplacement;
    }
    appendCodePoint(out, codePoint);
  }

  return out;
}

}  // namespace bmts
