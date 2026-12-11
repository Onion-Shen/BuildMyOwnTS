#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bmts {

// JS 字符串由 UTF-16 码元组成；lone surrogate（孤立代理项）在内存中是合法值。
// 源码与原生扩展边界是 UTF-8，因此转换是显式的：非法 UTF-8 与孤立代理项
// 在边界处替换为 U+FFFD，与 WHATWG TextDecoder / TextEncoder 的行为一致。

constexpr bool isHighSurrogate(char32_t unit) { return unit >= 0xD800u && unit <= 0xDBFFu; }
constexpr bool isLowSurrogate(char32_t unit) { return unit >= 0xDC00u && unit <= 0xDFFFu; }
constexpr bool isSurrogate(char32_t unit) { return unit >= 0xD800u && unit <= 0xDFFFu; }

// 组合一个合法代理对；调用方必须保证 high/low 分别是高/低代理。
constexpr char32_t combineSurrogates(char32_t high, char32_t low) {
  return 0x10000u + ((high - 0xD800u) << 10) + (low - 0xDC00u);
}

struct Utf8DecodeResult {
  std::u16string text;
  // 替换发生时，U+FFFD 在 text 中的码元偏移，供诊断定位。
  std::vector<std::uint32_t> invalidOffsets;
};

// 解码规则：遇到非法序列时输出一个 U+FFFD 并前进一个字节，因此截断或以
// 非法字节开头的序列会产生多个 U+FFFD（WHATWG 解码器也是如此）。
Utf8DecodeResult decodeUtf8(std::string_view bytes);

// 编码时孤立代理项替换为 U+FFFD；errors 非空时累加替换次数。
std::string encodeUtf8(std::u16string_view text, std::uint32_t* errors = nullptr);

}  // namespace bmts
