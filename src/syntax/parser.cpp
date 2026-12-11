#include "syntax/parser.h"

#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "syntax/lexer.h"

namespace bmts {
namespace {

std::u16string toU16(std::string_view text) {
  std::u16string result;
  result.reserve(text.size());
  for (const char ch : text) {
    result.push_back(static_cast<char16_t>(static_cast<unsigned char>(ch)));
  }
  return result;
}

bool isAssignmentPunctuator(Punctuator punctuator) {
  switch (punctuator) {
    case Punctuator::Assign:
    case Punctuator::PlusAssign:
    case Punctuator::MinusAssign:
    case Punctuator::StarAssign:
    case Punctuator::SlashAssign:
    case Punctuator::PercentAssign:
    case Punctuator::StarStarAssign:
    case Punctuator::LessLessAssign:
    case Punctuator::GreaterGreaterAssign:
    case Punctuator::GreaterGreaterGreaterAssign:
    case Punctuator::AmpersandAssign:
    case Punctuator::PipeAssign:
    case Punctuator::CaretAssign:
      return true;
    default:
      return false;
  }
}

AssignOp assignmentOpFor(Punctuator punctuator) {
  switch (punctuator) {
    case Punctuator::PlusAssign:
      return AssignOp::Add;
    case Punctuator::MinusAssign:
      return AssignOp::Subtract;
    case Punctuator::StarAssign:
      return AssignOp::Multiply;
    case Punctuator::SlashAssign:
      return AssignOp::Divide;
    case Punctuator::PercentAssign:
      return AssignOp::Remainder;
    case Punctuator::StarStarAssign:
      return AssignOp::Power;
    case Punctuator::LessLessAssign:
      return AssignOp::ShiftLeft;
    case Punctuator::GreaterGreaterAssign:
      return AssignOp::ShiftRight;
    case Punctuator::GreaterGreaterGreaterAssign:
      return AssignOp::ShiftRightUnsigned;
    case Punctuator::AmpersandAssign:
      return AssignOp::BitAnd;
    case Punctuator::PipeAssign:
      return AssignOp::BitOr;
    case Punctuator::CaretAssign:
      return AssignOp::BitXor;
    default:
      return AssignOp::Assign;
  }
}

// 二元运算符的优先级：数字越大越紧。指数运算单独处理（右结合且有语法限制）。
struct BinaryOpInfo {
  bool valid = false;
  bool logical = false;
  bool isAnd = false;
  BinaryOp op = BinaryOp::Add;
  int precedence = 0;
};

BinaryOpInfo binaryOpInfoFor(const Token& token, bool allowIn) {
  BinaryOpInfo info;
  if (token.type == TokenType::Keyword) {
    switch (token.keyword) {
      case Keyword::In:
        if (!allowIn) {
          return info;
        }
        info.valid = true;
        info.op = BinaryOp::In;
        info.precedence = 7;
        return info;
      case Keyword::InstanceOf:
        info.valid = true;
        info.op = BinaryOp::InstanceOf;
        info.precedence = 7;
        return info;
      default:
        return info;
    }
  }
  if (token.type != TokenType::Punctuator) {
    return info;
  }
  switch (token.punctuator) {
    case Punctuator::PipePipe:
      info.valid = true;
      info.logical = true;
      info.isAnd = false;
      info.precedence = 1;
      return info;
    case Punctuator::AmpersandAmpersand:
      info.valid = true;
      info.logical = true;
      info.isAnd = true;
      info.precedence = 2;
      return info;
    case Punctuator::Pipe:
      info.valid = true;
      info.op = BinaryOp::BitOr;
      info.precedence = 3;
      return info;
    case Punctuator::Caret:
      info.valid = true;
      info.op = BinaryOp::BitXor;
      info.precedence = 4;
      return info;
    case Punctuator::Ampersand:
      info.valid = true;
      info.op = BinaryOp::BitAnd;
      info.precedence = 5;
      return info;
    case Punctuator::EqualEqual:
      info.valid = true;
      info.op = BinaryOp::Equal;
      info.precedence = 6;
      return info;
    case Punctuator::BangEqual:
      info.valid = true;
      info.op = BinaryOp::NotEqual;
      info.precedence = 6;
      return info;
    case Punctuator::EqualEqualEqual:
      info.valid = true;
      info.op = BinaryOp::StrictEqual;
      info.precedence = 6;
      return info;
    case Punctuator::BangEqualEqual:
      info.valid = true;
      info.op = BinaryOp::StrictNotEqual;
      info.precedence = 6;
      return info;
    case Punctuator::LessThan:
      info.valid = true;
      info.op = BinaryOp::Less;
      info.precedence = 7;
      return info;
    case Punctuator::GreaterThan:
      info.valid = true;
      info.op = BinaryOp::Greater;
      info.precedence = 7;
      return info;
    case Punctuator::LessThanEqual:
      info.valid = true;
      info.op = BinaryOp::LessEqual;
      info.precedence = 7;
      return info;
    case Punctuator::GreaterThanEqual:
      info.valid = true;
      info.op = BinaryOp::GreaterEqual;
      info.precedence = 7;
      return info;
    case Punctuator::LessLess:
      info.valid = true;
      info.op = BinaryOp::ShiftLeft;
      info.precedence = 8;
      return info;
    case Punctuator::GreaterGreater:
      info.valid = true;
      info.op = BinaryOp::ShiftRight;
      info.precedence = 8;
      return info;
    case Punctuator::GreaterGreaterGreater:
      info.valid = true;
      info.op = BinaryOp::ShiftRightUnsigned;
      info.precedence = 8;
      return info;
    case Punctuator::Plus:
      info.valid = true;
      info.op = BinaryOp::Add;
      info.precedence = 9;
      return info;
    case Punctuator::Minus:
      info.valid = true;
      info.op = BinaryOp::Subtract;
      info.precedence = 9;
      return info;
    case Punctuator::Star:
      info.valid = true;
      info.op = BinaryOp::Multiply;
      info.precedence = 10;
      return info;
    case Punctuator::Slash:
      info.valid = true;
      info.op = BinaryOp::Divide;
      info.precedence = 10;
      return info;
    case Punctuator::Percent:
      info.valid = true;
      info.op = BinaryOp::Remainder;
      info.precedence = 10;
      return info;
    default:
      return info;
  }
}

bool isPropertyNameToken(const Token& token) {
  if (token.type == TokenType::Identifier || token.type == TokenType::String ||
      token.type == TokenType::Number || token.type == TokenType::Keyword) {
    return true;
  }
  return token.type == TokenType::Punctuator && token.punctuator == Punctuator::LeftBracket;
}

bool isSimpleTarget(const Expr& expr) {
  return expr.kind == ExprKind::Identifier || expr.kind == ExprKind::Member;
}

std::string targetMessage(const Expr& expr, const char* action) {
  if (expr.kind == ExprKind::ArrayLiteral || expr.kind == ExprKind::ObjectLiteral) {
    return "destructuring is not supported yet";
  }
  return std::string("invalid ") + action + " target";
}

class Parser {
 public:
  Parser(std::vector<Token> tokens, std::vector<Diagnostic> preexisting)
      : tokens_(std::move(tokens)), diagnostics_(std::move(preexisting)) {
    if (tokens_.empty() || tokens_.back().type != TokenType::EndOfFile) {
      Token eof;
      eof.type = TokenType::EndOfFile;
      if (!tokens_.empty()) {
        eof.span = Span::at(tokens_.back().span.end);
      }
      tokens_.push_back(eof);
    }
  }

  ParseResult parseProgram() {
    auto program = std::make_unique<Program>();
    program->span = Span{tokens_.front().span.begin, tokens_.back().span.end};

    while (!atEnd()) {
      const std::size_t before = index_;
      StmtPtr stmt = parseStatement(true);
      if (stmt) {
        program->body.push_back(std::move(stmt));
      } else {
        synchronize();
      }
      if (index_ == before) {
        if (atEnd()) {
          break;
        }
        advance();
      }
    }

    ParseResult result;
    result.program = std::move(program);
    result.diagnostics = std::move(diagnostics_);
    return result;
  }

  ExpressionParseResult parseSingle() {
    ExpressionParseResult result;
    result.expression = parseExpression(true);
    if (result.expression && !atEnd()) {
      errorAtCurrent("unexpected token after expression");
    }
    result.diagnostics = std::move(diagnostics_);
    return result;
  }

 private:
  // ------------------------------------------------------------ token helpers

  [[nodiscard]] bool atEnd() const { return current().type == TokenType::EndOfFile; }

  [[nodiscard]] const Token& current() const { return tokens_[index_]; }

  [[nodiscard]] const Token& peek(std::size_t ahead) const {
    const std::size_t target = index_ + ahead;
    return tokens_[target < tokens_.size() ? target : tokens_.size() - 1];
  }

  [[nodiscard]] const Token& previous() const {
    return tokens_[index_ == 0 ? 0 : index_ - 1];
  }

