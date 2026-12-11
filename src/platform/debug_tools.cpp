#include "platform/debug_tools.h"

#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "bytecode/compiler.h"
#include "platform/native_loader.h"
#include "platform/static_modules.h"
#include "runtime/utf16.h"
#include "syntax/parser.h"

namespace bmts {

std::string DebugTarget::renderDiagnostics() const {
  std::string text;
  if (!source.has_value()) {
    return text;
  }
  for (const Diagnostic& diagnostic : diagnostics) {
    text += diagnostic.render(*source);
  }
  return text;
}

bool prepareDebugTarget(const std::string& path,
                        const std::vector<std::string>& modulePaths,
                        DebugTarget& target) {
  target.path = path;
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    target.loadError = "cannot read '" + path + "'";
    return false;
  }
  const std::string bytes{std::istreambuf_iterator<char>(input),
                          std::istreambuf_iterator<char>()};
  std::vector<std::uint32_t> invalidOffsets;
  SourceFile source = SourceFile::fromUtf8(path, bytes, &invalidOffsets);
  for (const std::uint32_t offset : invalidOffsets) {
    target.diagnostics.push_back(Diagnostic{Severity::Error, "invalid UTF-8 sequence",
                                            Span{offset, offset + 1}});
  }
  target.source = std::move(source);
  if (!target.diagnostics.empty()) {
    return false;
  }

  ParseResult parsed = parse(*target.source);
  if (!parsed.diagnostics.empty() || parsed.program == nullptr) {
    target.diagnostics = std::move(parsed.diagnostics);
    return false;
  }
  CompileOptions options;
  options.moduleMode =
      moduleModeForEntry(path, programHasModuleSyntax(*parsed.program));
  CompileResult compiled =
      compileProgram(*parsed.program, *target.source, target.heap, options);
  if (!compiled.diagnostics.empty() || compiled.module == nullptr) {
    target.diagnostics = std::move(compiled.diagnostics);
    return false;
  }
  target.module = std::move(compiled.module);

  target.loader = std::make_unique<ModuleLoader>();
  target.loader->setEntryPath(path);
  target.vm = std::make_unique<Vm>(target.heap);
  target.vm->setModuleHost(target.loader.get());
  std::string staticError;
  if (!registerStaticModules(*target.vm, &staticError)) {
    target.loadError = "cannot install static module: " + staticError;
    return false;
  }
  for (const std::string& modulePath : modulePaths) {
    std::string error;
    if (!loadNativeModule(*target.vm, modulePath, error)) {
      target.loadError = "cannot load module '" + modulePath + "': " + error;
      return false;
    }
  }

  target.debugger = std::make_unique<Debugger>(*target.vm);
  target.debugger->bindModule(*target.module);
  return true;
}

}  // namespace bmts
