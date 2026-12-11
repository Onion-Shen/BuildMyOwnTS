#include "syntax/lexer.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace bmts {
namespace {

bool isAsciiDigit(char16_t unit) { return unit >= u'0' && unit <= u'9'; }

bool isAsciiLetter(char16_t unit) {
  return (unit >= u'a' && unit <= u'z') || (unit >= u'A' && unit <= u'Z');
}

bool isAsciiHexDigit(char16_t unit) {
  return isAsciiDigit(unit) || (unit >= u'a' && unit <= u'f') || (unit >= u'A' && unit <= u'F');
}

int hexValue(char16_t unit) {
  if (unit >= u'0' && unit <= u'9') {
    return unit - u'0';
  }
  if (unit >= u'a' && unit <= u'f') {
    return unit - u'a' + 10;
  }
  return unit - u'A' + 10;
}

bool isLineTerminator(char16_t unit) {
  return unit == u'\n' || unit == u'\r' || unit == u'\u2028' || unit == u'\u2029';
}

bool isWhitespace(char16_t unit) {
  switch (unit) {
    case u' ':
    case u'\t':
    case u'\v':
    case u'\f':
    case u'\u00A0':
    case u'\uFEFF':  // BOM 在文件中间也按空白处理
    case u'\u1680':
    case u'\u202F':
    case u'\u205F':
    case u'\u3000':
      return true;
    default:
      break;
  }
  return unit >= u'\u2000' && unit <= u'\u200A';
}

// 近似 Unicode ID_Start：ASCII 字母、_、$，以及所有非空白/非行终止的高位码元。
// 这避免引入 Unicode 表，同时接受中文、日文等标识符；代价是个别符号类字符也会被
// 当成标识符，留待后续里程碑换成正式表。
bool isIdentifierStart(char16_t unit) {
  return unit == u'_' || unit == u'$' || isAsciiLetter(unit) ||
         (unit >= 0x80 && !isWhitespace(unit) && !isLineTerminator(unit));
}

bool isIdentifierPart(char16_t unit) {
  return isIdentifierStart(unit) || isAsciiDigit(unit) || unit == u'\u200C' || unit == u'\u200D';
}

bool isDigitForBase(char16_t unit, int base) {
  switch (base) {
    case 2:
      return unit == u'0' || unit == u'1';
    case 8:
      return unit >= u'0' && unit <= u'7';
    case 16:
      return isAsciiHexDigit(unit);
    default:
      return isAsciiDigit(unit);
  }
}

Keyword keywordFromText(std::u16string_view text) {
  struct Entry {
    std::u16string_view text;
    Keyword keyword;
  };
  static constexpr Entry kKeywords[] = {
      {u"await", Keyword::Await},       {u"break", Keyword::Break},
      {u"case", Keyword::Case},         {u"catch", Keyword::Catch},
      {u"class", Keyword::Class},       {u"const", Keyword::Const},
      {u"continue", Keyword::Continue}, {u"debugger", Keyword::Debugger},
      {u"default", Keyword::Default},   {u"delete", Keyword::Delete},
      {u"do", Keyword::Do},             {u"else", Keyword::Else},
      {u"enum", Keyword::Enum},         {u"export", Keyword::Export},
      {u"extends", Keyword::Extends},   {u"false", Keyword::False},
      {u"finally", Keyword::Finally},   {u"for", Keyword::For},
      {u"function", Keyword::Function}, {u"if", Keyword::If},
      {u"implements", Keyword::Implements}, {u"import", Keyword::Import},
      {u"in", Keyword::In},             {u"instanceof", Keyword::InstanceOf},
      {u"interface", Keyword::Interface}, {u"let", Keyword::Let},
      {u"new", Keyword::New},           {u"null", Keyword::Null},
      {u"package", Keyword::Package},   {u"private", Keyword::Private},
      {u"protected", Keyword::Protected}, {u"public", Keyword::Public},
      {u"return", Keyword::Return},     {u"static", Keyword::Static},
      {u"super", Keyword::Super},       {u"switch", Keyword::Switch},
      {u"this", Keyword::This},         {u"throw", Keyword::Throw},
      {u"true", Keyword::True},         {u"try", Keyword::Try},
      {u"typeof", Keyword::TypeOf},     {u"var", Keyword::Var},
      {u"void", Keyword::Void},         {u"while", Keyword::While},
      {u"with", Keyword::With},         {u"yield", Keyword::Yield},
  };
  for (const Entry& entry : kKeywords) {
    if (entry.text == text) {
      return entry.keyword;
    }
  }
  return Keyword::None;
}

struct PunctuatorEntry {
  std::u16string_view text;
  Punctuator punctuator;
};

// 按长度从长到短排列：前缀匹配时先命中更长的运算符。
constexpr PunctuatorEntry kPunctuators[] = {
    {u">>>=", Punctuator::GreaterGreaterGreaterAssign},
    {u"<<=", Punctuator::LessLessAssign},
    {u">>=", Punctuator::GreaterGreaterAssign},
    {u"===", Punctuator::EqualEqualEqual},
    {u"!==", Punctuator::BangEqualEqual},
    {u">>>", Punctuator::GreaterGreaterGreater},
    {u"...", Punctuator::DotDotDot},
    {u"**=", Punctuator::StarStarAssign},
    {u"=>", Punctuator::Arrow},
    {u"==", Punctuator::EqualEqual},
    {u"!=", Punctuator::BangEqual},
    {u"<=", Punctuator::LessThanEqual},
    {u">=", Punctuator::GreaterThanEqual},
    {u"++", Punctuator::PlusPlus},
    {u"--", Punctuator::MinusMinus},
    {u"<<", Punctuator::LessLess},
    {u">>", Punctuator::GreaterGreater},
    {u"&&", Punctuator::AmpersandAmpersand},
    {u"||", Punctuator::PipePipe},
    {u"**", Punctuator::StarStar},
    {u"+=", Punctuator::PlusAssign},
    {u"-=", Punctuator::MinusAssign},
    {u"*=", Punctuator::StarAssign},
    {u"/=", Punctuator::SlashAssign},
    {u"%=", Punctuator::PercentAssign},
    {u"&=", Punctuator::AmpersandAssign},
    {u"|=", Punctuator::PipeAssign},
    {u"^=", Punctuator::CaretAssign},
    {u"{", Punctuator::LeftBrace},
    {u"}", Punctuator::RightBrace},
    {u"(", Punctuator::LeftParen},
    {u")", Punctuator::RightParen},
    {u"[", Punctuator::LeftBracket},
    {u"]", Punctuator::RightBracket},
    {u".", Punctuator::Dot},
    {u";", Punctuator::Semicolon},
    {u",", Punctuator::Comma},
    {u"<", Punctuator::LessThan},
    {u">", Punctuator::GreaterThan},
    {u"+", Punctuator::Plus},
    {u"-", Punctuator::Minus},
    {u"*", Punctuator::Star},
    {u"/", Punctuator::Slash},
    {u"%", Punctuator::Percent},
    {u"&", Punctuator::Ampersand},
    {u"|", Punctuator::Pipe},
    {u"^", Punctuator::Caret},
    {u"!", Punctuator::Bang},
    {u"~", Punctuator::Tilde},
    {u"?", Punctuator::Question},
    {u":", Punctuator::Colon},
    {u"=", Punctuator::Assign},
};

// 十进制字面量 → double。必须正确舍入：逐位累加会让 0.000001 与 1e-6 得到
// 不同的 double，所以交给 strtod（扫描阶段已保证字符都属于十进制语法）。
double parseDecimalLiteral(std::u16string_view text) {
  std::string ascii;
  ascii.reserve(text.size());
  for (const char16_t unit : text) {
    ascii.push_back(static_cast<char>(unit));
  }
  return std::strtod(ascii.c_str(), nullptr);
}

}  // namespace