  const Token& advance() {
    const Token& token = current();
    if (!atEnd()) {
      ++index_;
    }
    return token;
  }

  [[nodiscard]] bool check(Punctuator punctuator) const {
    return current().type == TokenType::Punctuator && current().punctuator == punctuator;
  }

  [[nodiscard]] bool check(Keyword keyword) const {
    return current().type == TokenType::Keyword && current().keyword == keyword;
  }

  [[nodiscard]] bool check(TokenType type) const { return current().type == type; }

  [[nodiscard]] bool checkIdentifier() const { return current().type == TokenType::Identifier; }

  [[nodiscard]] bool checkIdentifierText(std::u16string_view text) const {
    return current().type == TokenType::Identifier && current().value == text;
  }

  bool match(Punctuator punctuator) {
    if (!check(punctuator)) {
      return false;
    }
    advance();
    return true;
  }

  bool match(Keyword keyword) {
    if (!check(keyword)) {
      return false;
    }
    advance();
    return true;
  }

  bool expect(Punctuator punctuator, const char* message) {
    if (match(punctuator)) {
      return true;
    }
    errorAtCurrent(message);
    return false;
  }

  // ------------------------------------------------------------- diagnostics

  void error(Span span, std::string message) {
    if (diagnostics_.size() >= 1000) {
      return;
    }
    diagnostics_.push_back(Diagnostic{Severity::Error, std::move(message), span});
  }

  void errorAtCurrent(std::string message) { error(current().span, std::move(message)); }

  void synchronize() {
    while (!atEnd()) {
      if (match(Punctuator::Semicolon)) {
        return;
      }
      if (check(Punctuator::RightBrace)) {
        return;
      }
      advance();
    }
  }

  void consumeSemicolon() {
    if (match(Punctuator::Semicolon)) {
      return;
    }
    // ASI：文件尾、块的 `}`、或当前 token 前有换行时允许省略分号。
    if (atEnd() || check(Punctuator::RightBrace) || current().precededByLineBreak) {
      return;
    }
    errorAtCurrent("expected ';' after statement");
  }

  void rewind(std::size_t index, std::size_t diagnosticCount) {
    index_ = index;
    diagnostics_.resize(diagnosticCount);
  }

  // ---------------------------------------------------------- node factories

  template <typename T>
  static std::unique_ptr<T> makeExpr(ExprKind kind, Span span) {
    auto node = std::make_unique<T>();
    node->kind = kind;
    node->span = span;
    return node;
  }

  template <typename T>
  static std::unique_ptr<T> makeStmt(StmtKind kind, Span span) {
    auto node = std::make_unique<T>();
    node->kind = kind;
    node->span = span;
    return node;
  }

  static std::u16string tokenName(const Token& token) {
    if (token.type == TokenType::Identifier) {
      return token.value;
    }
    if (token.type == TokenType::Keyword) {
      return toU16(keywordName(token.keyword));
    }
    return std::u16string();
  }

  static std::string describe(const Token& token) {
    switch (token.type) {
      case TokenType::EndOfFile:
        return "end of input";
      case TokenType::Identifier:
        return "identifier";
      case TokenType::Keyword:
        return "'" + std::string(keywordName(token.keyword)) + "'";
      case TokenType::Number:
        return "number";
      case TokenType::String:
        return "string literal";
      case TokenType::TemplateHead:
      case TokenType::TemplateMiddle:
      case TokenType::TemplateTail:
        return "template literal";
      case TokenType::Punctuator:
        return "'" + std::string(punctuatorName(token.punctuator)) + "'";
      case TokenType::Invalid:
        return "invalid token";
    }
    return "token";
  }

  // -------------------------------------------------------------- statements

  StmtPtr parseStatement(bool allowModule = false) {
    if (check(Punctuator::LeftBrace)) {
      std::unique_ptr<BlockStmt> block = parseBlock();
      return block;
    }
    if (check(Keyword::Var) || check(Keyword::Let) || check(Keyword::Const)) {
      return parseVariableStatement();
    }
    if (check(Keyword::If)) {
      return parseIf();
    }
    if (check(Keyword::While)) {
      return parseWhile();
    }
    if (check(Keyword::Do)) {
      return parseDoWhile();
    }
    if (check(Keyword::For)) {
      return parseFor();
    }
    if (check(Keyword::Return)) {
      return parseReturn();
    }
    if (check(Keyword::Break)) {
      return parseBreakOrContinue(true);
    }
    if (check(Keyword::Continue)) {
      return parseBreakOrContinue(false);
    }
    if (check(Keyword::Throw)) {
      return parseThrow();
    }
    if (check(Keyword::Try)) {
      return parseTry();
    }
    if (check(Keyword::Switch)) {
      return parseSwitch();
    }
    if (check(Keyword::Function)) {
      return parseFunctionDeclaration();
    }
    if (check(Keyword::Class)) {
      return parseClassDeclaration();
    }
    if (check(Keyword::Debugger)) {
      const Token& token = advance();
      consumeSemicolon();
      return makeStmt<DebuggerStmt>(StmtKind::Debugger,
                                    Span{token.span.begin, previous().span.end});
    }
    if (check(Keyword::With)) {
      errorAtCurrent("'with' statements are not supported");
      advance();
      return nullptr;
    }
    if (check(Keyword::Import) || check(Keyword::Export)) {
      if (allowModule) {
        return check(Keyword::Import) ? parseImportStatement() : parseExportStatement();
      }
      errorAtCurrent("import/export declarations are only allowed at the top level");
      advance();
      synchronize();
      return nullptr;
    }
    if (check(Keyword::Enum) || check(Keyword::Interface)) {
      errorAtCurrent("TypeScript declarations are not supported; run tsc first");
      advance();
      synchronize();
      return nullptr;
    }
    if (match(Punctuator::Semicolon)) {
      return makeStmt<EmptyStmt>(StmtKind::Empty, previous().span);
    }
    if (checkIdentifierText(u"async") &&
        ((peek(1).type == TokenType::Keyword && peek(1).keyword == Keyword::Function) ||
         (peek(1).type == TokenType::Identifier && peek(2).type == TokenType::Punctuator &&
          peek(2).punctuator == Punctuator::Arrow))) {
      errorAtCurrent("async functions are not supported yet");
      advance();
      synchronize();
      return nullptr;
    }
    if (checkIdentifier() && peek(1).type == TokenType::Punctuator &&
        peek(1).punctuator == Punctuator::Colon) {
      return parseLabeled();
    }
    return parseExpressionStatement();
  }

  std::unique_ptr<BlockStmt> parseBlock() {
    const Token& open = advance();
    auto block = makeStmt<BlockStmt>(StmtKind::Block, open.span);
    while (!check(Punctuator::RightBrace) && !atEnd()) {
      const std::size_t before = index_;
      StmtPtr stmt = parseStatement();
      if (stmt) {
        block->body.push_back(std::move(stmt));
      }
      if (index_ == before) {
        if (!atEnd()) {
          advance();
        }
      }
    }
    if (!match(Punctuator::RightBrace)) {
      errorAtCurrent("expected '}' to close block");
    }
    block->span.end = previous().span.end;
    return block;
  }

  StmtPtr parseVariableStatement() {
    const Token& kindToken = advance();
    VarKind varKind = VarKind::Var;
    if (kindToken.keyword == Keyword::Let) {
      varKind = VarKind::Let;
    } else if (kindToken.keyword == Keyword::Const) {
      varKind = VarKind::Const;
    }
    auto stmt = makeStmt<VariableStmt>(StmtKind::Variable, kindToken.span);
    stmt->varKind = varKind;
    if (!parseDeclaratorList(varKind, true, false, stmt->declarations)) {
      return nullptr;
    }
    stmt->span.end = previous().span.end;
    consumeSemicolon();
    stmt->span.end = previous().span.end;
    return stmt;
  }

  bool parseDeclaratorList(VarKind varKind, bool allowIn, bool allowMissingInit,
                           std::vector<Declarator>& declarations) {
    for (;;) {
      if (check(Punctuator::LeftBrace) || check(Punctuator::LeftBracket)) {
        errorAtCurrent("destructuring declarations are not supported yet");
        return false;
      }
      if (!checkIdentifier()) {
        errorAtCurrent("expected variable name");
        return false;
      }
      Declarator declarator;
      declarator.span = current().span;
      declarator.name = advance().value;
      if (match(Punctuator::Assign)) {
        declarator.init = parseAssignment(allowIn);
        if (!declarator.init) {
          return false;
        }
        declarator.span.end = declarator.init->span.end;
      } else if (varKind == VarKind::Const && !allowMissingInit) {
        error(declarator.span, "missing initializer in const declaration");
      }
      declarations.push_back(std::move(declarator));
      if (!match(Punctuator::Comma)) {
        return true;
      }
    }
  }

  void validateConstInitializers(const VariableStmt& stmt) {
    if (stmt.varKind != VarKind::Const) {
      return;
    }
    for (const Declarator& declarator : stmt.declarations) {
      if (!declarator.init) {
        error(declarator.span, "missing initializer in const declaration");
      }
    }
  }

