#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "common/span.h"

namespace bmts {

// AST 采用「基类 + kind 标签 + 具体结构体」的形式：
//   - 运行时通过 kind 分发（switch），具体结构用 static_cast 取回；
//   - 只有 parser 负责构造节点，因此 kind 与具体类型的对应关系由 parser 保证；
//   - 不做 visitor 抽象，避免为每个新节点维护一套样板接口。
// 教学上这样比 variant 更好读，代价是编译器无法替我们检查 kind 是否写错。

struct Expr;
struct Stmt;
struct BlockStmt;
struct FunctionExpr;

using ExprPtr = std::unique_ptr<Expr>;
using StmtPtr = std::unique_ptr<Stmt>;

enum class ExprKind : std::uint8_t {
  NullLiteral,
  BooleanLiteral,
  NumberLiteral,
  StringLiteral,
  TemplateLiteral,
  Identifier,
  This,
  Super,
  ArrayLiteral,
  ObjectLiteral,
  Function,
  Arrow,
  Class,
  Unary,
  Update,
  Binary,
  Logical,
  Conditional,
  Assignment,
  Sequence,
  Member,
  Call,
  New,
  Paren,
  Spread,
};

enum class StmtKind : std::uint8_t {
  Empty,
  Block,
  Expression,
  Variable,
  If,
  While,
  DoWhile,
  For,
  ForIn,
  ForOf,
  Return,
  Break,
  Continue,
  Throw,
  Try,
  Switch,
  Function,
  Class,
  Debugger,
  Labeled,
  Import,
  ExportNamed,
  ExportDefault,
  ExportAll,
};

enum class VarKind : std::uint8_t { Var, Let, Const };

enum class UnaryOp : std::uint8_t { Delete, Void, Typeof, Plus, Minus, BitNot, Not };

enum class UpdateOp : std::uint8_t { Increment, Decrement };

enum class BinaryOp : std::uint8_t {
  Add,
  Subtract,
  Multiply,
  Divide,
  Remainder,
  Power,
  ShiftLeft,
  ShiftRight,
  ShiftRightUnsigned,
  Less,
  Greater,
  LessEqual,
  GreaterEqual,
  Equal,
  NotEqual,
  StrictEqual,
  StrictNotEqual,
  BitAnd,
  BitXor,
  BitOr,
  In,
  InstanceOf,
};

enum class AssignOp : std::uint8_t {
  Assign,
  Add,
  Subtract,
  Multiply,
  Divide,
  Remainder,
  Power,
  ShiftLeft,
  ShiftRight,
  ShiftRightUnsigned,
  BitAnd,
  BitXor,
  BitOr,
};

struct Expr {
  ExprKind kind = ExprKind::NullLiteral;
  Span span;

  Expr() = default;
  Expr(const Expr&) = delete;
  Expr& operator=(const Expr&) = delete;
  virtual ~Expr() = default;
};

struct Stmt {
  StmtKind kind = StmtKind::Empty;
  Span span;

  Stmt() = default;
  Stmt(const Stmt&) = delete;
  Stmt& operator=(const Stmt&) = delete;
  virtual ~Stmt() = default;
};

// ---------------------------------------------------------------- expressions

struct NullLiteralExpr : Expr {};

struct BooleanLiteralExpr : Expr {
  bool value = false;
};

struct NumberLiteralExpr : Expr {
  double value = 0.0;
};

struct StringLiteralExpr : Expr {
  std::u16string value;
};

// 模板片段：cooked 是转义解码后的文本，raw 保留源码写法（换行已归一为 \n）。
struct TemplateElement {
  std::u16string cooked;
  std::u16string raw;
  Span span;
};

struct TemplateLiteralExpr : Expr {
  // quasis 比 substitutions 多一个：`a${x}b` 有 ["a", "b"] 两个 quasi。
  std::vector<TemplateElement> quasis;
  std::vector<ExprPtr> substitutions;
};

struct IdentifierExpr : Expr {
  std::u16string name;
};

struct ThisExpr : Expr {};

// super 只作为 super(...) 的 callee 或 super.x / super[x] 的对象出现；
// 独立使用由编译器报错。语义依赖方法闭包绑定的 home object。
struct SuperExpr : Expr {};

struct Parameter {
  std::u16string name;
  ExprPtr defaultValue;  // 允许为空
  bool rest = false;
  Span span;
};

struct FunctionExpr : Expr {
  std::u16string name;  // 匿名函数为空
  std::vector<Parameter> parameters;
  std::unique_ptr<BlockStmt> body;  // 普通函数与带块体的箭头函数
  ExprPtr expressionBody;           // 箭头函数的表达式体
};

struct PropertyKey {
  enum class Kind : std::uint8_t { Identifier, String, Number, Computed };