Lexer::Lexer(const SourceFile& source) : text_(source.text()) {}

char16_t Lexer::peek(std::size_t ahead) const {
  const std::size_t index = offset_ + ahead;
  return index < text_.size() ? text_[index] : u'\0';
}

Span Lexer::spanFrom(std::uint32_t begin) const {
  return Span{begin, static_cast<std::uint32_t>(offset_)};
}

Token Lexer::makeInvalid(std::uint32_t begin, std::string message) const {
  Token token;
  token.type = TokenType::Invalid;
  token.span = spanFrom(begin);
  token.message = std::move(message);
  return token;
}

Token Lexer::makePunctuator(Punctuator punctuator, std::uint32_t begin) const {
  Token token;
  token.type = TokenType::Punctuator;
  token.punctuator = punctuator;
  token.span = spanFrom(begin);
  return token;
}

Token Lexer::next() {
  // 跳过空白、行终止符与注释。块注释未闭合时直接返回错误 token。
  // lineBreak 会记录 trivia 中是否出现行终止符，供 parser 做 ASI。
  bool lineBreak = false;
  for (;;) {
    while (!atEnd() && (isWhitespace(peek()) || isLineTerminator(peek()))) {
      lineBreak = lineBreak || isLineTerminator(peek());
      ++offset_;
    }
    if (!atEnd() && peek() == u'/' && peek(1) == u'/') {
      offset_ += 2;
      while (!atEnd() && !isLineTerminator(peek())) {
        ++offset_;
      }
      continue;
    }
    if (!atEnd() && peek() == u'/' && peek(1) == u'*') {
      const auto begin = static_cast<std::uint32_t>(offset_);
      offset_ += 2;
      bool closed = false;
      while (!atEnd()) {
        if (peek() == u'*' && peek(1) == u'/') {
          offset_ += 2;
          closed = true;
          break;
        }
        lineBreak = lineBreak || isLineTerminator(peek());
        ++offset_;
      }
      if (!closed) {
        Token token = makeInvalid(begin, "unterminated block comment");
        token.precededByLineBreak = lineBreak;
        return token;
      }
      continue;
    }
    break;
  }

  const auto begin = static_cast<std::uint32_t>(offset_);
  Token token;
  if (atEnd()) {
    token.type = TokenType::EndOfFile;
    token.span = Span{begin, begin};
  } else {
    const char16_t unit = peek();
    if (isIdentifierStart(unit)) {
      token = lexIdentifier(begin);
    } else if (isAsciiDigit(unit) || (unit == u'.' && isAsciiDigit(peek(1)))) {
      token = lexNumber(begin);
    } else if (unit == u'\'' || unit == u'"') {
      token = lexString(begin, unit);
    } else if (unit == u'`') {
      token = lexTemplateStart(begin);
    } else if (unit == u'{') {
      ++offset_;
      if (!templates_.empty()) {
        ++templates_.back().braceDepth;
      }
      token = makePunctuator(Punctuator::LeftBrace, begin);
    } else if (unit == u'}') {
      if (!templates_.empty() && templates_.back().braceDepth == 0) {
        token = lexTemplateContinuation(begin);
      } else {
        if (!templates_.empty()) {
          --templates_.back().braceDepth;
        }
        ++offset_;
        token = makePunctuator(Punctuator::RightBrace, begin);
      }
    } else {
      token = lexPunctuator(begin);
    }
  }
  token.precededByLineBreak = lineBreak;
  return token;
}