  StmtPtr parseExpressionStatement() {
    ExprPtr expression = parseExpression(true);
    if (!expression) {
      return nullptr;
    }
    Span span = expression->span;
    auto stmt = makeStmt<ExpressionStmt>(StmtKind::Expression, span);
    stmt->expression = std::move(expression);
    consumeSemicolon();
    stmt->span.end = previous().span.end;
    return stmt;
  }

  StmtPtr parseLabeled() {
    const Token& labelToken = advance();
    advance();  // ':'
    StmtPtr body = parseStatement();
    if (!body) {
      return nullptr;
    }
    auto stmt = makeStmt<LabeledStmt>(StmtKind::Labeled, labelToken.span);
    stmt->label = labelToken.value;
    stmt->span.end = body->span.end;
    stmt->body = std::move(body);
    return stmt;
  }

  StmtPtr parseIf() {
    const Token& ifToken = advance();
    if (!expect(Punctuator::LeftParen, "expected '(' after 'if'")) {
      return nullptr;
    }
    ExprPtr test = parseExpression(true);
    if (!test) {
      return nullptr;
    }
    if (!expect(Punctuator::RightParen, "expected ')' after if condition")) {
      return nullptr;
    }
    StmtPtr consequent = parseStatement();
    if (!consequent) {
      return nullptr;
    }
    StmtPtr alternate;
    if (match(Keyword::Else)) {
      alternate = parseStatement();
      if (!alternate) {
        return nullptr;
      }
    }
    auto stmt = makeStmt<IfStmt>(StmtKind::If, Span{ifToken.span.begin, previous().span.end});
    stmt->test = std::move(test);
    stmt->consequent = std::move(consequent);
    stmt->alternate = std::move(alternate);
    return stmt;
  }

  StmtPtr parseWhile() {
    const Token& whileToken = advance();
    if (!expect(Punctuator::LeftParen, "expected '(' after 'while'")) {
      return nullptr;
    }
    ExprPtr test = parseExpression(true);
    if (!test) {
      return nullptr;
    }
    if (!expect(Punctuator::RightParen, "expected ')' after while condition")) {
      return nullptr;
    }
    StmtPtr body = parseStatement();
    if (!body) {
      return nullptr;
    }
    auto stmt = makeStmt<WhileStmt>(StmtKind::While,
                                    Span{whileToken.span.begin, body->span.end});
    stmt->test = std::move(test);
    stmt->body = std::move(body);
    return stmt;
  }

  StmtPtr parseDoWhile() {
    const Token& doToken = advance();
    StmtPtr body = parseStatement();
    if (!body) {
      return nullptr;
    }
    if (!match(Keyword::While)) {
      errorAtCurrent("expected 'while' after do-while body");
      return nullptr;
    }
    if (!expect(Punctuator::LeftParen, "expected '(' after 'while'")) {
      return nullptr;
    }
    ExprPtr test = parseExpression(true);
    if (!test) {
      return nullptr;
    }
    if (!expect(Punctuator::RightParen, "expected ')' after do-while condition")) {
      return nullptr;
    }
    consumeSemicolon();
    auto stmt = makeStmt<DoWhileStmt>(StmtKind::DoWhile,
                                      Span{doToken.span.begin, previous().span.end});
    stmt->body = std::move(body);
    stmt->test = std::move(test);
    return stmt;
  }

  StmtPtr parseFor() {
    const Token& forToken = advance();
    if (!expect(Punctuator::LeftParen, "expected '(' after 'for'")) {
      return nullptr;
    }
    if (match(Punctuator::Semicolon)) {
      return parseForRest(forToken.span, nullptr);
    }

    if (check(Keyword::Var) || check(Keyword::Let) || check(Keyword::Const)) {
      const Token& kindToken = advance();
      VarKind varKind = VarKind::Var;
      if (kindToken.keyword == Keyword::Let) {
        varKind = VarKind::Let;
      } else if (kindToken.keyword == Keyword::Const) {
        varKind = VarKind::Const;
      }
      auto init = makeStmt<VariableStmt>(StmtKind::Variable, kindToken.span);
      init->varKind = varKind;
      if (!parseDeclaratorList(varKind, false, true, init->declarations)) {
        return nullptr;
      }
      init->span.end = previous().span.end;

      if (check(Keyword::In) || checkIdentifierText(u"of")) {
        const bool isOf = checkIdentifierText(u"of");
        advance();
        return parseForInOf(forToken.span, isOf, std::move(init));
      }

      validateConstInitializers(*init);
      if (!expect(Punctuator::Semicolon, "expected ';' after for-loop initializer")) {
        return nullptr;
      }
      return parseForRest(forToken.span, std::move(init));
    }

    ExprPtr initExpression = parseExpression(false);
    if (!initExpression) {
      return nullptr;
    }
    if (check(Keyword::In) || checkIdentifierText(u"of")) {
      const bool isOf = checkIdentifierText(u"of");
      if (!isSimpleTarget(*initExpression)) {
        error(initExpression->span, targetMessage(*initExpression, "for-in/of loop"));
      }
      Span initSpan = initExpression->span;
      auto left = makeStmt<ExpressionStmt>(StmtKind::Expression, initSpan);
      left->expression = std::move(initExpression);
      advance();
      return parseForInOf(forToken.span, isOf, StmtPtr(std::move(left)));
    }

    Span initSpan = initExpression->span;
    auto init = makeStmt<ExpressionStmt>(StmtKind::Expression, initSpan);
    init->expression = std::move(initExpression);
    if (!expect(Punctuator::Semicolon, "expected ';' after for-loop initializer")) {
      return nullptr;
    }
    return parseForRest(forToken.span, std::move(init));
  }

  StmtPtr parseForRest(Span begin, StmtPtr init) {
    ExprPtr test;
    if (!check(Punctuator::Semicolon)) {
      test = parseExpression(true);
      if (!test) {
        return nullptr;
      }
    }
    if (!expect(Punctuator::Semicolon, "expected ';' after for-loop condition")) {
      return nullptr;
    }
    ExprPtr update;
    if (!check(Punctuator::RightParen)) {
      update = parseExpression(true);
      if (!update) {
        return nullptr;
      }
    }
    if (!expect(Punctuator::RightParen, "expected ')' after for-loop header")) {
      return nullptr;
    }
    StmtPtr body = parseStatement();
    if (!body) {
      return nullptr;
    }
    auto stmt = makeStmt<ForStmt>(StmtKind::For, Span{begin.begin, body->span.end});
    stmt->init = std::move(init);
    stmt->test = std::move(test);
    stmt->update = std::move(update);
    stmt->body = std::move(body);
    return stmt;
  }

  StmtPtr parseForInOf(Span begin, bool isOf, StmtPtr left) {
    if (left->kind == StmtKind::Variable) {
      auto& variable = static_cast<VariableStmt&>(*left);
      if (variable.declarations.size() != 1) {
        error(left->span, "for-in/of loop may declare only one variable");
      }
      for (const Declarator& declarator : variable.declarations) {
        if (declarator.init) {
          error(declarator.span, "for-in/of loop variable may not have an initializer");
        }
      }
    }
    ExprPtr right = isOf ? parseAssignment(true) : parseExpression(true);
    if (!right) {
      return nullptr;
    }
    if (!expect(Punctuator::RightParen, "expected ')' after for-in/of header")) {
      return nullptr;
    }
    StmtPtr body = parseStatement();
    if (!body) {
      return nullptr;
    }
    auto stmt = makeStmt<ForInOfStmt>(isOf ? StmtKind::ForOf : StmtKind::ForIn,
                                      Span{begin.begin, body->span.end});
    stmt->isOf = isOf;
    stmt->left = std::move(left);
    stmt->right = std::move(right);
    stmt->body = std::move(body);
    return stmt;
  }

  StmtPtr parseReturn() {
    const Token& returnToken = advance();
    ExprPtr argument;
    if (!current().precededByLineBreak && !check(Punctuator::Semicolon) &&
        !check(Punctuator::RightBrace) && !atEnd()) {
      argument = parseExpression(true);
      if (!argument) {
        return nullptr;
      }
    }
    auto stmt = makeStmt<ReturnStmt>(StmtKind::Return,
                                     Span{returnToken.span.begin, previous().span.end});
    stmt->argument = std::move(argument);
    consumeSemicolon();
    stmt->span.end = previous().span.end;
    return stmt;
  }

  StmtPtr parseBreakOrContinue(bool isBreak) {
    const Token& keywordToken = advance();
    std::u16string label;
    if (!current().precededByLineBreak && checkIdentifier()) {
      label = advance().value;
    }
    const Span span{keywordToken.span.begin, previous().span.end};
    StmtPtr stmt;
    if (isBreak) {
      auto node = makeStmt<BreakStmt>(StmtKind::Break, span);
      node->label = std::move(label);
      stmt = std::move(node);
    } else {
      auto node = makeStmt<ContinueStmt>(StmtKind::Continue, span);
      node->label = std::move(label);
      stmt = std::move(node);
    }
    consumeSemicolon();
    stmt->span.end = previous().span.end;
    return stmt;
  }

