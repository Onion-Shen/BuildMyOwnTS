#include "harness.h"

#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "common/source.h"
#include "syntax/lexer.h"
#include "syntax/token.h"

namespace bmts {
namespace {

bool hasDiagnostic(const TokenizeResult& result, std::string_view needle) {
  for (const Diagnostic& diagnostic : result.diagnostics) {
    if (diagnostic.message.find(needle) != std::string::npos) {
      return true;
    }
  }
  return false;
}

void expectTypes(const TokenizeResult& result, std::initializer_list<TokenType> types) {
  BMTS_ASSERT_EQ(result.tokens.size(), types.size());
  std::size_t index = 0;
  for (const TokenType type : types) {
    BMTS_EXPECT_EQ(result.tokens[index].type, type);
    ++index;
  }
}

bool nearlyEqual(double actual, double expected) {
  const double scale = std::fabs(expected) > 1.0 ? std::fabs(expected) : 1.0;
  return std::fabs(actual - expected) <= 1e-12 * scale;
}

BMTS_TEST(Lexer, SplitsKeywordsIdentifiersAndPunctuators) {
  const SourceFile source("t.ts", u"const answer = 42;");
  const TokenizeResult result = tokenize(source);

  expectTypes(result, {TokenType::Keyword, TokenType::Identifier, TokenType::Punctuator,
                       TokenType::Number, TokenType::Punctuator, TokenType::EndOfFile});
  BMTS_EXPECT_EQ(result.tokens[0].keyword, Keyword::Const);
  BMTS_EXPECT_EQ(result.tokens[1].value, u"answer");
  BMTS_EXPECT_EQ(result.tokens[2].punctuator, Punctuator::Assign);
  BMTS_EXPECT_EQ(result.tokens[3].number, 42.0);
  BMTS_EXPECT_EQ(result.tokens[4].punctuator, Punctuator::Semicolon);
  BMTS_EXPECT_TRUE(result.diagnostics.empty());
}

BMTS_TEST(Lexer, AcceptsUnicodeIdentifiers) {
  const SourceFile source("t.ts", u"变量 = 值;");
  const TokenizeResult result = tokenize(source);

  expectTypes(result, {TokenType::Identifier, TokenType::Punctuator, TokenType::Identifier,
                       TokenType::Punctuator, TokenType::EndOfFile});
  BMTS_EXPECT_EQ(result.tokens[0].value, u"变量");
  BMTS_EXPECT_EQ(result.tokens[2].value, u"值");
}

BMTS_TEST(Lexer, KeywordsAreCaseSensitive) {
  const SourceFile source("t.ts", u"Class class");
  const TokenizeResult result = tokenize(source);

  expectTypes(result, {TokenType::Identifier, TokenType::Keyword, TokenType::EndOfFile});
  BMTS_EXPECT_EQ(result.tokens[0].value, u"Class");
  BMTS_EXPECT_EQ(result.tokens[1].keyword, Keyword::Class);
}

BMTS_TEST(Lexer, ParsesNumericLiteralForms) {
  const SourceFile source("t.ts", u"0 12 1.5 .5 1e3 1E-2 0xFF 0o17 0b1010 2.5e2");
  const TokenizeResult result = tokenize(source);

  const double expected[] = {0.0, 12.0, 1.5, 0.5, 1000.0, 0.01, 255.0, 15.0, 10.0, 250.0};
  BMTS_ASSERT_EQ(result.tokens.size(), 11u);
  for (std::size_t index = 0; index < 10; ++index) {
    BMTS_ASSERT_EQ(result.tokens[index].type, TokenType::Number);
    BMTS_EXPECT_TRUE(nearlyEqual(result.tokens[index].number, expected[index]));
  }
  BMTS_EXPECT_TRUE(result.diagnostics.empty());
}

BMTS_TEST(Lexer, RejectsUnsupportedNumberForms) {
  BMTS_EXPECT_TRUE(hasDiagnostic(tokenize(SourceFile("t.ts", u"0777")), "legacy octal"));
  BMTS_EXPECT_TRUE(hasDiagnostic(tokenize(SourceFile("t.ts", u"0x")), "expected digits"));
  BMTS_EXPECT_TRUE(hasDiagnostic(tokenize(SourceFile("t.ts", u"1e")), "exponent"));
  BMTS_EXPECT_TRUE(hasDiagnostic(tokenize(SourceFile("t.ts", u"1n")), "BigInt"));
  BMTS_EXPECT_TRUE(hasDiagnostic(tokenize(SourceFile("t.ts", u"1_000")), "numeric separators"));
}

BMTS_TEST(Lexer, DecodesStringEscapes) {
  const SourceFile source("t.ts", u"'a\\n\\t\\x41\\u0042\\u{1F600}'");
  const TokenizeResult result = tokenize(source);

  BMTS_ASSERT_EQ(result.tokens.size(), 2u);
  BMTS_EXPECT_EQ(result.tokens[0].type, TokenType::String);
  BMTS_EXPECT_EQ(result.tokens[0].value, u"a\n\tAB\U0001F600");
  BMTS_EXPECT_TRUE(result.diagnostics.empty());
}

BMTS_TEST(Lexer, SupportsLineContinuationInStrings) {
  const SourceFile source("t.ts", u"'ab\\\r\ncd'");
  const TokenizeResult result = tokenize(source);

  BMTS_ASSERT_EQ(result.tokens.size(), 2u);
  BMTS_EXPECT_EQ(result.tokens[0].value, u"abcd");
  BMTS_EXPECT_TRUE(result.diagnostics.empty());
}

BMTS_TEST(Lexer, RejectsInvalidStringEscapes) {
  BMTS_EXPECT_TRUE(hasDiagnostic(tokenize(SourceFile("t.ts", u"'\\x1'")), "hexadecimal escape"));
  BMTS_EXPECT_TRUE(hasDiagnostic(tokenize(SourceFile("t.ts", u"'\\u{110000}'")), "out of range"));
  BMTS_EXPECT_TRUE(hasDiagnostic(tokenize(SourceFile("t.ts", u"'\\u12'")), "Unicode escape"));
  BMTS_EXPECT_TRUE(hasDiagnostic(tokenize(SourceFile("t.ts", u"'\\08'")), "octal escape"));
}

BMTS_TEST(Lexer, ReportsUnterminatedString) {
  const TokenizeResult result = tokenize(SourceFile("t.ts", u"'abc"));
  BMTS_EXPECT_TRUE(hasDiagnostic(result, "unterminated string"));
  BMTS_EXPECT_EQ(result.tokens.back().type, TokenType::EndOfFile);
}

BMTS_TEST(Lexer, SkipsComments) {
  const SourceFile source("t.ts", u"a // comment\nb /* block */ c");
  const TokenizeResult result = tokenize(source);

  expectTypes(result, {TokenType::Identifier, TokenType::Identifier, TokenType::Identifier,
                       TokenType::EndOfFile});
  BMTS_EXPECT_TRUE(result.diagnostics.empty());
}

BMTS_TEST(Lexer, ReportsUnterminatedBlockComment) {
  const TokenizeResult result = tokenize(SourceFile("t.ts", u"a /* b"));
  BMTS_EXPECT_TRUE(hasDiagnostic(result, "unterminated block comment"));
}

BMTS_TEST(Lexer, MatchesLongestPunctuator) {
  const SourceFile source("t.ts", u"a >>>= b === c => d ... e **= f");
  const TokenizeResult result = tokenize(source);

  expectTypes(result, {TokenType::Identifier, TokenType::Punctuator, TokenType::Identifier,
                       TokenType::Punctuator, TokenType::Identifier, TokenType::Punctuator,
                       TokenType::Identifier, TokenType::Punctuator, TokenType::Identifier,
                       TokenType::Punctuator, TokenType::Identifier, TokenType::EndOfFile});
  BMTS_EXPECT_EQ(result.tokens[1].punctuator, Punctuator::GreaterGreaterGreaterAssign);
  BMTS_EXPECT_EQ(result.tokens[3].punctuator, Punctuator::EqualEqualEqual);
  BMTS_EXPECT_EQ(result.tokens[5].punctuator, Punctuator::Arrow);
  BMTS_EXPECT_EQ(result.tokens[7].punctuator, Punctuator::DotDotDot);
  BMTS_EXPECT_EQ(result.tokens[9].punctuator, Punctuator::StarStarAssign);
}

BMTS_TEST(Lexer, LexesTemplateWithoutSubstitution) {
  const TokenizeResult result = tokenize(SourceFile("t.ts", u"`abc`"));

  BMTS_ASSERT_EQ(result.tokens.size(), 2u);
  BMTS_EXPECT_EQ(result.tokens[0].type, TokenType::TemplateTail);
  BMTS_EXPECT_EQ(result.tokens[0].value, u"abc");
  BMTS_EXPECT_EQ(result.tokens[0].raw, u"abc");
}

BMTS_TEST(Lexer, SplitsTemplateSubstitutions) {
  const TokenizeResult result = tokenize(SourceFile("t.ts", u"`a${b}c`"));

  expectTypes(result, {TokenType::TemplateHead, TokenType::Identifier, TokenType::TemplateTail,
                       TokenType::EndOfFile});
  BMTS_EXPECT_EQ(result.tokens[0].value, u"a");
  BMTS_EXPECT_EQ(result.tokens[1].value, u"b");
  BMTS_EXPECT_EQ(result.tokens[2].value, u"c");
}

BMTS_TEST(Lexer, LexesTemplateMiddleParts) {
  const TokenizeResult result = tokenize(SourceFile("t.ts", u"`a${b}c${d}e`"));

  expectTypes(result, {TokenType::TemplateHead, TokenType::Identifier, TokenType::TemplateMiddle,
                       TokenType::Identifier, TokenType::TemplateTail, TokenType::EndOfFile});
  BMTS_EXPECT_EQ(result.tokens[2].value, u"c");
  BMTS_EXPECT_EQ(result.tokens[4].value, u"e");
}

BMTS_TEST(Lexer, TracksNestedBracesInTemplateExpressions) {
  const TokenizeResult result = tokenize(SourceFile("t.ts", u"`a${ {x: 1} }b`"));

  expectTypes(result, {TokenType::TemplateHead, TokenType::Punctuator, TokenType::Identifier,
                       TokenType::Punctuator, TokenType::Number, TokenType::Punctuator,
                       TokenType::TemplateTail, TokenType::EndOfFile});
  BMTS_EXPECT_EQ(result.tokens[1].punctuator, Punctuator::LeftBrace);
  BMTS_EXPECT_EQ(result.tokens[5].punctuator, Punctuator::RightBrace);
  BMTS_EXPECT_EQ(result.tokens[6].value, u"b");
}

BMTS_TEST(Lexer, LexesNestedTemplates) {
  const TokenizeResult result = tokenize(SourceFile("t.ts", u"`a${`b${c}`}d`"));

  expectTypes(result, {TokenType::TemplateHead, TokenType::TemplateHead, TokenType::Identifier,
                       TokenType::TemplateTail, TokenType::TemplateTail, TokenType::EndOfFile});
  BMTS_EXPECT_EQ(result.tokens[0].value, u"a");
  BMTS_EXPECT_EQ(result.tokens[1].value, u"b");
  BMTS_EXPECT_EQ(result.tokens[3].value, u"");
  BMTS_EXPECT_EQ(result.tokens[4].value, u"d");
}

BMTS_TEST(Lexer, NormalizesTemplateLineEndings) {
  const TokenizeResult result = tokenize(SourceFile("t.ts", u"`a\r\nb`"));

  BMTS_ASSERT_EQ(result.tokens.size(), 2u);
  BMTS_EXPECT_EQ(result.tokens[0].value, u"a\nb");
  BMTS_EXPECT_EQ(result.tokens[0].raw, u"a\nb");
}

BMTS_TEST(Lexer, ReportsUnterminatedTemplate) {
  const TokenizeResult result = tokenize(SourceFile("t.ts", u"`abc"));
  BMTS_EXPECT_TRUE(hasDiagnostic(result, "unterminated template"));
  BMTS_EXPECT_EQ(result.tokens.back().type, TokenType::EndOfFile);
}

BMTS_TEST(Lexer, ReportsTemplateEscapeErrors) {
  const TokenizeResult result = tokenize(SourceFile("t.ts", u"`\\u{110000}`"));
  BMTS_EXPECT_TRUE(hasDiagnostic(result, "out of range"));
}

BMTS_TEST(Lexer, RejectsPostEs6Syntax) {
  BMTS_EXPECT_TRUE(hasDiagnostic(tokenize(SourceFile("t.ts", u"a ?? b")), "nullish"));
  BMTS_EXPECT_TRUE(hasDiagnostic(tokenize(SourceFile("t.ts", u"a?.b")), "optional chaining"));
  BMTS_EXPECT_TRUE(hasDiagnostic(tokenize(SourceFile("t.ts", u"#x")), "private names"));
  BMTS_EXPECT_TRUE(hasDiagnostic(tokenize(SourceFile("t.ts", u"@x")), "decorators"));
  BMTS_EXPECT_TRUE(hasDiagnostic(tokenize(SourceFile("t.ts", u"a &&= b")), "logical assignment"));
}

BMTS_TEST(Lexer, KeepsQuestionDotBeforeDigitAsTernary) {
  const TokenizeResult result = tokenize(SourceFile("t.ts", u"a?.5:b"));

  expectTypes(result, {TokenType::Identifier, TokenType::Punctuator, TokenType::Number,
                       TokenType::Punctuator, TokenType::Identifier, TokenType::EndOfFile});
  BMTS_EXPECT_TRUE(result.diagnostics.empty());
  BMTS_EXPECT_EQ(result.tokens[1].punctuator, Punctuator::Question);
  BMTS_EXPECT_EQ(result.tokens[2].number, 0.5);
}

BMTS_TEST(Lexer, RecordsTokenSpans) {
  const TokenizeResult result = tokenize(SourceFile("t.ts", u"let x;"));

  expectTypes(result, {TokenType::Keyword, TokenType::Identifier, TokenType::Punctuator,
                       TokenType::EndOfFile});
  BMTS_EXPECT_EQ(result.tokens[0].span, (Span{0, 3}));
  BMTS_EXPECT_EQ(result.tokens[1].span, (Span{4, 5}));
  BMTS_EXPECT_EQ(result.tokens[2].span, (Span{5, 6}));
  BMTS_EXPECT_EQ(result.tokens[3].span, (Span{6, 6}));
}

BMTS_TEST(Lexer, HandlesEmptyAndBomPrefixedSources) {
  const TokenizeResult empty = tokenize(SourceFile("t.ts", u""));
  expectTypes(empty, {TokenType::EndOfFile});
  BMTS_EXPECT_TRUE(empty.diagnostics.empty());

  const TokenizeResult bom = tokenize(SourceFile("t.ts", u"\uFEFFlet"));
  expectTypes(bom, {TokenType::Keyword, TokenType::EndOfFile});
  BMTS_EXPECT_EQ(bom.tokens[0].keyword, Keyword::Let);
}

}  // namespace
}  // namespace bmts