Token Lexer::lexIdentifier(std::uint32_t begin) {
  const std::size_t start = offset_;
  while (!atEnd() && isIdentifierPart(peek())) {
    ++offset_;
  }

  std::u16string text = text_.substr(start, offset_ - start);
  const Keyword keyword = keywordFromText(text);

  Token token;
  token.span = spanFrom(begin);
  if (keyword != Keyword::None) {
    token.type = TokenType::Keyword;
    token.keyword = keyword;
  } else {
    token.type = TokenType::Identifier;
    token.value = std::move(text);
  }
  return token;
}

Token Lexer::lexNumber(std::uint32_t begin) {
  const std::size_t start = offset_;
  int base = 10;

  if (peek() == u'0' && (peek(1) == u'x' || peek(1) == u'X')) {
    base = 16;
    offset_ += 2;
  } else if (peek() == u'0' && (peek(1) == u'o' || peek(1) == u'O')) {
    base = 8;
    offset_ += 2;
  } else if (peek() == u'0' && (peek(1) == u'b' || peek(1) == u'B')) {
    base = 2;
    offset_ += 2;
  }

  if (base != 10) {
    const std::size_t digitsBegin = offset_;
    while (!atEnd() && isDigitForBase(peek(), base)) {
      ++offset_;
    }
    if (offset_ == digitsBegin) {
      return makeInvalid(begin, "expected digits after numeric base prefix");
    }
    if (peek() == u'n') {
      ++offset_;
      return makeInvalid(begin, "BigInt literals are not supported yet");
    }
    if (peek() == u'_') {
      ++offset_;
      return makeInvalid(begin, "numeric separators are not supported yet");
    }
    if (!atEnd() && isIdentifierStart(peek())) {
      ++offset_;
      return makeInvalid(begin, "invalid character after numeric literal");
    }

    double value = 0.0;
    for (std::size_t index = digitsBegin; index < offset_; ++index) {
      value = value * static_cast<double>(base) + static_cast<double>(hexValue(text_[index]));
    }
    Token token;
    token.type = TokenType::Number;
    token.number = value;
    token.span = spanFrom(begin);
    return token;
  }

  // 严格模式（TS 默认）：0 开头的多位十进制是旧式八进制，显式报错。
  if (peek() == u'0' && isAsciiDigit(peek(1))) {
    while (!atEnd() && isAsciiDigit(peek())) {
      ++offset_;
    }
    return makeInvalid(begin, "legacy octal literals are not supported (use a 0o prefix)");
  }

  while (!atEnd() && isAsciiDigit(peek())) {
    ++offset_;
  }
  if (peek() == u'.') {
    ++offset_;
    while (!atEnd() && isAsciiDigit(peek())) {
      ++offset_;
    }
  }
  if (peek() == u'e' || peek() == u'E') {
    ++offset_;
    if (peek() == u'+' || peek() == u'-') {
      ++offset_;
    }
    if (!isAsciiDigit(peek())) {
      return makeInvalid(begin, "missing digits in exponent");
    }
    while (!atEnd() && isAsciiDigit(peek())) {
      ++offset_;
    }
  }
  if (peek() == u'n') {
    ++offset_;
    return makeInvalid(begin, "BigInt literals are not supported yet");
  }
  if (peek() == u'_') {
    ++offset_;
    return makeInvalid(begin, "numeric separators are not supported yet");
  }
  if (!atEnd() && isIdentifierStart(peek())) {
    ++offset_;
    return makeInvalid(begin, "invalid character after numeric literal");
  }

  Token token;
  token.type = TokenType::Number;
  token.number =
      parseDecimalLiteral(std::u16string_view(text_).substr(start, offset_ - start));
  token.span = spanFrom(begin);
  return token;
}