  StmtPtr parseThrow() {
    const Token& throwToken = advance();
    if (current().precededByLineBreak || check(Punctuator::Semicolon) ||
        check(Punctuator::RightBrace) || atEnd()) {
      errorAtCurrent("expected an expression after 'throw'");
      return nullptr;
    }
    ExprPtr argument = parseExpression(true);
    if (!argument) {
      return nullptr;
    }
    auto stmt = makeStmt<ThrowStmt>(StmtKind::Throw,
                                    Span{throwToken.span.begin, previous().span.end});
    stmt->argument = std::move(argument);
    consumeSemicolon();
    stmt->span.end = previous().span.end;
    return stmt;
  }

  StmtPtr parseTry() {
    const Token& tryToken = advance();
    if (!check(Punctuator::LeftBrace)) {
      errorAtCurrent("expected '{' after 'try'");
      return nullptr;
    }
    auto block = parseBlock();
    auto stmt = makeStmt<TryStmt>(StmtKind::Try,
                                  Span{tryToken.span.begin, block->span.end});
    stmt->block = std::move(block);
    if (match(Keyword::Catch)) {
      if (!expect(Punctuator::LeftParen, "expected '(' after 'catch'")) {
        return nullptr;
      }
      if (!checkIdentifier()) {
        errorAtCurrent("expected catch parameter");
        return nullptr;
      }
      stmt->catchParameter = advance().value;
      if (!expect(Punctuator::RightParen, "expected ')' after catch parameter")) {
        return nullptr;
      }
      auto handler = parseBlock();
      stmt->handler = std::move(handler);
    }
    if (match(Keyword::Finally)) {
      auto finalizer = parseBlock();
      stmt->finalizer = std::move(finalizer);
    }
    if (!stmt->handler && !stmt->finalizer) {
      error(tryToken.span, "expected 'catch' or 'finally' after 'try' block");
    }
    stmt->span.end = previous().span.end;
    return stmt;
  }

  StmtPtr parseSwitch() {
    const Token& switchToken = advance();
    if (!expect(Punctuator::LeftParen, "expected '(' after 'switch'")) {
      return nullptr;
    }
    ExprPtr discriminant = parseExpression(true);
    if (!discriminant) {
      return nullptr;
    }
    if (!expect(Punctuator::RightParen, "expected ')' after switch expression")) {
      return nullptr;
    }
    if (!expect(Punctuator::LeftBrace, "expected '{' after switch header")) {
      return nullptr;
    }

    auto stmt = makeStmt<SwitchStmt>(StmtKind::Switch, switchToken.span);
    stmt->discriminant = std::move(discriminant);
    bool sawDefault = false;

    while (!check(Punctuator::RightBrace) && !atEnd()) {
      SwitchClause clause;
      clause.span = current().span;
      if (match(Keyword::Case)) {
        clause.test = parseExpression(true);
        if (!clause.test) {
          return nullptr;
        }
        if (!expect(Punctuator::Colon, "expected ':' after case expression")) {
          return nullptr;
        }
      } else if (match(Keyword::Default)) {
        if (sawDefault) {
          error(previous().span, "duplicate default clause");
        }
        sawDefault = true;
        if (!expect(Punctuator::Colon, "expected ':' after 'default'")) {
          return nullptr;
        }
      } else {
        errorAtCurrent("expected 'case' or 'default' in switch body");
        while (!atEnd() && !check(Punctuator::RightBrace) && !check(Keyword::Case) &&
               !check(Keyword::Default)) {
          advance();
        }
        continue;
      }

      while (!atEnd() && !check(Punctuator::RightBrace) && !check(Keyword::Case) &&
             !check(Keyword::Default)) {
        const std::size_t before = index_;
        StmtPtr body = parseStatement();
        if (body) {
          clause.statements.push_back(std::move(body));
        }
        if (index_ == before) {
          if (!atEnd()) {
            advance();
          }
        }
      }
      clause.span.end = previous().span.end;
      stmt->clauses.push_back(std::move(clause));
    }

    if (!match(Punctuator::RightBrace)) {
      errorAtCurrent("expected '}' after switch body");
    }
    stmt->span.end = previous().span.end;
    return stmt;
  }

  // ---------------------------------------------------------- ES modules

  bool matchContextual(std::u16string_view text) {
    if (!checkIdentifierText(text)) {
      return false;
    }
    advance();
    return true;
  }

  bool expectContextual(std::u16string_view text, std::string message) {
    if (matchContextual(text)) {
      return true;
    }
    errorAtCurrent(std::move(message));
    return false;
  }

  bool parseModuleSource(std::u16string& source) {
    if (!check(TokenType::String)) {
      errorAtCurrent("expected a module specifier string");
      return false;
    }
    source = advance().value;
    return true;
  }

  // 导入/导出名允许 `default`；绑定名仍必须是普通标识符。
  bool parseModuleName(std::u16string& name) {
    if (checkIdentifier()) {
      name = advance().value;
      return true;
    }
    if (check(Keyword::Default)) {
      advance();
      name = u"default";
      return true;
    }
    errorAtCurrent("expected an identifier");
    return false;
  }

  bool parseImportBindingList(std::vector<ImportBinding>& bindings) {
    if (!expect(Punctuator::LeftBrace, "expected '{' after import")) {
      return false;
    }
    while (!check(Punctuator::RightBrace) && !atEnd()) {
      ImportBinding binding;
      binding.kind = ImportBinding::Kind::Named;
      const Span begin = current().span;
      if (!parseModuleName(binding.imported)) {
        return false;
      }
      binding.local = binding.imported;
      if (matchContextual(u"as")) {
        if (!checkIdentifier()) {
          errorAtCurrent("expected a local name after 'as'");
          return false;
        }
        binding.local = advance().value;
      } else if (binding.imported == u"default") {
        errorAtCurrent("'default' import requires a local name via 'as'");
        return false;
      }
      binding.span = Span{begin.begin, previous().span.end};
      bindings.push_back(std::move(binding));
      if (!match(Punctuator::Comma)) {
        break;
      }
    }
    return expect(Punctuator::RightBrace, "expected '}' after import list");
  }

  StmtPtr parseImportStatement() {
    const Token& importToken = advance();
    auto stmt = makeStmt<ImportStmt>(StmtKind::Import, importToken.span);

    if (check(TokenType::String)) {
      if (!parseModuleSource(stmt->source)) {
        return nullptr;
      }
      consumeSemicolon();
      stmt->span.end = previous().span.end;
      return stmt;
    }

    // `import type { A }` / `import type Foo from` 是 TypeScript 语法；
    // 合法的 `import type from "m"` 仍按默认导入解析。
    if (checkIdentifierText(u"type") &&
        ((peek(1).type == TokenType::Punctuator &&
          (peek(1).punctuator == Punctuator::LeftBrace ||
           peek(1).punctuator == Punctuator::Star)) ||
         (peek(1).type == TokenType::Identifier && peek(1).value != u"from"))) {
      errorAtCurrent("type-only imports are not supported; run tsc first");
      advance();
      synchronize();
      return nullptr;
    }

    bool parsedDefault = false;
    if (checkIdentifier()) {
      ImportBinding binding;
      binding.kind = ImportBinding::Kind::Default;
      binding.imported = u"default";
      binding.local = advance().value;
      binding.span = previous().span;
      stmt->bindings.push_back(std::move(binding));
      parsedDefault = true;
    }

    if (match(Punctuator::Comma)) {
      if (match(Punctuator::Star)) {
        if (!expectContextual(u"as", "expected 'as' after '*'")) {
          return nullptr;
        }
        if (!checkIdentifier()) {
          errorAtCurrent("expected a namespace name");
          return nullptr;
        }
        ImportBinding binding;
        binding.kind = ImportBinding::Kind::Namespace;
        binding.local = advance().value;
        binding.span = previous().span;
        stmt->bindings.push_back(std::move(binding));
      } else if (check(Punctuator::LeftBrace)) {
        if (!parseImportBindingList(stmt->bindings)) {
          return nullptr;
        }
      } else {
        errorAtCurrent("expected a namespace import or named import list");
        return nullptr;
      }
    } else if (!parsedDefault) {
      if (match(Punctuator::Star)) {
        if (!expectContextual(u"as", "expected 'as' after '*'")) {
          return nullptr;
        }
        if (!checkIdentifier()) {
          errorAtCurrent("expected a namespace name");
          return nullptr;
        }
        ImportBinding binding;
        binding.kind = ImportBinding::Kind::Namespace;
        binding.local = advance().value;
        binding.span = previous().span;
        stmt->bindings.push_back(std::move(binding));
      } else if (check(Punctuator::LeftBrace)) {
        if (!parseImportBindingList(stmt->bindings)) {
          return nullptr;
        }
      } else {
        errorAtCurrent("expected an import binding");
        return nullptr;
      }
    }

    if (!expectContextual(u"from", "expected 'from' in import declaration")) {
      return nullptr;
    }
    if (!parseModuleSource(stmt->source)) {
      return nullptr;
    }
    consumeSemicolon();
    stmt->span.end = previous().span.end;
    return stmt;
  }

