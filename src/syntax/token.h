#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "common/span.h"

namespace bmts {

enum class TokenType : std::uint8_t {
  EndOfFile,
  Identifier,
  Keyword,
  Number,
  String,
  // 模板字符串被 `${` 切开的三个片段：
  //   `abc${      -> TemplateHead("abc")
  //   }def${      -> TemplateMiddle("def")
  //   }ghi`       -> TemplateTail("ghi")
  // 不含替换的 `abc` 直接是 TemplateTail。
  TemplateHead,
  TemplateMiddle,
  TemplateTail,
  Punctuator,
  // 词法错误；message 是给诊断用的说明。
  Invalid,
};

enum class Keyword : std::uint8_t {
  None,
  Await,
  Break,
  Case,
  Catch,
  Class,
  Const,
  Continue,
  Debugger,
  Default,
  Delete,
  Do,
  Else,
  Enum,
  Export,
  Extends,
  False,
  Finally,
  For,
  Function,
  If,
  Implements,
  Import,
  In,
  InstanceOf,
  Interface,
  Let,
  New,
  Null,
  Package,
  Private,
  Protected,
  Public,
  Return,
  Static,
  Super,
  Switch,
  This,
  Throw,
  True,
  Try,
  TypeOf,
  Var,
  Void,
  While,
  With,
  Yield,
};

enum class Punctuator : std::uint8_t {
  None,
  LeftBrace,
  RightBrace,
  LeftParen,
  RightParen,
  LeftBracket,
  RightBracket,
  Dot,
  DotDotDot,
  Semicolon,
  Comma,
  LessThan,
  GreaterThan,
  LessThanEqual,
  GreaterThanEqual,
  EqualEqual,
  BangEqual,
  EqualEqualEqual,
  BangEqualEqual,
  Plus,
  Minus,
  Star,
  Slash,
  Percent,
  StarStar,
  PlusPlus,
  MinusMinus,
  LessLess,
  GreaterGreater,
  GreaterGreaterGreater,
  Ampersand,
  Pipe,
  Caret,
  Bang,
  Tilde,
  AmpersandAmpersand,
  PipePipe,
  Question,
  Colon,
  Assign,
  PlusAssign,
  MinusAssign,
  StarAssign,
  SlashAssign,
  PercentAssign,
  StarStarAssign,
  LessLessAssign,
  GreaterGreaterAssign,
  GreaterGreaterGreaterAssign,
  AmpersandAssign,
  PipeAssign,
  CaretAssign,
  Arrow,
};

// 扁平 token：字段是否有效由 type 决定。教学上比 variant 更直观，
// 解析器按 type 读取对应字段。
struct Token {
  TokenType type = TokenType::EndOfFile;
  Span span;

  Keyword keyword = Keyword::None;          // type == Keyword
  Punctuator punctuator = Punctuator::None; // type == Punctuator
  double number = 0.0;                      // type == Number
  std::u16string value; // Identifier 的文本 / String 与模板的 cooked 值
  std::u16string raw;   // 模板的 raw 值（保留转义写法，行终止符归一为 \n）
  std::string message;  // type == Invalid

  // 该 token 之前是否跨过了行终止符（空白与块注释中的换行都算）。
  // parser 用它实现自动分号插入以及 return/throw/后缀 ++ 的受限产生式。
  bool precededByLineBreak = false;
};

[[nodiscard]] std::string_view tokenTypeName(TokenType type);
[[nodiscard]] std::string_view keywordName(Keyword keyword);
[[nodiscard]] std::string_view punctuatorName(Punctuator punctuator);

}  // namespace bmts
