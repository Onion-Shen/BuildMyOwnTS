#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "bytecode/compiler.h"
#include "bytecode/disassembler.h"
#include "common/diagnostic.h"
#include "common/source.h"
#include "platform/debug_cli.h"
#include "platform/debug_server.h"
#include "platform/module_loader.h"
#include "platform/native_loader.h"
#include "platform/static_modules.h"
#include "runtime/conversions.h"
#include "runtime/gc.h"
#include "runtime/utf16.h"
#include "syntax/ast_printer.h"
#include "syntax/lexer.h"
#include "syntax/parser.h"
#include "syntax/token.h"
#include "vm/vm.h"

#ifndef BMTS_VERSION
#define BMTS_VERSION "0.0.0-dev"
#endif

namespace {

constexpr const char* kProgram = "bmts";
constexpr const char* kVersion = BMTS_VERSION;

void printUsage(std::ostream& out) {
  out << kProgram << ' ' << kVersion << "\n\n"
      << "Usage:\n"
      << "  bmts version             Print the runtime version\n"
      << "  bmts check <file>        Decode, lex and parse a source file, report diagnostics\n"
      << "  bmts tokens <file>       Dump the token stream (teaching aid)\n"
      << "  bmts ast <file>          Parse and print the AST (teaching aid)\n"
      << "  bmts disasm <file>       Compile a file and dump bytecode (teaching aid)\n"
      << "  bmts run [--module <path>]... <file>\n"
      << "                           Execute a script file; --module loads a native\n"
      << "                           extension before running (repeatable)\n"
      << "  bmts eval \"<expr>\"       Compile and evaluate one expression\n"
      << "  bmts debug [--batch <commands>] [--module <path>]... <file>\n"
      << "                           Text-mode debugger (break/run/next/step/bt/locals/print)\n"
      << "  bmts --debug-serve [--module <path>]... <file>\n"
      << "                           NDJSON debug server used by the DAP adapter\n"
      << "  bmts help                Show this help\n";
}

std::optional<std::string> readFile(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return std::nullopt;
  }
  return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

// 最多渲染 limit 条诊断，避免一个坏文件刷屏。
int reportDiagnostics(const std::vector<bmts::Diagnostic>& diagnostics,
                      const bmts::SourceFile& source, std::size_t limit = 10) {
  for (std::size_t index = 0; index < diagnostics.size() && index < limit; ++index) {
    std::cout << diagnostics[index].render(source);
  }
  if (diagnostics.size() > limit) {
    std::cout << "note: " << (diagnostics.size() - limit) << " more diagnostics omitted\n";
  }
  return 1;
}

std::string describeTokenValue(const bmts::Token& token) {
  std::ostringstream out;
  switch (token.type) {
    case bmts::TokenType::Identifier:
      out << bmts::encodeUtf8(token.value);
      break;
    case bmts::TokenType::Keyword:
      out << bmts::keywordName(token.keyword);
      break;
    case bmts::TokenType::Punctuator:
      out << bmts::punctuatorName(token.punctuator);
      break;
    case bmts::TokenType::Number:
      out << std::setprecision(17) << token.number;
      break;
    case bmts::TokenType::String:
    case bmts::TokenType::TemplateHead:
    case bmts::TokenType::TemplateMiddle:
    case bmts::TokenType::TemplateTail:
      out << '"' << bmts::encodeUtf8(token.value) << '"';
      break;
    case bmts::TokenType::Invalid:
      out << token.message;
      break;
    case bmts::TokenType::EndOfFile:
      out << "<eof>";
      break;
  }
  return out.str();
}

// M2：解码 + 词法 + 语法。字节码与执行在 M3 接入。
int checkFile(const std::string& path) {
  const std::optional<std::string> bytes = readFile(path);
  if (!bytes.has_value()) {
    std::cerr << kProgram << ": cannot read '" << path << "'\n";
    return 2;
  }

  std::vector<std::uint32_t> invalidOffsets;
  const bmts::SourceFile source = bmts::SourceFile::fromUtf8(path, *bytes, &invalidOffsets);
  if (!invalidOffsets.empty()) {
    std::vector<bmts::Diagnostic> diagnostics;
    for (const std::uint32_t offset : invalidOffsets) {
      diagnostics.push_back(
          bmts::Diagnostic{bmts::Severity::Error, "invalid UTF-8 sequence",
                           bmts::Span{offset, offset + 1}});
    }
    return reportDiagnostics(diagnostics, source);
  }

  bmts::TokenizeResult tokenized = bmts::tokenize(source);
  const std::size_t tokenCount = tokenized.tokens.empty() ? 0 : tokenized.tokens.size() - 1;
  if (!tokenized.diagnostics.empty()) {
    return reportDiagnostics(tokenized.diagnostics, source);
  }

  bmts::ParseResult parsed = bmts::parseTokens(std::move(tokenized.tokens));
  if (!parsed.diagnostics.empty()) {
    return reportDiagnostics(parsed.diagnostics, source);
  }

  const std::size_t statementCount = parsed.program ? parsed.program->body.size() : 0;
  std::cout << path << ": " << source.length() << " UTF-16 code units, " << source.lineCount()
            << " lines, " << tokenCount << " tokens, " << statementCount << " statements\n";
  return 0;
}

int listTokens(const std::string& path) {
  const std::optional<std::string> bytes = readFile(path);
  if (!bytes.has_value()) {
    std::cerr << kProgram << ": cannot read '" << path << "'\n";
    return 2;
  }

  std::vector<std::uint32_t> invalidOffsets;
  const bmts::SourceFile source = bmts::SourceFile::fromUtf8(path, *bytes, &invalidOffsets);
  if (!invalidOffsets.empty()) {
    std::vector<bmts::Diagnostic> diagnostics;
    for (const std::uint32_t offset : invalidOffsets) {
      diagnostics.push_back(
          bmts::Diagnostic{bmts::Severity::Error, "invalid UTF-8 sequence",
                           bmts::Span{offset, offset + 1}});
    }
    return reportDiagnostics(diagnostics, source);
  }

  const bmts::TokenizeResult result = bmts::tokenize(source);
  for (const bmts::Token& token : result.tokens) {
    const bmts::SourceFile::LineColumn position = source.lineColumnAt(token.span.begin);
    std::ostringstream location;
    location << position.line << ':' << position.column;
    std::cout << std::left << std::setw(10) << location.str() << std::setw(16)
              << bmts::tokenTypeName(token.type) << describeTokenValue(token) << '\n';
  }

  if (!result.diagnostics.empty()) {
    return reportDiagnostics(result.diagnostics, source);
  }
  return 0;
}

int printAst(const std::string& path) {
  const std::optional<std::string> bytes = readFile(path);
  if (!bytes.has_value()) {
    std::cerr << kProgram << ": cannot read '" << path << "'\n";
    return 2;
  }

  std::vector<std::uint32_t> invalidOffsets;
  const bmts::SourceFile source = bmts::SourceFile::fromUtf8(path, *bytes, &invalidOffsets);
  if (!invalidOffsets.empty()) {
    std::vector<bmts::Diagnostic> diagnostics;
    for (const std::uint32_t offset : invalidOffsets) {
      diagnostics.push_back(
          bmts::Diagnostic{bmts::Severity::Error, "invalid UTF-8 sequence",
                           bmts::Span{offset, offset + 1}});
    }
    return reportDiagnostics(diagnostics, source);
  }

  bmts::ParseResult parsed = bmts::parse(source);
  if (!parsed.diagnostics.empty()) {
    return reportDiagnostics(parsed.diagnostics, source);
  }
  if (!parsed.program) {
    return 1;
  }
  std::cout << bmts::formatAst(*parsed.program);
  return 0;
}

std::optional<bmts::SourceFile> loadSource(const std::string& path) {
  const std::optional<std::string> bytes = readFile(path);
  if (!bytes.has_value()) {
    std::cerr << kProgram << ": cannot read '" << path << "'\n";
    return std::nullopt;
  }
  std::vector<std::uint32_t> invalidOffsets;
  bmts::SourceFile source = bmts::SourceFile::fromUtf8(path, *bytes, &invalidOffsets);
  if (!invalidOffsets.empty()) {
    std::vector<bmts::Diagnostic> diagnostics;
    for (const std::uint32_t offset : invalidOffsets) {
      diagnostics.push_back(
          bmts::Diagnostic{bmts::Severity::Error, "invalid UTF-8 sequence",
                           bmts::Span{offset, offset + 1}});
    }
    reportDiagnostics(diagnostics, source);
    return std::nullopt;
  }
  return source;
}

// 解码 + 词法 + 语法 + 编译为字节码；失败时报告诊断并返回空。
// heap 由调用方持有，且必须比返回的 module 活得久（字符串常量住在堆里）。
std::optional<bmts::CompileResult> compileFile(const std::string& path, bmts::GcHeap& heap) {
  std::optional<bmts::SourceFile> source = loadSource(path);
  if (!source.has_value()) {
    return std::nullopt;
  }
  bmts::TokenizeResult tokenized = bmts::tokenize(*source);
  if (!tokenized.diagnostics.empty()) {
    reportDiagnostics(tokenized.diagnostics, *source);
    return std::nullopt;
  }
  bmts::ParseResult parsed = bmts::parseTokens(std::move(tokenized.tokens));
  if (!parsed.diagnostics.empty()) {
    reportDiagnostics(parsed.diagnostics, *source);
    return std::nullopt;
  }

  bmts::CompileOptions options;
  options.moduleMode =
      bmts::moduleModeForEntry(path, bmts::programHasModuleSyntax(*parsed.program));
  bmts::CompileResult compiled =
      bmts::compileProgram(*parsed.program, *source, heap, options);
  if (!compiled.diagnostics.empty()) {
    reportDiagnostics(compiled.diagnostics, *source);
    return std::nullopt;
  }
  return compiled;
}

int disassembleFile(const std::string& path) {
  bmts::GcHeap heap;
  std::optional<bmts::CompileResult> compiled = compileFile(path, heap);
  if (!compiled.has_value()) {
    return 1;
  }
  std::cout << bmts::disassemble(*compiled->module);
  return 0;
}

int runFile(const std::string& path, const std::vector<std::string>& modulePaths) {
  bmts::GcHeap heap;
  std::optional<bmts::CompileResult> compiled = compileFile(path, heap);
  if (!compiled.has_value()) {
    return 1;
  }
  bmts::ModuleLoader loader;
  loader.setEntryPath(path);
  bmts::Vm vm(heap);
  vm.setModuleHost(&loader);
  // 静态注册的模块在所有平台都可用；动态库只在桌面加载器里出现。
  std::string staticError;
  if (!bmts::registerStaticModules(vm, &staticError)) {
    std::cerr << kProgram << ": cannot install static module: " << staticError << '\n';
    return 1;
  }
  for (const std::string& modulePath : modulePaths) {
    std::string error;
    if (!bmts::loadNativeModule(vm, modulePath, error)) {
      std::cerr << kProgram << ": cannot load module '" << modulePath << "': " << error
                << '\n';
      return 1;
    }
  }
  const bmts::RunResult result = vm.run(*compiled->module);
  if (result.status == bmts::RunStatus::Paused) {
    // 没有挂调试器时不应发生；保留分支以便未来接入暂停协议。
    std::cerr << kProgram << ": execution paused unexpectedly\n";
    return 1;
  }
  if (result.status == bmts::RunStatus::Failed) {
    std::cerr << kProgram << ": runtime error: " << result.error << '\n';
    return 1;
  }
  return 0;
}

int evalExpression(const std::string& expression) {
  const bmts::Utf8DecodeResult decoded = bmts::decodeUtf8(expression);
  const bmts::SourceFile source("<eval>", decoded.text);
  bmts::ExpressionParseResult parsed = bmts::parseSingleExpression(source);
  if (!parsed.diagnostics.empty()) {
    return reportDiagnostics(parsed.diagnostics, source);
  }
  if (!parsed.expression) {
    return 1;
  }

  bmts::GcHeap heap;
  bmts::CompileResult compiled = bmts::compileExpression(*parsed.expression, source, heap);
  if (!compiled.diagnostics.empty()) {
    return reportDiagnostics(compiled.diagnostics, source);
  }

  bmts::Vm vm(heap);
  std::string staticError;
  if (!bmts::registerStaticModules(vm, &staticError)) {
    std::cerr << kProgram << ": cannot install static module: " << staticError << '\n';
    return 1;
  }
  const bmts::RunResult result = vm.run(*compiled.module);
  if (result.status == bmts::RunStatus::Failed) {
    std::cerr << kProgram << ": runtime error: " << result.error << '\n';
    return 1;
  }
  std::cout << bmts::encodeUtf8(bmts::toString(result.value)) << '\n';
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const std::vector<std::string> args(argv + 1, argv + argc);
  if (args.empty()) {
    printUsage(std::cout);
    return 0;
  }

  const std::string& command = args.front();
  if (command == "version" || command == "--version") {
    std::cout << kProgram << ' ' << kVersion << '\n';
    return 0;
  }
  if (command == "help" || command == "--help" || command == "-h") {
    printUsage(std::cout);
    return 0;
  }
  if (command == "eval") {
    if (args.size() != 2) {
      std::cerr << kProgram << ": eval expects exactly one expression\n";
      return 2;
    }
    return evalExpression(args[1]);
  }
  if (command == "run") {
    std::vector<std::string> modulePaths;
    std::string file;
    for (std::size_t index = 1; index < args.size(); ++index) {
      if (args[index] == "--module") {
        if (index + 1 >= args.size()) {
          std::cerr << kProgram << ": --module expects a library path\n";
          return 2;
        }
        modulePaths.push_back(args[++index]);
      } else if (file.empty()) {
        file = args[index];
      } else {
        std::cerr << kProgram << ": run expects exactly one file\n";
        return 2;
      }
    }
    if (file.empty()) {
      std::cerr << kProgram << ": run expects exactly one file\n";
      return 2;
    }
    return runFile(file, modulePaths);
  }
  if (command == "debug" || command == "--debug-serve") {
    std::vector<std::string> modulePaths;
    std::string file;
    std::string batchPath;
    for (std::size_t index = 1; index < args.size(); ++index) {
      if (args[index] == "--module") {
        if (index + 1 >= args.size()) {
          std::cerr << kProgram << ": --module expects a library path\n";
          return 2;
        }
        modulePaths.push_back(args[++index]);
      } else if (command == "debug" && args[index] == "--batch") {
        if (index + 1 >= args.size()) {
          std::cerr << kProgram << ": --batch expects a command file\n";
          return 2;
        }
        batchPath = args[++index];
      } else if (file.empty()) {
        file = args[index];
      } else {
        std::cerr << kProgram << ": " << command << " expects exactly one file\n";
        return 2;
      }
    }
    if (file.empty()) {
      std::cerr << kProgram << ": " << command << " expects exactly one file\n";
      return 2;
    }
    if (command == "--debug-serve") {
      return bmts::runDebugServer(file, modulePaths);
    }
    return bmts::runDebugCli(file, modulePaths, batchPath);
  }
  if (command == "check" || command == "tokens" || command == "ast" || command == "disasm") {
    if (args.size() != 2) {
      std::cerr << kProgram << ": " << command << " expects exactly one file\n";
      return 2;
    }
    if (command == "check") {
      return checkFile(args[1]);
    }
    if (command == "tokens") {
      return listTokens(args[1]);
    }
    if (command == "ast") {
      return printAst(args[1]);
    }
    return disassembleFile(args[1]);
  }

  std::cerr << kProgram << ": unknown command '" << command << "'\n";
  printUsage(std::cerr);
  return 2;
}