  StmtPtr parseExportNamedList(const Token& exportToken) {
    auto stmt = makeStmt<ExportNamedStmt>(StmtKind::ExportNamed, exportToken.span);
    if (!expect(Punctuator::LeftBrace, "expected '{' after export")) {
      return nullptr;
    }
    while (!check(Punctuator::RightBrace) && !atEnd()) {
      ExportSpecifier specifier;
      const Span begin = current().span;
      if (!parseModuleName(specifier.local)) {
        return nullptr;
      }
      specifier.exported = specifier.local;
      if (matchContextual(u"as")) {
        if (!parseModuleName(specifier.exported)) {
          return nullptr;
        }
      }
      specifier.span = Span{begin.begin, previous().span.end};
      stmt->specifiers.push_back(std::move(specifier));
      if (!match(Punctuator::Comma)) {
        break;
      }
    }
    if (!expect(Punctuator::RightBrace, "expected '}' after export list")) {
      return nullptr;
    }
    if (matchContextual(u"from")) {
      stmt->hasSource = true;
      if (!parseModuleSource(stmt->source)) {
        return nullptr;
      }
    }
    consumeSemicolon();
    stmt->span.end = previous().span.end;
    return stmt;
  }

  StmtPtr parseExportDefault(const Token& exportToken) {
    auto stmt = makeStmt<ExportDefaultStmt>(StmtKind::ExportDefault, exportToken.span);
    if (check(Keyword::Function)) {
      stmt->declaration = parseFunctionDeclaration(true);
    } else if (check(Keyword::Class)) {
      stmt->declaration = parseClassDeclaration(true);
    } else {
      stmt->expression = parseAssignment(true);
      if (!stmt->expression) {
        return nullptr;
      }
      consumeSemicolon();
    }
    if (!stmt->declaration && !stmt->expression) {
      return nullptr;
    }
    stmt->span.end = previous().span.end;
    return stmt;
  }

  StmtPtr parseExportStatement() {
    const Token& exportToken = advance();
    if (match(Keyword::Default)) {
      return parseExportDefault(exportToken);
    }
    if (match(Punctuator::Star)) {
      auto stmt = makeStmt<ExportAllStmt>(StmtKind::ExportAll, exportToken.span);
      if (matchContextual(u"as")) {
        if (!checkIdentifier()) {
          errorAtCurrent("expected a namespace name");
          return nullptr;
        }
        stmt->hasNamespace = true;
        stmt->namespaceName = advance().value;
      }
      if (!expectContextual(u"from", "expected 'from' after 'export *'")) {
        return nullptr;
      }
      if (!parseModuleSource(stmt->source)) {
        return nullptr;
      }
      consumeSemicolon();
      stmt->span.end = previous().span.end;
      return stmt;
    }
    if (check(Punctuator::LeftBrace)) {
      return parseExportNamedList(exportToken);
    }

    StmtPtr declaration;
    if (check(Keyword::Var) || check(Keyword::Let) || check(Keyword::Const)) {
      declaration = parseVariableStatement();
    } else if (check(Keyword::Function)) {
      declaration = parseFunctionDeclaration(false);
    } else if (check(Keyword::Class)) {
      declaration = parseClassDeclaration(false);
    } else if (check(Keyword::Enum) || check(Keyword::Interface)) {
      errorAtCurrent("TypeScript declarations are not supported; run tsc first");
      advance();
      synchronize();
      return nullptr;
    } else {
      errorAtCurrent("unsupported export declaration");
      advance();
      synchronize();
      return nullptr;
    }
    if (!declaration) {
      return nullptr;
    }
    auto stmt = makeStmt<ExportNamedStmt>(StmtKind::ExportNamed, exportToken.span);
    stmt->declaration = std::move(declaration);
    stmt->span.end = stmt->declaration->span.end;
    return stmt;
  }

  StmtPtr parseFunctionDeclaration(bool allowAnonymous = false) {
    const Token& functionToken = advance();
    if (match(Punctuator::Star)) {
      error(previous().span, "generator functions are not supported yet");
    }
    std::u16string name;
    if (checkIdentifier()) {
      name = advance().value;
    } else if (!allowAnonymous) {
      errorAtCurrent("expected function name");
      return nullptr;
    }
    std::unique_ptr<FunctionExpr> function =
        parseFunctionBody(ExprKind::Function, functionToken.span, std::move(name));
    if (!function) {
      return nullptr;
    }
    auto stmt = makeStmt<FunctionDeclStmt>(StmtKind::Function, function->span);
    stmt->function = std::move(function);
    return stmt;
  }

  StmtPtr parseClassDeclaration(bool allowAnonymous = false) {
    std::unique_ptr<ClassExpr> classExpr = parseClass(!allowAnonymous);
    if (!classExpr) {
      return nullptr;
    }
    auto stmt = makeStmt<ClassDeclStmt>(StmtKind::Class, classExpr->span);
    stmt->classExpr = std::move(classExpr);
    return stmt;
  }

  std::unique_ptr<FunctionExpr> parseFunctionBody(ExprKind kind, Span begin,
                                                  std::u16string name) {
    auto function = makeExpr<FunctionExpr>(kind, begin);
    function->name = std::move(name);
    if (!parseParameterList(function->parameters, false)) {
      return nullptr;
    }
    auto body = parseBlock();
    if (!body) {
      return nullptr;
    }
    function->span.end = body->span.end;
    function->body = std::move(body);
    return function;
  }

  bool parseParameterList(std::vector<Parameter>& parameters, bool silent) {
    if (!match(Punctuator::LeftParen)) {
      if (!silent) {
        errorAtCurrent("expected '(' before parameters");
      }
      return false;
    }
    if (match(Punctuator::RightParen)) {
      return true;
    }
    for (;;) {
      Parameter parameter;
      parameter.span = current().span;
      if (check(Punctuator::DotDotDot)) {
        parameter.rest = true;
        advance();
      }
      if (check(Punctuator::LeftBrace) || check(Punctuator::LeftBracket)) {
        if (!silent) {
          errorAtCurrent("destructuring parameters are not supported yet");
        }
        return false;
      }
      if (!checkIdentifier()) {
        if (!silent) {
          errorAtCurrent("expected parameter name");
        }
        return false;
      }
      parameter.name = advance().value;
      parameter.span.end = previous().span.end;
      if (match(Punctuator::Assign)) {
        if (parameter.rest) {
          if (!silent) {
            errorAtCurrent("rest parameter may not have a default value");
          }
          return false;
        }
        parameter.defaultValue = parseAssignment(true);
        if (!parameter.defaultValue) {
          return false;
        }
        parameter.span.end = parameter.defaultValue->span.end;
      }
      parameters.push_back(std::move(parameter));
      if (parameter.rest) {
        if (!match(Punctuator::RightParen)) {
          if (!silent) {
            errorAtCurrent("rest parameter must be last");
          }
          return false;
        }
        return true;
      }
      if (match(Punctuator::Comma)) {
        if (check(Punctuator::RightParen)) {
          if (!silent) {
            errorAtCurrent("trailing comma is not allowed in parameter list");
          }
          return false;
        }
        continue;
      }
      if (!match(Punctuator::RightParen)) {
        if (!silent) {
          errorAtCurrent("expected ')' after parameters");
        }
        return false;
      }
      return true;
    }
  }

  // -------------------------------------------------------------- expressions

  ExprPtr parseExpression(bool allowIn) {
    ExprPtr first = parseAssignment(allowIn);
    if (!first) {
      return nullptr;
    }
    if (!check(Punctuator::Comma)) {
      return first;
    }
    auto sequence = makeExpr<SequenceExpr>(ExprKind::Sequence, first->span);
    sequence->expressions.push_back(std::move(first));
    while (match(Punctuator::Comma)) {
      ExprPtr next = parseAssignment(allowIn);
      if (!next) {
        return nullptr;
      }
      sequence->span.end = next->span.end;
      sequence->expressions.push_back(std::move(next));
    }
    return sequence;
  }

  ExprPtr parseAssignment(bool allowIn) {
    ExprPtr arrow;
    if (tryParseArrow(arrow, allowIn)) {
      return arrow;
    }
    if (current().type == TokenType::EndOfFile) {
      return nullptr;
    }

    ExprPtr left = parseConditional(allowIn);
    if (!left) {
      return nullptr;
    }
    if (current().type != TokenType::Punctuator ||
        !isAssignmentPunctuator(current().punctuator)) {
      return left;
    }

    const Token& opToken = advance();
    if (!isSimpleTarget(*left)) {
      error(left->span, targetMessage(*left, "assignment"));
    }
    ExprPtr right = parseAssignment(allowIn);
    if (!right) {
      return nullptr;
    }
    auto assignment = makeExpr<AssignmentExpr>(ExprKind::Assignment,
                                               Span{left->span.begin, right->span.end});
    assignment->op = assignmentOpFor(opToken.punctuator);
    assignment->target = std::move(left);
    assignment->value = std::move(right);
    return assignment;
  }

