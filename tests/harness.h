#pragma once

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "runtime/utf16.h"

// 零依赖测试框架：解释器要求全平台零第三方运行库，测试也不例外。
// 只需要 C++20 标准库；通过 BMTS_TEST 注册用例，main 由 harness.cpp 提供。

namespace bmts::test {

struct TestCase {
  const char* name;
  void (*run)();
};

std::vector<TestCase>& registry();

struct Registrar {
  Registrar(const char* name, void (*run)());
};

// 失败计数是全局的；main 通过每个用例前后的差值判断该用例是否通过。
inline int failures = 0;

void fail(const char* file, int line, const std::string& message);

template <typename T>
concept Streamable = requires(std::ostream& out, const T& value) { out << value; };

inline std::string quoteUtf16(std::u16string_view text) {
  return "\"" + encodeUtf8(text) + "\"";
}

// u"..." 字面量是 const char16_t[N]，单独匹配以打印可读内容。
template <std::size_t N>
std::string stringify(const char16_t (&value)[N]) {
  static_assert(N > 0, "string literals are always NUL terminated");
  return quoteUtf16(std::u16string_view(value, N - 1));
}

inline std::string stringify(const char16_t* value) {
  return quoteUtf16(value == nullptr ? std::u16string_view{} : std::u16string_view(value));
}

template <typename T>
std::string stringify(const T& value) {
  using Plain = std::remove_cvref_t<T>;
  if constexpr (std::is_same_v<Plain, std::u16string> ||
                std::is_same_v<Plain, std::u16string_view>) {
    return quoteUtf16(value);
  } else if constexpr (std::is_enum_v<Plain>) {
    return std::to_string(
        static_cast<long long>(static_cast<std::underlying_type_t<Plain>>(value)));
  } else if constexpr (std::is_same_v<Plain, bool>) {
    return value ? "true" : "false";
  } else if constexpr (Streamable<Plain>) {
    std::ostringstream out;
    out << value;
    return out.str();
  } else {
    return "<unprintable>";
  }
}

template <typename A, typename B>
bool checkEq(const A& actual, const B& expected, const char* file, int line,
             const char* expression) {
  if (actual == expected) {
    return true;
  }
  fail(file, line,
       std::string(expression) + " failed\n      actual:   " + stringify(actual) +
           "\n      expected: " + stringify(expected));
  return false;
}

template <typename A, typename B>
bool checkNe(const A& actual, const B& expected, const char* file, int line,
             const char* expression) {
  if (!(actual == expected)) {
    return true;
  }
  fail(file, line, std::string(expression) + " failed\n      both:     " + stringify(actual));
  return false;
}

template <typename T>
bool checkTrue(const T& value, const char* file, int line, const char* expression) {
  if (static_cast<bool>(value)) {
    return true;
  }
  fail(file, line, std::string(expression) + " failed\n      expected: true");
  return false;
}

template <typename T>
bool checkFalse(const T& value, const char* file, int line, const char* expression) {
  if (!static_cast<bool>(value)) {
    return true;
  }
  fail(file, line, std::string(expression) + " failed\n      expected: false");
  return false;
}

}  // namespace bmts::test

#define BMTS_TEST(suite, name)                                                        \
  static void suite##_##name##_impl();                                                \
  static const ::bmts::test::Registrar suite##_##name##_registrar(                    \
      #suite "." #name, &suite##_##name##_impl);                                      \
  static void suite##_##name##_impl()

#define BMTS_EXPECT_TRUE(condition) \
  ::bmts::test::checkTrue((condition), __FILE__, __LINE__, #condition)

#define BMTS_EXPECT_FALSE(condition) \
  ::bmts::test::checkFalse((condition), __FILE__, __LINE__, #condition)

#define BMTS_EXPECT_EQ(actual, expected) \
  ::bmts::test::checkEq((actual), (expected), __FILE__, __LINE__, #actual " == " #expected)

#define BMTS_EXPECT_NE(actual, expected) \
  ::bmts::test::checkNe((actual), (expected), __FILE__, __LINE__, #actual " != " #expected)

#define BMTS_ASSERT_TRUE(condition)                                            \
  do {                                                                         \
    if (!::bmts::test::checkTrue((condition), __FILE__, __LINE__, #condition)) \
      return;                                                                  \
  } while (false)

#define BMTS_ASSERT_FALSE(condition)                                            \
  do {                                                                          \
    if (!::bmts::test::checkFalse((condition), __FILE__, __LINE__, #condition)) \
      return;                                                                   \
  } while (false)

#define BMTS_ASSERT_EQ(actual, expected)                                             \
  do {                                                                               \
    if (!::bmts::test::checkEq((actual), (expected), __FILE__, __LINE__,             \
                               #actual " == " #expected))                           \
      return;                                                                        \
  } while (false)

#define BMTS_ASSERT_NE(actual, expected)                                             \
  do {                                                                               \
    if (!::bmts::test::checkNe((actual), (expected), __FILE__, __LINE__,             \
                               #actual " != " #expected))                           \
      return;                                                                        \
  } while (false)