  Kind kind = Kind::Identifier;
  std::u16string text;   // Identifier 名 / String 的 cooked 值
  double number = 0.0;   // Number 键
  ExprPtr expression;    // Computed 键
  Span span;
};

struct ObjectProperty {
  enum class Kind : std::uint8_t { Init, Method, Get, Set, Spread };

  Kind kind = Kind::Init;
  PropertyKey key;
  ExprPtr value;                        // Init / Spread
  std::unique_ptr<FunctionExpr> function;  // Method / Get / Set
  bool shorthand = false;               // { x } 简写
  Span span;
};

struct ObjectLiteralExpr : Expr {
  std::vector<ObjectProperty> properties;
};

struct ArrayLiteralExpr : Expr {
  // nullptr 表示 elision（例如 [, , x] 的前两个洞）。
  std::vector<ExprPtr> elements;
};

struct ClassMethod {
  enum class Kind : std::uint8_t { Method, Get, Set };

  Kind kind = Kind::Method;
  bool isStatic = false;
  bool isConstructor = false;
  PropertyKey key;
  std::unique_ptr<FunctionExpr> function;
  Span span;
};

struct ClassExpr : Expr {
  std::u16string name;      // class expression 可以为空
  ExprPtr superClass;       // extends 后的表达式
  std::vector<ClassMethod> methods;
};

struct UnaryExpr : Expr {
  UnaryOp op = UnaryOp::Plus;
  ExprPtr operand;
};

struct UpdateExpr : Expr {
  UpdateOp op = UpdateOp::Increment;
  bool prefix = true;
  ExprPtr operand;
};

struct BinaryExpr : Expr {
  BinaryOp op = BinaryOp::Add;
  ExprPtr left;
  ExprPtr right;
};

struct LogicalExpr : Expr {
  bool isAnd = true;  // true: &&, false: ||
  ExprPtr left;
  ExprPtr right;
};

struct ConditionalExpr : Expr {
  ExprPtr test;
  ExprPtr consequent;
  ExprPtr alternate;
};

struct AssignmentExpr : Expr {
  AssignOp op = AssignOp::Assign;
  ExprPtr target;
  ExprPtr value;
};

struct SequenceExpr : Expr {
  std::vector<ExprPtr> expressions;
};

struct MemberExpr : Expr {
  ExprPtr object;
  ExprPtr property;  // computed 时是表达式，否则是 IdentifierExpr
  bool computed = false;
};

struct CallExpr : Expr {
  ExprPtr callee;
  std::vector<ExprPtr> arguments;
};

struct NewExpr : Expr {
  ExprPtr callee;
  std::vector<ExprPtr> arguments;
};

// 保留源码中的括号，便于 AST 打印与教学观察；执行阶段可以直接解包。
struct ParenExpr : Expr {
  ExprPtr expression;
};

struct SpreadExpr : Expr {
  ExprPtr argument;
};

// ----------------------------------------------------------------- statements

struct EmptyStmt : Stmt {};

struct BlockStmt : Stmt {
  std::vector<StmtPtr> body;
};

struct ExpressionStmt : Stmt {
  ExprPtr expression;
};

struct Declarator {
  std::u16string name;
  ExprPtr init;  // 允许为空
  Span span;
};

struct VariableStmt : Stmt {
  VarKind varKind = VarKind::Var;
  std::vector<Declarator> declarations;
};

struct IfStmt : Stmt {
  ExprPtr test;
  StmtPtr consequent;
  StmtPtr alternate;
};

struct WhileStmt : Stmt {
  ExprPtr test;
  StmtPtr body;
};

struct DoWhileStmt : Stmt {
  StmtPtr body;
  ExprPtr test;
};

struct ForStmt : Stmt {
  StmtPtr init;   // VariableStmt 或 ExpressionStmt，可为空
  ExprPtr test;   // 可为空
  ExprPtr update; // 可为空
  StmtPtr body;
};

struct ForInOfStmt : Stmt {
  bool isOf = false;   // true: for-of, false: for-in
  StmtPtr left;        // VariableStmt 或 ExpressionStmt
  ExprPtr right;
  StmtPtr body;
};

struct ReturnStmt : Stmt {
  ExprPtr argument;  // 可为空（return;）
};

struct BreakStmt : Stmt {
  std::u16string label;
};

struct ContinueStmt : Stmt {
  std::u16string label;
};

struct ThrowStmt : Stmt {
  ExprPtr argument;
};

struct TryStmt : Stmt {
  std::unique_ptr<BlockStmt> block;
  std::u16string catchParameter;          // 空表示没有 catch 子句
  std::unique_ptr<BlockStmt> handler;
  std::unique_ptr<BlockStmt> finalizer;
};

struct SwitchClause {
  ExprPtr test;  // default 子句为空
  std::vector<StmtPtr> statements;
  Span span;
};

struct SwitchStmt : Stmt {
  ExprPtr discriminant;
  std::vector<SwitchClause> clauses;
};

struct FunctionDeclStmt : Stmt {
  std::unique_ptr<FunctionExpr> function;
};

struct ClassDeclStmt : Stmt {
  std::unique_ptr<ClassExpr> classExpr;
};

struct DebuggerStmt : Stmt {};

struct LabeledStmt : Stmt {
  std::u16string label;
  StmtPtr body;
};

// ES module 语法只允许出现在顶层。绑定表在编译期为 import 名字分配词法槽位；
// 运行时值是模块求值时的一次快照（不是 ESM 的 live binding，见 docs/12）。
struct ImportBinding {
  enum class Kind : std::uint8_t { Default, Named, Namespace };

