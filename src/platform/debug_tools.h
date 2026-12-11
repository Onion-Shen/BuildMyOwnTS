#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "bytecode/bytecode.h"
#include "common/diagnostic.h"
#include "common/source.h"
#include "platform/module_loader.h"
#include "runtime/gc.h"
#include "vm/debugger.h"
#include "vm/vm.h"

namespace bmts {

// 一次调试会话的宿主：源码、字节码、VM 与调试核心。
// 成员顺序即生命周期：堆最先构造，VM/调试器最后析构；加载器必须比 VM 活得久。
struct DebugTarget {
  GcHeap heap;
  std::optional<SourceFile> source;
  std::unique_ptr<BytecodeModule> module;
  std::unique_ptr<ModuleLoader> loader;
  std::unique_ptr<Vm> vm;
  std::unique_ptr<Debugger> debugger;
  std::vector<Diagnostic> diagnostics;
  std::string loadError;
  std::string path;

  [[nodiscard]] bool ready() const { return vm != nullptr && debugger != nullptr; }
  [[nodiscard]] std::string renderDiagnostics() const;
};

// 读取、解析、编译并装配调试宿主。失败时 diagnostics/loadError 说明原因。
bool prepareDebugTarget(const std::string& path,
                        const std::vector<std::string>& modulePaths,
                        DebugTarget& target);

}  // namespace bmts
