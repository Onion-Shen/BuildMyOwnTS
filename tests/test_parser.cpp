#include <cstddef>
#include <string>
#include <string_view>

#include "common/source.h"
#include "harness.h"
#include "syntax/ast.h"
#include "syntax/parser.h"

namespace {

using namespace bmts;

ParseResult parseText(std::u16string_view text) {
  const SourceFile source("<test>", std::u16string(text));
  return parse(source);
}

bool hasDiagnostic(const ParseResult& result, std::string_view needle) {
  for (const Diagnostic& diagnostic : result.diagnostics) {
    if (diagnostic.message.find(needle) != std::string::npos) {
      return true;
    }
  }
  return false;
}

bool hasDiagnostic(const ExpressionParseResult& result, std::string_view needle) {
  for (const Diagnostic& diagnostic : result.diagnostics) {
    if (diagnostic.message.find(needle) != std::string::npos) {
      return true;
    }
  }
  return false;
}

const Stmt& statementAt(const ParseResult& result, std::size_t index) {
  return *result.program->body[index];
}

const Expr& expressionOf(const Stmt& stmt) {
  return *static_cast<const ExpressionStmt&>(stmt).expression;
}

}  // namespace

BMTS_TEST(Parser, variable_declaration) {
  ParseResult result = parseText(u"let x = 1, y;");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  BMTS_ASSERT_TRUE(result.program != nullptr);
  BMTS_ASSERT_EQ(result.program->body.size(), std::size_t{1});

  const Stmt& stmt = statementAt(result, 0);
  BMTS_ASSERT_EQ(stmt.kind, StmtKind::Variable);
  const auto& variable = static_cast<const VariableStmt&>(stmt);
  BMTS_EXPECT_EQ(variable.varKind, VarKind::Let);
  BMTS_ASSERT_EQ(variable.declarations.size(), std::size_t{2});
  BMTS_EXPECT_EQ(variable.declarations[0].name, u"x");
  BMTS_ASSERT_TRUE(variable.declarations[0].init != nullptr);
  BMTS_EXPECT_EQ(variable.declarations[0].init->kind, ExprKind::NumberLiteral);
  BMTS_EXPECT_TRUE(variable.declarations[1].init == nullptr);
  BMTS_EXPECT_EQ(stmt.span, (Span{0, 13}));
}

BMTS_TEST(Parser, operator_precedence) {
  ParseResult result = parseText(u"a + b * c ** d;");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const Expr& root = expressionOf(statementAt(result, 0));
  BMTS_ASSERT_EQ(root.kind, ExprKind::Binary);
  const auto& add = static_cast<const BinaryExpr&>(root);
  BMTS_EXPECT_EQ(add.op, BinaryOp::Add);
  BMTS_EXPECT_EQ(add.left->kind, ExprKind::Identifier);

  BMTS_ASSERT_EQ(add.right->kind, ExprKind::Binary);
  const auto& multiply = static_cast<const BinaryExpr&>(*add.right);
  BMTS_EXPECT_EQ(multiply.op, BinaryOp::Multiply);
  BMTS_ASSERT_EQ(multiply.right->kind, ExprKind::Binary);
  BMTS_EXPECT_EQ(static_cast<const BinaryExpr&>(*multiply.right).op, BinaryOp::Power);
}

BMTS_TEST(Parser, left_and_right_associativity) {
  ParseResult result = parseText(u"a - b - c;");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const auto& root = static_cast<const BinaryExpr&>(expressionOf(statementAt(result, 0)));
  BMTS_EXPECT_EQ(root.op, BinaryOp::Subtract);
  BMTS_ASSERT_EQ(root.left->kind, ExprKind::Binary);
  BMTS_EXPECT_EQ(static_cast<const BinaryExpr&>(*root.left).op, BinaryOp::Subtract);

  ParseResult power = parseText(u"2 ** 3 ** 2;");
  BMTS_ASSERT_TRUE(power.diagnostics.empty());
  const auto& powerRoot = static_cast<const BinaryExpr&>(expressionOf(statementAt(power, 0)));
  BMTS_EXPECT_EQ(powerRoot.op, BinaryOp::Power);
  BMTS_EXPECT_EQ(powerRoot.right->kind, ExprKind::Binary);
}

BMTS_TEST(Parser, logical_precedence) {
  ParseResult result = parseText(u"a && b || c;");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const auto& root = static_cast<const LogicalExpr&>(expressionOf(statementAt(result, 0)));
  BMTS_EXPECT_FALSE(root.isAnd);
  BMTS_ASSERT_EQ(root.left->kind, ExprKind::Logical);
  BMTS_EXPECT_TRUE(static_cast<const LogicalExpr&>(*root.left).isAnd);
}