Token Lexer::lexString(std::uint32_t begin, char16_t quote) {
  ++offset_;  // 开引号
  std::u16string cooked;
  std::u16string raw;
  std::string error;

  for (;;) {
    if (atEnd()) {
      return makeInvalid(begin, "unterminated string literal");
    }
    const char16_t unit = peek();
    if (unit == quote) {
      ++offset_;
      Token token;
      token.type = TokenType::String;
      token.span = spanFrom(begin);
      token.value = std::move(cooked);
      return token;
    }
    if (isLineTerminator(unit)) {
      // 不消费行终止符，让后续扫描从新行继续。
      return makeInvalid(begin, "unterminated string literal");
    }
    if (unit == u'\\') {
      if (!readEscape(cooked, raw, error)) {
        return makeInvalid(begin, error);
      }
      continue;
    }
    cooked.push_back(unit);
    ++offset_;
  }
}

bool Lexer::readEscape(std::u16string& cooked, std::u16string& raw, std::string& error) {
  offset_ += 1;  // 反斜杠
  raw.push_back(u'\\');
  if (atEnd()) {
    error = "unterminated escape sequence";
    return false;
  }

  const char16_t unit = peek();
  ++offset_;
  raw.push_back(unit);

  switch (unit) {
    case u'n':
      cooked.push_back(u'\n');
      return true;
    case u't':
      cooked.push_back(u'\t');
      return true;
    case u'r':
      cooked.push_back(u'\r');
      return true;
    case u'b':
      cooked.push_back(u'\b');
      return true;
    case u'f':
      cooked.push_back(u'\f');
      return true;
    case u'v':
      cooked.push_back(u'\v');
      return true;
    case u'0':
      if (isAsciiDigit(peek())) {
        error = "octal escape sequences are not supported";
        return false;
      }
      cooked.push_back(u'\0');
      return true;
    case u'8':
    case u'9':
      error = "octal escape sequences are not supported";
      return false;
    case u'x': {
      char32_t value = 0;
      for (int index = 0; index < 2; ++index) {
        if (!isAsciiHexDigit(peek())) {
          error = "invalid hexadecimal escape sequence";
          return false;
        }
        raw.push_back(peek());
        value = value * 16 + static_cast<char32_t>(hexValue(peek()));
        ++offset_;
      }
      cooked.push_back(static_cast<char16_t>(value));
      return true;
    }
    case u'u': {
      if (peek() == u'{') {
        raw.push_back(u'{');
        ++offset_;
        char32_t value = 0;
        int digits = 0;
        while (isAsciiHexDigit(peek()) && digits < 6) {
          raw.push_back(peek());
          value = value * 16 + static_cast<char32_t>(hexValue(peek()));
          ++offset_;
          ++digits;
        }
        if (digits == 0 || peek() != u'}') {
          error = "invalid Unicode escape sequence";
          return false;
        }
        raw.push_back(u'}');
        ++offset_;
        if (value > 0x10FFFF) {
          error = "Unicode code point out of range";
          return false;
        }
        if (value <= 0xFFFF) {
          cooked.push_back(static_cast<char16_t>(value));
        } else {
          const char32_t rest = value - 0x10000;
          cooked.push_back(static_cast<char16_t>(0xD800 + (rest >> 10)));
          cooked.push_back(static_cast<char16_t>(0xDC00 + (rest & 0x3FF)));
        }
        return true;
      }

      char32_t value = 0;
      for (int index = 0; index < 4; ++index) {
        if (!isAsciiHexDigit(peek())) {
          error = "invalid Unicode escape sequence";
          return false;
        }
        raw.push_back(peek());
        value = value * 16 + static_cast<char32_t>(hexValue(peek()));
        ++offset_;
      }
      cooked.push_back(static_cast<char16_t>(value));
      return true;
    }
    case u'\r':
      // 行延续：CRLF 视为一个终止符，raw 归一为 \n。
      if (peek() == u'\n') {
        ++offset_;
      }
      raw.back() = u'\n';
      return true;
    case u'\n':
    case u'\u2028':
    case u'\u2029':
      raw.back() = u'\n';
      return true;
    default:
      // NonEscapeCharacter：反斜杠被忽略，字符本身保留。
      cooked.push_back(unit);
      return true;
  }
}

