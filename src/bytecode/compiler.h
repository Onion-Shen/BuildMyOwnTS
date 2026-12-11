#pragma once

#include <memory>
#include <vector>

#include "bytecode/bytecode.h"
#include "common/diagnostic.h"
#include "common/source.h"
#include "runtime/gc.h"
#include "syntax/ast.h"

namespace bmts {

// Script：普通脚本/表达式，不接受 import/export。
// Esm：ES 模块，main 带隐藏 exports 槽位，import/export 降级为模块操作。
// CommonJs：Node 风格包装器，额外提供 module/exports/__filename/__dirname，
// 顶层 this 指向 exports，并允许顶层 return。
enum class ModuleMode : std::uint8_t { Script, Esm, CommonJs };

struct CompileOptions {
  ModuleMode moduleMode = ModuleMode::Script;
};

struct CompileResult {
  std::unique_ptr<BytecodeModule> module;
  std::vector<Diagnostic> diagnostics;
};

// 字符串常量会被分配到 heap，因此 heap 必须比返回的 module 活得久。
CompileResult compileProgram(const Program& program, const SourceFile& source, GcHeap& heap,
                             CompileOptions options = {});

// 单表达式入口（REPL / watch / `bmts eval`）：编译为「求值后立即 Return」的 main。
CompileResult compileExpression(const Expr& expression, const SourceFile& source, GcHeap& heap);

}  // namespace bmts