  // 判断从 lparenIndex 起的括号组之后是否紧跟 '=>'。参数表的静默回退会丢弃
  // 诊断，只有确认结构确实是箭头函数时才值得重新给出具体原因。
  [[nodiscard]] bool parenGroupIsArrowHead(std::size_t lparenIndex) const {
    int depth = 0;
    for (std::size_t index = lparenIndex; index < tokens_.size(); ++index) {
      const Token& token = tokens_[index];
      if (token.type == TokenType::EndOfFile) {
        return false;
      }
      if (token.type != TokenType::Punctuator) {
        continue;
      }
      if (token.punctuator == Punctuator::LeftParen) {
        ++depth;
      } else if (token.punctuator == Punctuator::RightParen) {
        --depth;
        if (depth == 0) {
          if (index + 1 >= tokens_.size()) {
            return false;
          }
          const Token& next = tokens_[index + 1];
          return next.type == TokenType::Punctuator && next.punctuator == Punctuator::Arrow &&
                 !next.precededByLineBreak;
        }
      }
    }
    return false;
  }

  bool tryParseArrow(ExprPtr& out, bool allowIn) {
    const std::size_t startIndex = index_;
    const std::size_t startDiagnostics = diagnostics_.size();
    const Span begin = current().span;
    std::vector<Parameter> parameters;

    if (checkIdentifier() && peek(1).type == TokenType::Punctuator &&
        peek(1).punctuator == Punctuator::Arrow) {
      if (peek(1).precededByLineBreak) {
        return false;
      }
      Parameter parameter;
      parameter.span = current().span;
      parameter.name = advance().value;
      parameters.push_back(std::move(parameter));
      advance();  // '=>'
    } else if (check(Punctuator::LeftParen)) {
      if (!parseParameterList(parameters, true)) {
        const bool destructuring =
            check(Punctuator::LeftBrace) || check(Punctuator::LeftBracket);
        const Span problem = current().span;
        rewind(startIndex, startDiagnostics);
        if (destructuring && parenGroupIsArrowHead(startIndex)) {
          error(problem, "destructuring parameters are not supported yet");
        }
        return false;
      }
      if (!check(Punctuator::Arrow) || current().precededByLineBreak) {
        rewind(startIndex, startDiagnostics);
        return false;
      }
      advance();  // '=>'
    } else {
      return false;
    }

    auto function = makeExpr<FunctionExpr>(ExprKind::Arrow, begin);
    function->parameters = std::move(parameters);
    if (check(Punctuator::LeftBrace)) {
      auto body = parseBlock();
      if (!body) {
        return false;
      }
      function->span.end = body->span.end;
      function->body = std::move(body);
    } else {
      ExprPtr body = parseAssignment(allowIn);
      if (!body) {
        return false;
      }
      function->span.end = body->span.end;
      function->expressionBody = std::move(body);
    }
    out = std::move(function);
    return true;
  }

  ExprPtr parseConditional(bool allowIn) {
    ExprPtr test = parseBinary(0, allowIn);
    if (!test) {
      return nullptr;
    }
    if (!match(Punctuator::Question)) {
      return test;
    }
    ExprPtr consequent = parseAssignment(true);
    if (!consequent) {
      return nullptr;
    }
    if (!expect(Punctuator::Colon, "expected ':' in conditional expression")) {
      return nullptr;
    }
    ExprPtr alternate = parseAssignment(allowIn);
    if (!alternate) {
      return nullptr;
    }
    auto conditional = makeExpr<ConditionalExpr>(ExprKind::Conditional,
                                                 Span{test->span.begin, alternate->span.end});
    conditional->test = std::move(test);
    conditional->consequent = std::move(consequent);
    conditional->alternate = std::move(alternate);
    return conditional;
  }

  ExprPtr parseBinary(int minPrecedence, bool allowIn) {
    ExprPtr left = parseExponent();
    if (!left) {
      return nullptr;
    }
    for (;;) {
      const BinaryOpInfo info = binaryOpInfoFor(current(), allowIn);
      if (!info.valid || info.precedence < minPrecedence) {
        break;
      }
      advance();
      ExprPtr right = parseBinary(info.precedence + 1, allowIn);
      if (!right) {
        return nullptr;
      }
      const Span span{left->span.begin, right->span.end};
      if (info.logical) {
        auto logical = makeExpr<LogicalExpr>(ExprKind::Logical, span);
        logical->isAnd = info.isAnd;
        logical->left = std::move(left);
        logical->right = std::move(right);
        left = std::move(logical);
      } else {
        auto binary = makeExpr<BinaryExpr>(ExprKind::Binary, span);
        binary->op = info.op;
        binary->left = std::move(left);
        binary->right = std::move(right);
        left = std::move(binary);
      }
    }
    return left;
  }

  ExprPtr parseExponent() {
    ExprPtr left = parseUnary();
    if (!left) {
      return nullptr;
    }
    if (!check(Punctuator::StarStar)) {
      return left;
    }
    // 规范要求 `**` 左侧不能是未加括号的一元表达式（-2 ** 2 是语法错误）。
    if (left->kind == ExprKind::Unary) {
      error(left->span, "unary expression cannot be the left operand of '**'");
    }
    advance();
    ExprPtr right = parseExponent();
    if (!right) {
      return nullptr;
    }
    auto binary = makeExpr<BinaryExpr>(ExprKind::Binary,
                                       Span{left->span.begin, right->span.end});
    binary->op = BinaryOp::Power;
    binary->left = std::move(left);
    binary->right = std::move(right);
    return binary;
  }

  ExprPtr parseUnary() {
    std::optional<UnaryOp> op;
    if (current().type == TokenType::Punctuator) {
      switch (current().punctuator) {
        case Punctuator::Bang:
          op = UnaryOp::Not;
          break;
        case Punctuator::Tilde:
          op = UnaryOp::BitNot;
          break;
        case Punctuator::Plus:
          op = UnaryOp::Plus;
          break;
        case Punctuator::Minus:
          op = UnaryOp::Minus;
          break;
        default:
          break;
      }
    } else if (current().type == TokenType::Keyword) {
      switch (current().keyword) {
        case Keyword::Delete:
          op = UnaryOp::Delete;
          break;
        case Keyword::Void:
          op = UnaryOp::Void;
          break;
        case Keyword::TypeOf:
          op = UnaryOp::Typeof;
          break;
        default:
          break;
      }
    }
    if (op.has_value()) {
      const Token& opToken = advance();
      ExprPtr operand = parseUnary();
      if (!operand) {
        return nullptr;
      }
      auto unary = makeExpr<UnaryExpr>(ExprKind::Unary,
                                       Span{opToken.span.begin, operand->span.end});
      unary->op = *op;
      unary->operand = std::move(operand);
      return unary;
    }
    if (check(Keyword::Await)) {
      errorAtCurrent("async/await is not supported yet");
      advance();
      return parseUnary();
    }
    return parseUpdate();
  }

  ExprPtr parseUpdate() {
    if (check(Punctuator::PlusPlus) || check(Punctuator::MinusMinus)) {
      const Token& opToken = advance();
      ExprPtr operand = parseUnary();
      if (!operand) {
        return nullptr;
      }
      if (!isSimpleTarget(*operand)) {
        error(operand->span, targetMessage(*operand, "update expression"));
      }
      auto update = makeExpr<UpdateExpr>(ExprKind::Update,
                                         Span{opToken.span.begin, operand->span.end});
      update->op = opToken.punctuator == Punctuator::PlusPlus ? UpdateOp::Increment
                                                              : UpdateOp::Decrement;
      update->prefix = true;
      update->operand = std::move(operand);
      return update;
    }

    ExprPtr expression = parseLeftHandSide();
    if (!expression) {
      return nullptr;
    }
    if ((check(Punctuator::PlusPlus) || check(Punctuator::MinusMinus)) &&
        !current().precededByLineBreak) {
      const Token& opToken = advance();
      if (!isSimpleTarget(*expression)) {
        error(expression->span, targetMessage(*expression, "update expression"));
      }
      auto update = makeExpr<UpdateExpr>(ExprKind::Update,
                                         Span{expression->span.begin, opToken.span.end});
      update->op = opToken.punctuator == Punctuator::PlusPlus ? UpdateOp::Increment
                                                              : UpdateOp::Decrement;
      update->prefix = false;
      update->operand = std::move(expression);
      return update;
    }
    return expression;
  }

