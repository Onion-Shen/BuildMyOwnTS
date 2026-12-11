#include "harness.h"

#include <iostream>
#include <string>
#include <string_view>

namespace bmts::test {

std::vector<TestCase>& registry() {
  // 函数内静态变量：注册发生在跨翻译单元的静态初始化阶段，避免顺序问题。
  static std::vector<TestCase> tests;
  return tests;
}

Registrar::Registrar(const char* name, void (*run)()) {
  registry().push_back(TestCase{name, run});
}

void fail(const char* file, int line, const std::string& message) {
  ++failures;
  std::cerr << file << ':' << line << ": failure\n  " << message << '\n';
}

}  // namespace bmts::test

int main(int argc, char** argv) {
  // 可选参数：只运行名字包含该子串的用例，方便本地聚焦调试。
  const std::string filter = argc > 1 ? argv[1] : std::string();
  int passed = 0;
  int failed = 0;

  for (const ::bmts::test::TestCase& test : ::bmts::test::registry()) {
    if (!filter.empty() && std::string_view(test.name).find(filter) == std::string_view::npos) {
      continue;
    }
    const int before = ::bmts::test::failures;
    test.run();
    if (::bmts::test::failures == before) {
      ++passed;
      std::cout << "[ PASSED ] " << test.name << '\n';
    } else {
      ++failed;
      std::cout << "[ FAILED ] " << test.name << '\n';
    }
  }

  std::cout << passed << " passed, " << failed << " failed\n";
  return failed == 0 ? 0 : 1;
}
