#include "syntax/ast.h"

namespace bmts {

const char* exprKindName(ExprKind kind) {
  switch (kind) {
    case ExprKind::NullLiteral:
      return "NullLiteral";
    case ExprKind::BooleanLiteral:
      return "BooleanLiteral";
    case ExprKind::NumberLiteral:
      return "NumberLiteral";
    case ExprKind::StringLiteral:
      return "StringLiteral";
    case ExprKind::TemplateLiteral:
      return "TemplateLiteral";
    case ExprKind::Identifier:
      return "Identifier";
    case ExprKind::This:
      return "This";
    case ExprKind::Super:
      return "Super";
    case ExprKind::ArrayLiteral:
      return "ArrayLiteral";
    case ExprKind::ObjectLiteral:
      return "ObjectLiteral";
    case ExprKind::Function:
      return "Function";
    case ExprKind::Arrow:
      return "Arrow";
    case ExprKind::Class:
      return "Class";
    case ExprKind::Unary:
      return "Unary";
    case ExprKind::Update:
      return "Update";
    case ExprKind::Binary:
      return "Binary";
    case ExprKind::Logical:
      return "Logical";
    case ExprKind::Conditional:
      return "Conditional";
    case ExprKind::Assignment:
      return "Assignment";
    case ExprKind::Sequence:
      return "Sequence";
    case ExprKind::Member:
      return "Member";
    case ExprKind::Call:
      return "Call";
    case ExprKind::New:
      return "New";
    case ExprKind::Paren:
      return "Paren";
    case ExprKind::Spread:
      return "Spread";
  }
  return "Unknown";
}

const char* stmtKindName(StmtKind kind) {
  switch (kind) {
    case StmtKind::Empty:
      return "Empty";
    case StmtKind::Block:
      return "Block";
    case StmtKind::Expression:
      return "ExpressionStmt";
    case StmtKind::Variable:
      return "VariableStmt";
    case StmtKind::If:
      return "If";
    case StmtKind::While:
      return "While";
    case StmtKind::DoWhile:
      return "DoWhile";
    case StmtKind::For:
      return "For";
    case StmtKind::ForIn:
      return "ForIn";
    case StmtKind::ForOf:
      return "ForOf";
    case StmtKind::Return:
      return "Return";
    case StmtKind::Break:
      return "Break";
    case StmtKind::Continue:
      return "Continue";
    case StmtKind::Throw:
      return "Throw";
    case StmtKind::Try:
      return "Try";
    case StmtKind::Switch:
      return "Switch";
    case StmtKind::Function:
      return "FunctionDecl";
    case StmtKind::Class:
      return "ClassDecl";
    case StmtKind::Debugger:
      return "Debugger";
    case StmtKind::Labeled:
      return "Labeled";
    case StmtKind::Import:
      return "ImportStmt";
    case StmtKind::ExportNamed:
      return "ExportNamedStmt";
    case StmtKind::ExportDefault:
      return "ExportDefaultStmt";
    case StmtKind::ExportAll:
      return "ExportAllStmt";
  }
  return "Unknown";
}

const char* varKindName(VarKind kind) {
  switch (kind) {
    case VarKind::Var:
      return "var";
    case VarKind::Let:
      return "let";
    case VarKind::Const:
      return "const";
  }
  return "var";
}

const char* unaryOpName(UnaryOp op) {
  switch (op) {
    case UnaryOp::Delete:
      return "delete";
    case UnaryOp::Void:
      return "void";
    case UnaryOp::Typeof:
      return "typeof";
    case UnaryOp::Plus:
      return "+";
    case UnaryOp::Minus:
      return "-";
    case UnaryOp::BitNot:
      return "~";
    case UnaryOp::Not:
      return "!";
  }
  return "?";
}

const char* updateOpName(UpdateOp op) {
  switch (op) {
    case UpdateOp::Increment:
      return "++";
    case UpdateOp::Decrement:
      return "--";
  }
  return "?";
}

const char* binaryOpName(BinaryOp op) {
  switch (op) {
    case BinaryOp::Add:
      return "+";
    case BinaryOp::Subtract:
      return "-";
    case BinaryOp::Multiply:
      return "*";
    case BinaryOp::Divide:
      return "/";
    case BinaryOp::Remainder:
      return "%";
    case BinaryOp::Power:
      return "**";
    case BinaryOp::ShiftLeft:
      return "<<";
    case BinaryOp::ShiftRight:
      return ">>";
    case BinaryOp::ShiftRightUnsigned:
      return ">>>";
    case BinaryOp::Less:
      return "<";
    case BinaryOp::Greater:
      return ">";
    case BinaryOp::LessEqual:
      return "<=";
    case BinaryOp::GreaterEqual:
      return ">=";
    case BinaryOp::Equal:
      return "==";
    case BinaryOp::NotEqual:
      return "!=";
    case BinaryOp::StrictEqual:
      return "===";
    case BinaryOp::StrictNotEqual:
      return "!==";
    case BinaryOp::BitAnd:
      return "&";
    case BinaryOp::BitXor:
      return "^";
    case BinaryOp::BitOr:
      return "|";
    case BinaryOp::In:
      return "in";
    case BinaryOp::InstanceOf:
      return "instanceof";
  }
  return "?";
}

const char* assignOpName(AssignOp op) {
  switch (op) {
    case AssignOp::Assign:
      return "=";
    case AssignOp::Add:
      return "+=";
    case AssignOp::Subtract:
      return "-=";
    case AssignOp::Multiply:
      return "*=";
    case AssignOp::Divide:
      return "/=";
    case AssignOp::Remainder:
      return "%=";
    case AssignOp::Power:
      return "**=";
    case AssignOp::ShiftLeft:
      return "<<=";
    case AssignOp::ShiftRight:
      return ">>=";
    case AssignOp::ShiftRightUnsigned:
      return ">>>=";
    case AssignOp::BitAnd:
      return "&=";
    case AssignOp::BitXor:
      return "^=";
    case AssignOp::BitOr:
      return "|=";
  }
  return "?";
}

}  // namespace bmts
