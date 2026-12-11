#pragma once

#include <cstdint>

namespace bmts {

// 源码中的一个半开区间 [begin, end)，单位是 UTF-16 码元。
// 所有位置（诊断、AST、字节码行号）都使用同一套坐标，避免多处换算。
struct Span {
  std::uint32_t begin = 0;
  std::uint32_t end = 0;

  constexpr bool operator==(const Span&) const = default;

  [[nodiscard]] constexpr bool empty() const { return begin == end; }
  [[nodiscard]] constexpr std::uint32_t length() const { return end - begin; }

  static constexpr Span at(std::uint32_t offset) { return Span{offset, offset}; }
  [[nodiscard]] constexpr Span joined(Span other) const { return Span{begin, other.end}; }
};

}  // namespace bmts