Token Lexer::lexPunctuator(std::uint32_t begin) {
  // ES2020+ 语法给出明确错误，避免静默降级成看似合法的短 token。
  if (peek() == u'?') {
    if (peek(1) == u'?') {
      if (peek(2) == u'=') {
        offset_ += 3;
        return makeInvalid(begin, "logical assignment (\?\?=) is not supported yet");
      }
      offset_ += 2;
      return makeInvalid(begin, "nullish coalescing (\?\?) is not supported yet");
    }
    if (peek(1) == u'.' && !isAsciiDigit(peek(2))) {
      offset_ += 2;
      return makeInvalid(begin, "optional chaining (?.) is not supported yet");
    }
  }
  if (peek() == u'&' && peek(1) == u'&' && peek(2) == u'=') {
    offset_ += 3;
    return makeInvalid(begin, "logical assignment (&&=) is not supported yet");
  }
  if (peek() == u'|' && peek(1) == u'|' && peek(2) == u'=') {
    offset_ += 3;
    return makeInvalid(begin, "logical assignment (||=) is not supported yet");
  }
  if (peek() == u'#') {
    ++offset_;
    return makeInvalid(begin, "private names are not supported yet");
  }
  if (peek() == u'@') {
    ++offset_;
    return makeInvalid(begin, "decorators are not supported");
  }

  const std::u16string_view rest(text_.data() + offset_, text_.size() - offset_);
  for (const PunctuatorEntry& entry : kPunctuators) {
    if (rest.starts_with(entry.text)) {
      offset_ += entry.text.size();
      return makePunctuator(entry.punctuator, begin);
    }
  }

  const char16_t unit = peek();
  ++offset_;
  std::ostringstream message;
  message << "unexpected character U+" << std::uppercase << std::hex
          << static_cast<unsigned>(unit);
  return makeInvalid(begin, message.str());
}

