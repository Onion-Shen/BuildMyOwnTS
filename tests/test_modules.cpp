#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

#include "bytecode/compiler.h"
#include "common/source.h"
#include "harness.h"
#include "platform/module_loader.h"
#include "syntax/lexer.h"
#include "syntax/parser.h"
#include "vm/vm.h"

namespace {

using namespace bmts;

std::string fixture(const std::string& relative) {
  return std::string(BMTS_FIXTURE_DIR) + "/" + relative;
}

struct EntryOutcome {
  bool ok = false;
  std::string output;
  std::string error;
};

// 与 CLI 的 run 路径一致：解析入口、按扩展名/package.json/模块语法选模式，
// 安装宿主加载器后执行。
EntryOutcome runEntry(const std::string& path, bool stressGc = false) {
  EntryOutcome outcome;
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    outcome.error = "cannot read '" + path + "'";
    return outcome;
  }
  const std::string bytes{std::istreambuf_iterator<char>(input),
                          std::istreambuf_iterator<char>()};
  const SourceFile source = SourceFile::fromUtf8(path, bytes);
  TokenizeResult tokenized = tokenize(source);
  if (!tokenized.diagnostics.empty()) {
    outcome.error = "lex failure";
    return outcome;
  }
  ParseResult parsed = parseTokens(std::move(tokenized.tokens));
  if (!parsed.diagnostics.empty() || parsed.program == nullptr) {
    outcome.error = "parse failure";
    return outcome;
  }

  GcHeap heap;
  CompileOptions options;
  options.moduleMode =
      moduleModeForEntry(path, programHasModuleSyntax(*parsed.program));
  CompileResult compiled =
      compileProgram(*parsed.program, source, heap, options);
  if (!compiled.diagnostics.empty() || compiled.module == nullptr) {
    outcome.error = "compile failure";
    return outcome;
  }

  ModuleLoader loader;
  loader.setEntryPath(path);
  Vm vm(heap);
  vm.setModuleHost(&loader);
  if (stressGc) {
    vm.heap().setStressCollect(true);
  }
  vm.setOutput([&outcome](std::string_view text) { outcome.output.append(text); });
  const RunResult result = vm.run(*compiled.module);
  outcome.ok = result.status == RunStatus::Completed;
  outcome.error = result.error;
  return outcome;
}

void expectEntry(const std::string& relative, const std::string& output,
                 bool stressGc = false) {
  const EntryOutcome outcome = runEntry(fixture(relative), stressGc);
  BMTS_EXPECT_TRUE(outcome.ok);
  if (!outcome.ok) {
    BMTS_EXPECT_EQ(outcome.error, std::string("<none>"));
    return;
  }
  BMTS_EXPECT_EQ(outcome.output, output);
}

}  // namespace

BMTS_TEST(modules, esm_default_named_namespace) {
  expectEntry("modules/entry_esm.mjs", "6 2 3 8\n");
}

BMTS_TEST(modules, reexport_from_and_star) {
  expectEntry("modules/entry_reexport.mjs", "3 6 3 11\n");
}

BMTS_TEST(modules, export_default_class) {
  expectEntry("modules/entry_export_default.mjs", "widget function widget\n");
}

BMTS_TEST(modules, commonjs_require) {
  expectEntry("modules/entry_cjs.cjs",
              "cjs ran object true\n10 15 true\n");
}

BMTS_TEST(modules, require_esm_returns_namespace) {
  expectEntry("modules/entry_cjs_esm.cjs", "3 function\n");
}

BMTS_TEST(modules, import_commonjs_default) {
  expectEntry("modules/entry_mixed.mjs", "99\n");
}

BMTS_TEST(modules, circular_imports_see_hoisted_functions) {
  expectEntry("modules/entry_cycle.mjs",
              "b sees function\na sees function b+a\na\n");
}

BMTS_TEST(modules, package_exports_and_subpath) {
  expectEntry("modules/pkg/entry.mjs", "demo 7 8\n", true);
}

BMTS_TEST(modules, package_require_condition) {
  expectEntry("modules/pkg/entry_require.cjs", "demo-cjs 21\n");
}

BMTS_TEST(modules, scoped_package_main) {
  expectEntry("modules/scoped/entry.mjs", "hi\n");
}

BMTS_TEST(modules, typescript_package_without_annotations) {
  expectEntry("modules/ts/entry.mjs", "42 6\n");
}

BMTS_TEST(modules, missing_module_reports_error) {
  const EntryOutcome outcome = runEntry(fixture("modules/entry_missing.mjs"));
  BMTS_EXPECT_FALSE(outcome.ok);
  BMTS_EXPECT_TRUE(outcome.error.find("cannot find module './nope.mjs'") !=
                   std::string::npos);
}

BMTS_TEST(modules, entry_mode_detection) {
  BMTS_EXPECT_TRUE(moduleModeForEntry(fixture("modules/entry_esm.mjs"), false) ==
                   ModuleMode::Esm);
  BMTS_EXPECT_TRUE(moduleModeForEntry(fixture("modules/entry_cjs.cjs"), true) ==
                   ModuleMode::CommonJs);
  BMTS_EXPECT_TRUE(moduleModeForEntry(fixture("modules/lib/math.mjs"), false) ==
                   ModuleMode::Esm);
  // 普通 .ts 脚本仍按 Script 编译，保持既有行为。
  BMTS_EXPECT_TRUE(moduleModeForEntry(fixture("script.ts"), false) ==
                   ModuleMode::Script);
  BMTS_EXPECT_TRUE(moduleModeForEntry(fixture("modules/ts/node_modules/ts-lib/index.ts"),
                                      false) == ModuleMode::Esm);
}