  Kind kind = Kind::Named;
  std::u16string imported;  // Named 的导入名；Default 固定为 "default"
  std::u16string local;     // 模块作用域中的绑定名
  Span span;
};

struct ImportStmt : Stmt {
  std::vector<ImportBinding> bindings;  // 空表示仅求值副作用
  std::u16string source;
};

struct ExportSpecifier {
  std::u16string local;
  std::u16string exported;
  Span span;
};

struct ExportNamedStmt : Stmt {
  // declaration 非空时表示 `export const/let/var/function/class ...`；
  // 否则表示 `export { a as b } [from "..."]`。
  StmtPtr declaration;
  std::vector<ExportSpecifier> specifiers;
  std::u16string source;
  bool hasSource = false;
};

struct ExportDefaultStmt : Stmt {
  // `export default function/class ...` 使用 declaration；
  // `export default <expression>` 使用 expression。两者互斥。
  StmtPtr declaration;
  ExprPtr expression;
};

struct ExportAllStmt : Stmt {
  std::u16string source;
  std::u16string namespaceName;  // `export * as ns from "..."`
  bool hasNamespace = false;
};

struct Program {
  std::vector<StmtPtr> body;
  Span span;
};

// 名称查询：打印、诊断与后续编译阶段共用。
[[nodiscard]] const char* exprKindName(ExprKind kind);
[[nodiscard]] const char* stmtKindName(StmtKind kind);
[[nodiscard]] const char* varKindName(VarKind kind);
[[nodiscard]] const char* unaryOpName(UnaryOp op);
[[nodiscard]] const char* updateOpName(UpdateOp op);
[[nodiscard]] const char* binaryOpName(BinaryOp op);
[[nodiscard]] const char* assignOpName(AssignOp op);

}  // namespace bmts