Token Lexer::lexTemplateStart(std::uint32_t begin) {
  ++offset_;  // 反引号
  return scanTemplatePart(begin, true);
}

Token Lexer::lexTemplateContinuation(std::uint32_t begin) {
  ++offset_;  // 与 ${ 配对的 }
  templates_.pop_back();
  return scanTemplatePart(begin, false);
}

Token Lexer::scanTemplatePart(std::uint32_t begin, bool startsTemplate) {
  std::u16string cooked;
  std::u16string raw;
  std::string error;

  for (;;) {
    if (atEnd()) {
      return makeInvalid(begin, "unterminated template literal");
    }
    const char16_t unit = peek();

    if (unit == u'`') {
      ++offset_;
      Token token;
      token.type = TokenType::TemplateTail;
      token.span = spanFrom(begin);
      token.value = std::move(cooked);
      token.raw = std::move(raw);
      return token;
    }
    if (unit == u'$' && peek(1) == u'{') {
      offset_ += 2;
      templates_.push_back(TemplateFrame{});
      Token token;
      token.type = startsTemplate ? TokenType::TemplateHead : TokenType::TemplateMiddle;
      token.span = spanFrom(begin);
      token.value = std::move(cooked);
      token.raw = std::move(raw);
      return token;
    }
    if (unit == u'\\') {
      if (!readEscape(cooked, raw, error)) {
        return makeInvalid(begin, error);
      }
      continue;
    }
    if (isLineTerminator(unit)) {
      if (unit == u'\r') {
        ++offset_;
        if (!atEnd() && peek() == u'\n') {
          ++offset_;
        }
      } else {
        ++offset_;
      }
      // 模板的 cooked 与 raw 都把行终止符归一为 LF。
      cooked.push_back(u'\n');
      raw.push_back(u'\n');
      continue;
    }
    cooked.push_back(unit);
    raw.push_back(unit);
    ++offset_;
  }
}

TokenizeResult tokenize(const SourceFile& source) {
  Lexer lexer(source);
  TokenizeResult result;

  for (;;) {
    Token token = lexer.next();
    if (token.type == TokenType::Invalid) {
      result.diagnostics.push_back(Diagnostic{Severity::Error, token.message, token.span});
    }
    const bool atEnd = token.type == TokenType::EndOfFile;
    result.tokens.push_back(std::move(token));
    if (atEnd) {
      break;
    }
    // 防止病态输入产生无限诊断：词法器保证错误时至少前进一个码元。
    if (result.diagnostics.size() > 1000) {
      break;
    }
  }

  return result;
}

}  // namespace bmts