  ExprPtr parseLeftHandSide() {
    ExprPtr expression = parseMemberExpression();
    if (!expression) {
      return nullptr;
    }
    for (;;) {
      if (check(Punctuator::LeftParen)) {
        std::vector<ExprPtr> arguments;
        Span end;
        if (!parseArguments(arguments, end)) {
          return nullptr;
        }
        auto call = makeExpr<CallExpr>(ExprKind::Call,
                                       Span{expression->span.begin, end.end});
        call->callee = std::move(expression);
        call->arguments = std::move(arguments);
        expression = std::move(call);
      } else if (parseMemberSuffix(expression)) {
        continue;
      } else if (templateDepth_ == 0 &&
                 (check(TokenType::TemplateHead) || check(TokenType::TemplateTail))) {
        errorAtCurrent("tagged templates are not supported yet");
        ExprPtr templateLiteral = parseTemplate();
        if (!templateLiteral) {
          return nullptr;
        }
        expression = std::move(templateLiteral);
      } else {
        break;
      }
    }
    return expression;
  }

  ExprPtr parseMemberExpression() {
    if (match(Keyword::New)) {
      const Token& newToken = previous();
      ExprPtr callee = parseMemberExpression();
      if (!callee) {
        return nullptr;
      }
      std::vector<ExprPtr> arguments;
      Span end = callee->span;
      if (check(Punctuator::LeftParen) && !parseArguments(arguments, end)) {
        return nullptr;
      }
      auto newNode = makeExpr<NewExpr>(ExprKind::New,
                                       Span{newToken.span.begin, end.end});
      newNode->callee = std::move(callee);
      newNode->arguments = std::move(arguments);
      return newNode;
    }

    ExprPtr expression = parsePrimary();
    if (!expression) {
      return nullptr;
    }
    while (parseMemberSuffix(expression)) {
    }
    return expression;
  }

  bool parseMemberSuffix(ExprPtr& expression) {
    if (match(Punctuator::Dot)) {
      std::optional<std::u16string> name;
      if (checkIdentifier() || current().type == TokenType::Keyword) {
        name = tokenName(current());
      }
      if (!name.has_value()) {
        errorAtCurrent("expected property name after '.'");
        return false;
      }
      const Token& nameToken = advance();
      auto property = makeExpr<IdentifierExpr>(ExprKind::Identifier, nameToken.span);
      property->name = std::move(*name);
      auto member = makeExpr<MemberExpr>(ExprKind::Member,
                                          Span{expression->span.begin, nameToken.span.end});
      member->object = std::move(expression);
      member->property = std::move(property);
      member->computed = false;
      expression = std::move(member);
      return true;
    }
    if (match(Punctuator::LeftBracket)) {
      ExprPtr property = parseExpression(true);
      if (!property) {
        return false;
      }
      if (!expect(Punctuator::RightBracket, "expected ']' after computed property")) {
        return false;
      }
      auto member = makeExpr<MemberExpr>(ExprKind::Member,
                                          Span{expression->span.begin, previous().span.end});
      member->object = std::move(expression);
      member->property = std::move(property);
      member->computed = true;
      expression = std::move(member);
      return true;
    }
    return false;
  }

  bool parseArguments(std::vector<ExprPtr>& arguments, Span& end) {
    if (!match(Punctuator::LeftParen)) {
      return false;
    }
    if (!check(Punctuator::RightParen)) {
      for (;;) {
        ExprPtr argument;
        if (check(Punctuator::DotDotDot)) {
          const Token& dots = advance();
          ExprPtr inner = parseAssignment(true);
          if (!inner) {
            return false;
          }
          auto spread = makeExpr<SpreadExpr>(ExprKind::Spread,
                                             Span{dots.span.begin, inner->span.end});
          spread->argument = std::move(inner);
          argument = std::move(spread);
        } else {
          argument = parseAssignment(true);
          if (!argument) {
            return false;
          }
        }
        arguments.push_back(std::move(argument));
        if (!match(Punctuator::Comma)) {
          break;
        }
        if (check(Punctuator::RightParen)) {
          break;  // 尾随逗号
        }
      }
    }
    if (!expect(Punctuator::RightParen, "expected ')' after arguments")) {
      return false;
    }
    end = previous().span;
    return true;
  }

  ExprPtr parsePrimary() {
    switch (current().type) {
      case TokenType::Number: {
        const Token& token = advance();
        auto literal = makeExpr<NumberLiteralExpr>(ExprKind::NumberLiteral, token.span);
        literal->value = token.number;
        return literal;
      }
      case TokenType::String: {
        const Token& token = advance();
        auto literal = makeExpr<StringLiteralExpr>(ExprKind::StringLiteral, token.span);
        literal->value = token.value;
        return literal;
      }
      case TokenType::TemplateHead:
      case TokenType::TemplateTail:
        return parseTemplate();
      case TokenType::Identifier: {
        const Token& token = advance();
        auto identifier = makeExpr<IdentifierExpr>(ExprKind::Identifier, token.span);
        identifier->name = token.value;
        return identifier;
      }
      case TokenType::Keyword:
        switch (current().keyword) {
          case Keyword::Null: {
            const Token& token = advance();
            return makeExpr<NullLiteralExpr>(ExprKind::NullLiteral, token.span);
          }
          case Keyword::True:
          case Keyword::False: {
            const Token& token = advance();
            auto literal = makeExpr<BooleanLiteralExpr>(ExprKind::BooleanLiteral, token.span);
            literal->value = token.keyword == Keyword::True;
            return literal;
          }
          case Keyword::This: {
            const Token& token = advance();
            return makeExpr<ThisExpr>(ExprKind::This, token.span);
          }
          case Keyword::Function: {
            const Token& functionToken = advance();
            if (match(Punctuator::Star)) {
              error(previous().span, "generator functions are not supported yet");
            }
            std::u16string name;
            if (checkIdentifier()) {
              name = advance().value;
            }
            return parseFunctionBody(ExprKind::Function, functionToken.span, std::move(name));
          }
          case Keyword::Class:
            return parseClass(false);
          case Keyword::Super: {
            const Token& token = advance();
            return makeExpr<SuperExpr>(ExprKind::Super, token.span);
          }
          case Keyword::Yield:
            errorAtCurrent("generators/yield are not supported yet");
            advance();
            return nullptr;
          case Keyword::Import:
            errorAtCurrent("dynamic import is not supported yet");
            advance();
            return nullptr;
          default:
            break;
        }
        break;
      case TokenType::Punctuator:
        switch (current().punctuator) {
          case Punctuator::LeftParen:
            return parseParenExpression();
          case Punctuator::LeftBracket:
            return parseArrayLiteral();
          case Punctuator::LeftBrace:
            return parseObjectLiteral();
          case Punctuator::Slash:
            errorAtCurrent(
                "regular expression literals are not supported yet (planned with RegExp)");
            advance();
            return nullptr;
          default:
            break;
        }
        break;
      default:
        break;
    }

    errorAtCurrent("expected expression, found " + describe(current()));
    if (!atEnd()) {
      advance();
    }
    return nullptr;
  }

  ExprPtr parseParenExpression() {
    const Token& open = advance();
    if (check(Punctuator::RightParen)) {
      errorAtCurrent("expected expression between parentheses");
      advance();
      return nullptr;
    }
    ExprPtr expression = parseExpression(true);
    if (!expression) {
      return nullptr;
    }
    if (!expect(Punctuator::RightParen, "expected ')' after expression")) {
      return nullptr;
    }
    auto paren = makeExpr<ParenExpr>(ExprKind::Paren,
                                     Span{open.span.begin, previous().span.end});
    paren->expression = std::move(expression);
    return paren;
  }

  ExprPtr parseTemplate() {
    const Token& head = advance();
    auto literal = makeExpr<TemplateLiteralExpr>(ExprKind::TemplateLiteral, head.span);
    literal->quasis.push_back(TemplateElement{head.value, head.raw, head.span});
    if (head.type == TokenType::TemplateTail) {
      return literal;
    }
    for (;;) {
      // 替换表达式内的 TemplateMiddle/Tail 属于当前模板，不能被当作 tagged template。
      ++templateDepth_;
      ExprPtr substitution = parseExpression(true);
      --templateDepth_;
      if (!substitution) {
        return nullptr;
      }
      literal->substitutions.push_back(std::move(substitution));
      if (check(TokenType::TemplateMiddle)) {
        const Token& middle = advance();
        literal->quasis.push_back(TemplateElement{middle.value, middle.raw, middle.span});
        continue;
      }
      if (check(TokenType::TemplateTail)) {
        const Token& tail = advance();
        literal->quasis.push_back(TemplateElement{tail.value, tail.raw, tail.span});
        literal->span.end = tail.span.end;
        return literal;
      }
      errorAtCurrent("expected template continuation after substitution");
      return nullptr;
    }
  }