BMTS_TEST(Parser, assignment_is_right_associative) {
  ParseResult result = parseText(u"a = b += c;");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const auto& root = static_cast<const AssignmentExpr&>(expressionOf(statementAt(result, 0)));
  BMTS_EXPECT_EQ(root.op, AssignOp::Assign);
  BMTS_ASSERT_EQ(root.value->kind, ExprKind::Assignment);
  BMTS_EXPECT_EQ(static_cast<const AssignmentExpr&>(*root.value).op, AssignOp::Add);
}

BMTS_TEST(Parser, conditional_expression) {
  ParseResult result = parseText(u"a?.5:b;");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const Expr& root = expressionOf(statementAt(result, 0));
  BMTS_ASSERT_EQ(root.kind, ExprKind::Conditional);
  const auto& conditional = static_cast<const ConditionalExpr&>(root);
  BMTS_EXPECT_EQ(conditional.consequent->kind, ExprKind::NumberLiteral);
  BMTS_EXPECT_EQ(conditional.alternate->kind, ExprKind::Identifier);
}

BMTS_TEST(Parser, sequence_expression) {
  ParseResult result = parseText(u"a, b, c;");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const auto& sequence = static_cast<const SequenceExpr&>(expressionOf(statementAt(result, 0)));
  BMTS_EXPECT_EQ(sequence.expressions.size(), std::size_t{3});
}

BMTS_TEST(Parser, member_call_new_chain) {
  ParseResult result = parseText(u"new Foo(1).bar[0]();");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const Expr& root = expressionOf(statementAt(result, 0));
  BMTS_ASSERT_EQ(root.kind, ExprKind::Call);
  const auto& call = static_cast<const CallExpr&>(root);
  BMTS_ASSERT_EQ(call.callee->kind, ExprKind::Member);
  const auto& index = static_cast<const MemberExpr&>(*call.callee);
  BMTS_EXPECT_TRUE(index.computed);
  BMTS_ASSERT_EQ(index.object->kind, ExprKind::Member);
  const auto& dot = static_cast<const MemberExpr&>(*index.object);
  BMTS_EXPECT_FALSE(dot.computed);
  BMTS_ASSERT_EQ(dot.object->kind, ExprKind::New);
}

BMTS_TEST(Parser, unary_and_update) {
  ParseResult result = parseText(u"++a; -b; typeof c; a++;");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  BMTS_ASSERT_EQ(result.program->body.size(), std::size_t{4});

  const auto& prefix = static_cast<const UpdateExpr&>(expressionOf(statementAt(result, 0)));
  BMTS_EXPECT_TRUE(prefix.prefix);
  BMTS_EXPECT_EQ(prefix.op, UpdateOp::Increment);

  const auto& negate = static_cast<const UnaryExpr&>(expressionOf(statementAt(result, 1)));
  BMTS_EXPECT_EQ(negate.op, UnaryOp::Minus);

  const auto& typeOf = static_cast<const UnaryExpr&>(expressionOf(statementAt(result, 2)));
  BMTS_EXPECT_EQ(typeOf.op, UnaryOp::Typeof);

  const auto& postfix = static_cast<const UpdateExpr&>(expressionOf(statementAt(result, 3)));
  BMTS_EXPECT_FALSE(postfix.prefix);
}

BMTS_TEST(Parser, arrow_functions) {
  ParseResult result = parseText(u"const f = (a, b = 1, ...rest) => a + b;");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const auto& variable = static_cast<const VariableStmt&>(statementAt(result, 0));
  const Expr& init = *variable.declarations[0].init;
  BMTS_ASSERT_EQ(init.kind, ExprKind::Arrow);
  const auto& arrow = static_cast<const FunctionExpr&>(init);
  BMTS_ASSERT_EQ(arrow.parameters.size(), std::size_t{3});
  BMTS_EXPECT_TRUE(arrow.parameters[1].defaultValue != nullptr);
  BMTS_EXPECT_TRUE(arrow.parameters[2].rest);
  BMTS_EXPECT_TRUE(arrow.body == nullptr);
  BMTS_EXPECT_TRUE(arrow.expressionBody != nullptr);
}

BMTS_TEST(Parser, parenthesized_sequence_is_not_arrow) {
  ParseResult result = parseText(u"(a, b);");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const Expr& root = expressionOf(statementAt(result, 0));
  BMTS_ASSERT_EQ(root.kind, ExprKind::Paren);
  const auto& paren = static_cast<const ParenExpr&>(root);
  BMTS_EXPECT_EQ(paren.expression->kind, ExprKind::Sequence);
}

