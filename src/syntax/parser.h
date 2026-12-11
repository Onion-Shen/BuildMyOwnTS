#pragma once

#include <memory>
#include <vector>

#include "common/diagnostic.h"
#include "common/source.h"
#include "syntax/ast.h"
#include "syntax/token.h"

namespace bmts {

struct ParseResult {
  std::unique_ptr<Program> program;
  std::vector<Diagnostic> diagnostics;  // 词法诊断（parse(source) 时）+ 语法诊断
};

struct ExpressionParseResult {
  ExprPtr expression;
  std::vector<Diagnostic> diagnostics;
};

// 解析整个文件。词法错误会先进入 diagnostics，随后仍尝试解析可用的 token。
ParseResult parse(const SourceFile& source);

// 解析已经扫描好的 token 流（必须以 EndOfFile 结尾；缺失时会补一个）。
ParseResult parseTokens(std::vector<Token> tokens);

// 解析单个表达式，供调试器 REPL / watch 使用；要求消耗到文件末尾。
ExpressionParseResult parseSingleExpression(const SourceFile& source);

}  // namespace bmts