  ExprPtr parseArrayLiteral() {
    const Token& open = advance();
    auto literal = makeExpr<ArrayLiteralExpr>(ExprKind::ArrayLiteral, open.span);
    for (;;) {
      if (check(Punctuator::RightBracket)) {
        advance();
        break;
      }
      if (match(Punctuator::Comma)) {
        literal->elements.push_back(nullptr);  // elision
        continue;
      }
      ExprPtr element;
      if (check(Punctuator::DotDotDot)) {
        const Token& dots = advance();
        ExprPtr inner = parseAssignment(true);
        if (!inner) {
          return nullptr;
        }
        auto spread = makeExpr<SpreadExpr>(ExprKind::Spread,
                                           Span{dots.span.begin, inner->span.end});
        spread->argument = std::move(inner);
        element = std::move(spread);
      } else {
        element = parseAssignment(true);
        if (!element) {
          return nullptr;
        }
      }
      literal->elements.push_back(std::move(element));
      if (!match(Punctuator::Comma)) {
        if (!expect(Punctuator::RightBracket, "expected ']' to close array literal")) {
          return nullptr;
        }
        break;
      }
      if (check(Punctuator::RightBracket)) {
        advance();
        break;  // 尾随逗号不产生空洞
      }
    }
    literal->span.end = previous().span.end;
    return literal;
  }

  bool parsePropertyKey(PropertyKey& key) {
    key.span = current().span;
    if (match(Punctuator::LeftBracket)) {
      key.kind = PropertyKey::Kind::Computed;
      key.expression = parseAssignment(true);
      if (!key.expression) {
        return false;
      }
      if (!expect(Punctuator::RightBracket, "expected ']' after computed property name")) {
        return false;
      }
      key.span.end = previous().span.end;
      return true;
    }
    if (checkIdentifier()) {
      key.kind = PropertyKey::Kind::Identifier;
      key.text = advance().value;
      key.span.end = previous().span.end;
      return true;
    }
    if (current().type == TokenType::Keyword) {
      key.kind = PropertyKey::Kind::Identifier;
      key.text = tokenName(current());
      advance();
      key.span.end = previous().span.end;
      return true;
    }
    if (current().type == TokenType::String) {
      key.kind = PropertyKey::Kind::String;
      key.text = advance().value;
      key.span.end = previous().span.end;
      return true;
    }
    if (current().type == TokenType::Number) {
      key.kind = PropertyKey::Kind::Number;
      key.number = advance().number;
      key.span.end = previous().span.end;
      return true;
    }
    errorAtCurrent("expected property name");
    return false;
  }

  ExprPtr parseObjectLiteral() {
    const Token& open = advance();
    auto literal = makeExpr<ObjectLiteralExpr>(ExprKind::ObjectLiteral, open.span);
    while (!check(Punctuator::RightBrace)) {
      if (atEnd()) {
        errorAtCurrent("unterminated object literal");
        return nullptr;
      }
      ObjectProperty property;
      property.span = current().span;

      if (check(Punctuator::DotDotDot)) {
        advance();
        property.kind = ObjectProperty::Kind::Spread;
        property.value = parseAssignment(true);
        if (!property.value) {
          return nullptr;
        }
        property.span.end = previous().span.end;
        literal->properties.push_back(std::move(property));
        if (!match(Punctuator::Comma)) {
          break;
        }
        if (check(Punctuator::RightBrace)) {
          break;  // 尾随逗号
        }
        continue;
      }

      const bool keyIsIdentifierToken = checkIdentifier();
      bool accessor = false;
      bool getter = false;
      if (keyIsIdentifierToken && (current().value == u"get" || current().value == u"set") &&
          isPropertyNameToken(peek(1))) {
        accessor = true;
        getter = current().value == u"get";
        advance();
      }

      if (!parsePropertyKey(property.key)) {
        return nullptr;
      }

      if (accessor) {
        if (!check(Punctuator::LeftParen)) {
          errorAtCurrent("expected '(' after accessor name");
          return nullptr;
        }
        std::unique_ptr<FunctionExpr> function =
            parseFunctionBody(ExprKind::Function, property.span, std::u16string());
        if (!function) {
          return nullptr;
        }
        property.kind = getter ? ObjectProperty::Kind::Get : ObjectProperty::Kind::Set;
        property.function = std::move(function);
      } else if (check(Punctuator::LeftParen)) {
        std::unique_ptr<FunctionExpr> function =
            parseFunctionBody(ExprKind::Function, property.span, std::u16string());
        if (!function) {
          return nullptr;
        }
        property.kind = ObjectProperty::Kind::Method;
        property.function = std::move(function);
      } else if (match(Punctuator::Colon)) {
        property.kind = ObjectProperty::Kind::Init;
        property.value = parseAssignment(true);
        if (!property.value) {
          return nullptr;
        }
      } else if (keyIsIdentifierToken && property.key.kind == PropertyKey::Kind::Identifier &&
                 (check(Punctuator::Comma) || check(Punctuator::RightBrace))) {
        auto value = makeExpr<IdentifierExpr>(ExprKind::Identifier, property.key.span);
        value->name = property.key.text;
        property.kind = ObjectProperty::Kind::Init;
        property.shorthand = true;
        property.value = std::move(value);
      } else {
        errorAtCurrent("expected ':' or '(' in object literal");
        return nullptr;
      }

      property.span.end = previous().span.end;
      literal->properties.push_back(std::move(property));
      if (!match(Punctuator::Comma)) {
        break;
      }
      if (check(Punctuator::RightBrace)) {
        break;  // 尾随逗号
      }
    }
    if (!expect(Punctuator::RightBrace, "expected '}' to close object literal")) {
      return nullptr;
    }
    literal->span.end = previous().span.end;
    return literal;
  }

  std::unique_ptr<ClassExpr> parseClass(bool requireName) {
    const Token& classToken = advance();
    auto classExpr = makeExpr<ClassExpr>(ExprKind::Class, classToken.span);
    if (checkIdentifier()) {
      classExpr->name = advance().value;
    } else if (requireName) {
      errorAtCurrent("expected class name");
    }
    if (match(Keyword::Extends)) {
      classExpr->superClass = parseLeftHandSide();
      if (!classExpr->superClass) {
        return nullptr;
      }
    }
    if (!expect(Punctuator::LeftBrace, "expected '{' after class header")) {
      return nullptr;
    }

    while (!check(Punctuator::RightBrace) && !atEnd()) {
      if (match(Punctuator::Semicolon)) {
        continue;
      }
      ClassMethod method;
      method.span = current().span;
      if (check(Keyword::Static) &&
          !(peek(1).type == TokenType::Punctuator &&
            peek(1).punctuator == Punctuator::LeftParen)) {
        method.isStatic = true;
        advance();
      }

      bool accessor = false;
      bool getter = false;
      if (checkIdentifier() && (current().value == u"get" || current().value == u"set") &&
          isPropertyNameToken(peek(1))) {
        accessor = true;
        getter = current().value == u"get";
        advance();
      }

      if (!parsePropertyKey(method.key)) {
        return nullptr;
      }

      if (check(Punctuator::Assign) || check(Punctuator::Semicolon) ||
          check(Punctuator::RightBrace)) {
        errorAtCurrent("class fields are not supported yet");
        while (!atEnd() && !check(Punctuator::Semicolon) &&
               !check(Punctuator::RightBrace)) {
          advance();
        }
        if (match(Punctuator::Semicolon)) {
          continue;
        }
        break;
      }
      if (!check(Punctuator::LeftParen)) {
        errorAtCurrent("expected '(' after method name");
        return nullptr;
      }

      std::unique_ptr<FunctionExpr> function =
          parseFunctionBody(ExprKind::Function, method.span, std::u16string());
      if (!function) {
        return nullptr;
      }
      method.kind = getter ? ClassMethod::Kind::Get
                           : (accessor ? ClassMethod::Kind::Set : ClassMethod::Kind::Method);
      method.isConstructor = !method.isStatic && !accessor &&
                             (method.key.kind == PropertyKey::Kind::Identifier ||
                              method.key.kind == PropertyKey::Kind::String) &&
                             method.key.text == u"constructor";
      method.span.end = function->span.end;
      method.function = std::move(function);
      classExpr->methods.push_back(std::move(method));
    }

    if (!match(Punctuator::RightBrace)) {
      errorAtCurrent("expected '}' to close class body");
      return nullptr;
    }
    classExpr->span.end = previous().span.end;
    return classExpr;
  }
  std::vector<Token> tokens_;
  std::size_t index_ = 0;
  std::vector<Diagnostic> diagnostics_;
  int templateDepth_ = 0;
};

}  // namespace

ParseResult parseTokens(std::vector<Token> tokens) {
  Parser parser(std::move(tokens), {});
  return parser.parseProgram();
}

ParseResult parse(const SourceFile& source) {
  TokenizeResult tokenized = tokenize(source);
  Parser parser(std::move(tokenized.tokens), std::move(tokenized.diagnostics));
  return parser.parseProgram();
}

ExpressionParseResult parseSingleExpression(const SourceFile& source) {
  TokenizeResult tokenized = tokenize(source);
  Parser parser(std::move(tokenized.tokens), std::move(tokenized.diagnostics));
  return parser.parseSingle();
}

}  // namespace bmts