BMTS_TEST(Parser, template_literal) {
  ParseResult result = parseText(u"`a${x}b${y}c`;");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const auto& literal =
      static_cast<const TemplateLiteralExpr&>(expressionOf(statementAt(result, 0)));
  BMTS_EXPECT_EQ(literal.quasis.size(), std::size_t{3});
  BMTS_EXPECT_EQ(literal.substitutions.size(), std::size_t{2});
  BMTS_EXPECT_EQ(literal.quasis[0].cooked, u"a");
  BMTS_EXPECT_EQ(literal.quasis[2].cooked, u"c");
  BMTS_EXPECT_EQ(literal.substitutions[1]->kind, ExprKind::Identifier);
}

BMTS_TEST(Parser, nested_template_literal) {
  ParseResult result = parseText(u"`a${`b${c}`}d`;");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const auto& outer =
      static_cast<const TemplateLiteralExpr&>(expressionOf(statementAt(result, 0)));
  BMTS_ASSERT_EQ(outer.substitutions.size(), std::size_t{1});
  BMTS_EXPECT_EQ(outer.substitutions[0]->kind, ExprKind::TemplateLiteral);
}

BMTS_TEST(Parser, array_literal_with_holes_and_spread) {
  ParseResult result = parseText(u"[1, , 3, ...xs];");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const auto& array = static_cast<const ArrayLiteralExpr&>(expressionOf(statementAt(result, 0)));
  BMTS_ASSERT_EQ(array.elements.size(), std::size_t{4});
  BMTS_EXPECT_TRUE(array.elements[1] == nullptr);
  BMTS_EXPECT_EQ(array.elements[3]->kind, ExprKind::Spread);
}

BMTS_TEST(Parser, object_literal) {
  ParseResult result =
      parseText(u"({ x: 1, y, m() {}, get z() { return 1; }, [k]: 2 });");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const Expr& root = expressionOf(statementAt(result, 0));
  BMTS_ASSERT_EQ(root.kind, ExprKind::Paren);
  const auto& object = static_cast<const ObjectLiteralExpr&>(*static_cast<const ParenExpr&>(root).expression);
  BMTS_ASSERT_EQ(object.properties.size(), std::size_t{5});
  BMTS_EXPECT_EQ(object.properties[0].kind, ObjectProperty::Kind::Init);
  BMTS_EXPECT_TRUE(object.properties[1].shorthand);
  BMTS_EXPECT_EQ(object.properties[2].kind, ObjectProperty::Kind::Method);
  BMTS_EXPECT_EQ(object.properties[3].kind, ObjectProperty::Kind::Get);
  BMTS_EXPECT_EQ(object.properties[4].key.kind, PropertyKey::Kind::Computed);
}

BMTS_TEST(Parser, control_flow_statements) {
  ParseResult result = parseText(
      u"if (a) b(); else c(); while (a) b(); do b(); while (a);"
      u"for (;;) b(); for (k in o) b(); for (v of o) b();");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  BMTS_ASSERT_EQ(result.program->body.size(), std::size_t{6});
  BMTS_EXPECT_EQ(statementAt(result, 0).kind, StmtKind::If);
  BMTS_EXPECT_EQ(statementAt(result, 1).kind, StmtKind::While);
  BMTS_EXPECT_EQ(statementAt(result, 2).kind, StmtKind::DoWhile);
  BMTS_EXPECT_EQ(statementAt(result, 3).kind, StmtKind::For);
  BMTS_EXPECT_EQ(statementAt(result, 4).kind, StmtKind::ForIn);
  BMTS_EXPECT_EQ(statementAt(result, 5).kind, StmtKind::ForOf);
}

BMTS_TEST(Parser, switch_statement) {
  ParseResult result = parseText(u"switch (x) { case 1: a(); break; default: b(); }");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const auto& switchStmt = static_cast<const SwitchStmt&>(statementAt(result, 0));
  BMTS_ASSERT_EQ(switchStmt.clauses.size(), std::size_t{2});
  BMTS_EXPECT_TRUE(switchStmt.clauses[0].test != nullptr);
  BMTS_EXPECT_TRUE(switchStmt.clauses[1].test == nullptr);
  BMTS_EXPECT_EQ(switchStmt.clauses[0].statements.size(), std::size_t{2});
}

BMTS_TEST(Parser, try_statement) {
  ParseResult result = parseText(u"try { f(); } catch (e) { g(e); } finally { h(); }");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const auto& tryStmt = static_cast<const TryStmt&>(statementAt(result, 0));
  BMTS_EXPECT_EQ(tryStmt.catchParameter, u"e");
  BMTS_EXPECT_TRUE(tryStmt.handler != nullptr);
  BMTS_EXPECT_TRUE(tryStmt.finalizer != nullptr);
}

