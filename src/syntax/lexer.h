#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "common/diagnostic.h"
#include "common/source.h"
#include "syntax/token.h"

namespace bmts {

// 单遍词法分析器。调用 next() 逐个产出 token；错误以 Invalid token 返回，
// 并保证每次调用都前进（或到达 EOF），因此调用方可以持续扫描并累积诊断。
class Lexer {
 public:
  explicit Lexer(const SourceFile& source);

  Token next();

 private:
  // 模板表达式中 `{`/`}` 的配对深度。`${` 入栈，配对的 `}` 出栈并继续扫描
  // 模板片段；嵌套模板会再压一层，天然支持相互嵌套。
  struct TemplateFrame {
    std::uint32_t braceDepth = 0;
  };

  [[nodiscard]] bool atEnd() const { return offset_ >= text_.size(); }
  [[nodiscard]] char16_t peek(std::size_t ahead = 0) const;
  [[nodiscard]] Span spanFrom(std::uint32_t begin) const;

  Token makeInvalid(std::uint32_t begin, std::string message) const;
  Token makePunctuator(Punctuator punctuator, std::uint32_t begin) const;

  Token lexIdentifier(std::uint32_t begin);
  Token lexNumber(std::uint32_t begin);
  Token lexString(std::uint32_t begin, char16_t quote);
  Token lexPunctuator(std::uint32_t begin);
  Token lexTemplateStart(std::uint32_t begin);
  Token lexTemplateContinuation(std::uint32_t begin);
  Token scanTemplatePart(std::uint32_t begin, bool startsTemplate);

  // 读取一个转义序列（offset_ 指向反斜杠）。成功时把 cooked 结果写入 cooked，
  // 原始写法写入 raw；失败时设置 error 并返回 false。
  bool readEscape(std::u16string& cooked, std::u16string& raw, std::string& error);

  const std::u16string& text_;
  std::size_t offset_ = 0;
  std::vector<TemplateFrame> templates_;
};

struct TokenizeResult {
  std::vector<Token> tokens;  // 以 EndOfFile 结尾
  std::vector<Diagnostic> diagnostics;
};

// 便捷入口：扫描整个文件并收集诊断。遇到词法错误会继续扫描，便于一次报告多处问题。
TokenizeResult tokenize(const SourceFile& source);

}  // namespace bmts