BMTS_TEST(Parser, class_declaration) {
  ParseResult result = parseText(u"class A extends B { constructor() {} static create() {}"
                                 u" get value() { return 1; } set value(v) {} }");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const auto& decl = static_cast<const ClassDeclStmt&>(statementAt(result, 0));
  BMTS_ASSERT_TRUE(decl.classExpr != nullptr);
  BMTS_EXPECT_EQ(decl.classExpr->name, u"A");
  BMTS_EXPECT_TRUE(decl.classExpr->superClass != nullptr);
  BMTS_ASSERT_EQ(decl.classExpr->methods.size(), std::size_t{4});
  BMTS_EXPECT_TRUE(decl.classExpr->methods[0].isConstructor);
  BMTS_EXPECT_TRUE(decl.classExpr->methods[1].isStatic);
  BMTS_EXPECT_EQ(decl.classExpr->methods[2].kind, ClassMethod::Kind::Get);
  BMTS_EXPECT_EQ(decl.classExpr->methods[3].kind, ClassMethod::Kind::Set);
}

BMTS_TEST(Parser, asi_return_and_postfix) {
  ParseResult result = parseText(u"function f() { return\nx; }\na\n++b;");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  BMTS_ASSERT_EQ(result.program->body.size(), std::size_t{3});

  const auto& function = static_cast<const FunctionDeclStmt&>(statementAt(result, 0));
  BMTS_ASSERT_TRUE(function.function->body != nullptr);
  const auto& returnStmt =
      static_cast<const ReturnStmt&>(*function.function->body->body[0]);
  BMTS_EXPECT_TRUE(returnStmt.argument == nullptr);
  BMTS_EXPECT_EQ(function.function->body->body.size(), std::size_t{2});

  BMTS_EXPECT_EQ(statementAt(result, 1).kind, StmtKind::Expression);
  const auto& update = static_cast<const UpdateExpr&>(expressionOf(statementAt(result, 2)));
  BMTS_EXPECT_TRUE(update.prefix);
}

BMTS_TEST(Parser, asi_does_not_split_call) {
  ParseResult result = parseText(u"a\n(b);");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  BMTS_ASSERT_EQ(result.program->body.size(), std::size_t{1});
  BMTS_EXPECT_EQ(statementAt(result, 0).kind, StmtKind::Expression);
  BMTS_EXPECT_EQ(expressionOf(statementAt(result, 0)).kind, ExprKind::Call);
}

BMTS_TEST(Parser, for_in_of_left_forms) {
  ParseResult result = parseText(u"for (const x of xs) f(); for (k in o) g();");
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  const auto& forOf = static_cast<const ForInOfStmt&>(statementAt(result, 0));
  BMTS_EXPECT_TRUE(forOf.isOf);
  BMTS_EXPECT_EQ(forOf.left->kind, StmtKind::Variable);
  const auto& forIn = static_cast<const ForInOfStmt&>(statementAt(result, 1));
  BMTS_EXPECT_FALSE(forIn.isOf);
}

BMTS_TEST(Parser, single_expression_entry) {
  const SourceFile source("<expr>", u"a + b * 2");
  ExpressionParseResult result = parseSingleExpression(source);
  BMTS_ASSERT_TRUE(result.diagnostics.empty());
  BMTS_ASSERT_TRUE(result.expression != nullptr);
  BMTS_EXPECT_EQ(result.expression->kind, ExprKind::Binary);
}

BMTS_TEST(Parser, errors_are_reported) {
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"const x;"), "missing initializer"));
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"class A { x = 1; }"), "class fields"));
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"const {a} = o;"), "destructuring"));
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"const f = ({a}) => a;"), "destructuring"));
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"function* f() {}"), "generator"));
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"async function f() {}"), "async"));
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"const r = /ab/g;"), "regular expression"));
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"import x from \"y\";"), "only allowed at the top level") ==
                   false);
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"if (x) { import y from \"z\"; }"),
                                 "only allowed at the top level"));
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"import type { T } from \"y\";"), "tsc"));
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"with (o) {}"), "with"));
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"-2 ** 2;"), "unary expression"));
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"tag`x`;"), "tagged templates"));
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"throw\nx;"), "after 'throw'"));
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"try { f(); }"), "catch"));
}

BMTS_TEST(Parser, invalid_assignment_target) {
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"1 = 2;"), "invalid assignment target"));
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"[a, b] = c;"), "destructuring"));
  BMTS_EXPECT_TRUE(hasDiagnostic(parseText(u"++1;"), "invalid update expression target"));
}
