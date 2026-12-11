#include "syntax/ast_printer.h"

#include <cmath>
#include <cstddef>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "runtime/utf16.h"

namespace bmts {
namespace {

std::string encodeName(std::u16string_view name) { return encodeUtf8(name); }

// 仅用于显示：整数不带小数点，其余保证足够精度且输出稳定。
std::string formatNumber(double value) {
  std::ostringstream out;
  if (std::isfinite(value) && value == std::floor(value) && std::fabs(value) < 1e15) {
    out << std::setprecision(0) << std::fixed << value;
  } else {
    out << std::setprecision(12) << value;
  }
  return out.str();
}

std::string quoteText(std::u16string_view text) {
  const std::string utf8 = encodeUtf8(text);
  std::string out;
  out.push_back('"');
  for (const char ch : utf8) {
    switch (ch) {
      case '\\':
        out += "\\\\";
        break;
      case '"':
        out += "\\\"";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        out.push_back(ch);
        break;
    }
  }
  out.push_back('"');
  return out;
}

class Printer {
 public:
  std::string run(const Program& program) {
    line("Program");
    ++indent_;
    for (const StmtPtr& stmt : program.body) {
      if (stmt) {
        printStmt(*stmt);
      }
    }
    --indent_;
    return out_.str();
  }

  std::string run(const Stmt& stmt) {
    printStmt(stmt);
    return out_.str();
  }

  std::string run(const Expr& expr) {
    printExpr(expr);
    return out_.str();
  }

 private:
  void line(std::string_view text) {
    out_ << std::string(static_cast<std::size_t>(indent_) * 2, ' ') << text << '\n';
  }

  void childExpr(std::string_view label, const Expr& expr) {
    line(label);
    ++indent_;
    printExpr(expr);
    --indent_;
  }

  void childStmt(std::string_view label, const Stmt& stmt) {
    line(label);
    ++indent_;
    printStmt(stmt);
    --indent_;
  }

  void printParameters(const std::vector<Parameter>& parameters) {
    for (const Parameter& parameter : parameters) {
      line(std::string(parameter.rest ? "RestParam " : "Param ") +
           encodeName(parameter.name));
      if (parameter.defaultValue) {
        line("Default");
        ++indent_;
        printExpr(*parameter.defaultValue);
        --indent_;
      }
    }
  }

  void printFunctionTail(const FunctionExpr& function) {
    printParameters(function.parameters);
    if (function.body) {
      line("Body");
      ++indent_;
      printStmt(*function.body);
      --indent_;
    } else if (function.expressionBody) {
      line("ExpressionBody");
      ++indent_;
      printExpr(*function.expressionBody);
      --indent_;
    }
  }

  // 返回 key 的显示文本；computed 时调用方需要再打印 Key 子树。
  static std::string keyLabel(const PropertyKey& key, bool& computed) {
    computed = key.kind == PropertyKey::Kind::Computed;
    switch (key.kind) {
      case PropertyKey::Kind::Identifier:
        return encodeName(key.text);
      case PropertyKey::Kind::String:
        return quoteText(key.text);
      case PropertyKey::Kind::Number:
        return formatNumber(key.number);
      case PropertyKey::Kind::Computed:
        return "computed";
    }
    return std::string();
  }

  void printComputedKey(const PropertyKey& key) {
    if (key.expression) {
      childExpr("Key", *key.expression);
    }
  }

  void printClass(const ClassExpr& classExpr, std::string_view header) {
    std::string text(header);
    if (!classExpr.name.empty()) {
      text += " ";
      text += encodeName(classExpr.name);
    }
    line(text);
    ++indent_;
    if (classExpr.superClass) {
      childExpr("Super", *classExpr.superClass);
    }
    for (const ClassMethod& method : classExpr.methods) {
      std::string methodText;
      if (method.isStatic) {
        methodText += "Static ";
      }
      switch (method.kind) {
        case ClassMethod::Kind::Method:
          methodText += "Method";
          break;
        case ClassMethod::Kind::Get:
          methodText += "Getter";
          break;
        case ClassMethod::Kind::Set:
          methodText += "Setter";
          break;
      }
      bool computed = false;
      methodText += " ";
      methodText += keyLabel(method.key, computed);
      line(methodText);
      ++indent_;
      if (computed) {
        printComputedKey(method.key);
      }
      if (method.function) {
        printFunctionTail(*method.function);
      }
      --indent_;
    }
    --indent_;
  }

  void printObjectProperty(const ObjectProperty& property) {
    bool computed = false;
    const std::string label = keyLabel(property.key, computed);
    switch (property.kind) {
      case ObjectProperty::Kind::Init: {
        if (property.shorthand) {
          line("Shorthand " + label);
          return;
        }
        line("Property " + label);
        ++indent_;
        if (computed) {
          printComputedKey(property.key);
        }
        if (property.value) {
          childExpr("Value", *property.value);
        }
        --indent_;
        return;
      }
      case ObjectProperty::Kind::Method:
        line("Method " + label);
        break;
      case ObjectProperty::Kind::Get:
        line("Getter " + label);
        break;
      case ObjectProperty::Kind::Set:
        line("Setter " + label);
        break;
      case ObjectProperty::Kind::Spread:
        line("Spread");
        ++indent_;
        if (property.value) {
          childExpr("Value", *property.value);
        }
        --indent_;
        return;
    }
    ++indent_;
    if (computed) {
      printComputedKey(property.key);
    }
    if (property.function) {
      printFunctionTail(*property.function);
    }
    --indent_;
  }

  void printStmt(const Stmt& stmt) {
    switch (stmt.kind) {
      case StmtKind::Empty:
        line("Empty");
        return;
      case StmtKind::Block: {
        const auto& block = static_cast<const BlockStmt&>(stmt);
        line("Block");
        ++indent_;
        for (const StmtPtr& child : block.body) {
          if (child) {
            printStmt(*child);
          }
        }
        --indent_;
        return;
      }
      case StmtKind::Expression: {
        const auto& expression = static_cast<const ExpressionStmt&>(stmt);
        line("ExpressionStmt");
        ++indent_;
        if (expression.expression) {
          printExpr(*expression.expression);
        }
        --indent_;
        return;
      }
      case StmtKind::Variable: {
        const auto& variable = static_cast<const VariableStmt&>(stmt);
        line(std::string("VariableStmt ") + varKindName(variable.varKind));
        ++indent_;
        for (const Declarator& declarator : variable.declarations) {
          line("Declarator " + encodeName(declarator.name));
          if (declarator.init) {
            ++indent_;
            childExpr("Init", *declarator.init);
            --indent_;
          }
        }
        --indent_;
        return;
      }
      case StmtKind::If: {
        const auto& ifStmt = static_cast<const IfStmt&>(stmt);
        line("If");
        ++indent_;
        if (ifStmt.test) {
          childExpr("Test", *ifStmt.test);
        }
        if (ifStmt.consequent) {
          childStmt("Then", *ifStmt.consequent);
        }
        if (ifStmt.alternate) {
          childStmt("Else", *ifStmt.alternate);
        }
        --indent_;
        return;
      }
      case StmtKind::While: {
        const auto& whileStmt = static_cast<const WhileStmt&>(stmt);
        line("While");
        ++indent_;
        if (whileStmt.test) {
          childExpr("Test", *whileStmt.test);
        }
        if (whileStmt.body) {
          childStmt("Body", *whileStmt.body);
        }
        --indent_;
        return;
      }
      case StmtKind::DoWhile: {
        const auto& doWhile = static_cast<const DoWhileStmt&>(stmt);
        line("DoWhile");
        ++indent_;
        if (doWhile.body) {
          childStmt("Body", *doWhile.body);
        }
        if (doWhile.test) {
          childExpr("Test", *doWhile.test);
        }
        --indent_;
        return;
      }
      case StmtKind::For: {
        const auto& forStmt = static_cast<const ForStmt&>(stmt);
        line("For");
        ++indent_;
        if (forStmt.init) {
          childStmt("Init", *forStmt.init);
        }
        if (forStmt.test) {
          childExpr("Test", *forStmt.test);
        }
        if (forStmt.update) {
          childExpr("Update", *forStmt.update);
        }
        if (forStmt.body) {
          childStmt("Body", *forStmt.body);
        }
        --indent_;
        return;
      }
      case StmtKind::ForIn:
      case StmtKind::ForOf: {
        const auto& loop = static_cast<const ForInOfStmt&>(stmt);
        line(stmt.kind == StmtKind::ForOf ? "ForOf" : "ForIn");
        ++indent_;
        if (loop.left) {
          childStmt("Left", *loop.left);
        }
        if (loop.right) {
          childExpr("Right", *loop.right);
        }
        if (loop.body) {
          childStmt("Body", *loop.body);
        }
        --indent_;
        return;
      }
      case StmtKind::Return: {
        const auto& returnStmt = static_cast<const ReturnStmt&>(stmt);
        line("Return");
        if (returnStmt.argument) {
          ++indent_;
          childExpr("Argument", *returnStmt.argument);
          --indent_;
        }
        return;
      }
      case StmtKind::Break: {
        const auto& breakStmt = static_cast<const BreakStmt&>(stmt);
        line(breakStmt.label.empty() ? "Break" : "Break " + encodeName(breakStmt.label));
        return;
      }
      case StmtKind::Continue: {
        const auto& continueStmt = static_cast<const ContinueStmt&>(stmt);
        line(continueStmt.label.empty() ? "Continue"
                                        : "Continue " + encodeName(continueStmt.label));
        return;
      }
      case StmtKind::Throw: {
        const auto& throwStmt = static_cast<const ThrowStmt&>(stmt);
        line("Throw");
        if (throwStmt.argument) {
          childExpr("Argument", *throwStmt.argument);
        }
        return;
      }
      case StmtKind::Try: {
        const auto& tryStmt = static_cast<const TryStmt&>(stmt);
        line("Try");
        ++indent_;
        if (tryStmt.block) {
          printStmt(*tryStmt.block);
        }
        if (tryStmt.handler) {
          line(tryStmt.catchParameter.empty()
                   ? "Catch"
                   : "Catch " + encodeName(tryStmt.catchParameter));
          ++indent_;
          printStmt(*tryStmt.handler);
          --indent_;
        }
        if (tryStmt.finalizer) {
          line("Finally");
          ++indent_;
          printStmt(*tryStmt.finalizer);
          --indent_;
        }
        --indent_;
        return;
      }
      case StmtKind::Switch: {
        const auto& switchStmt = static_cast<const SwitchStmt&>(stmt);
        line("Switch");
        ++indent_;
        if (switchStmt.discriminant) {
          childExpr("Discriminant", *switchStmt.discriminant);
        }
        for (const SwitchClause& clause : switchStmt.clauses) {
          line(clause.test ? "Case" : "Default");
          ++indent_;
          if (clause.test) {
            childExpr("Test", *clause.test);
          }
          for (const StmtPtr& child : clause.statements) {
            if (child) {
              printStmt(*child);
            }
          }
          --indent_;
        }
        --indent_;
        return;
      }
      case StmtKind::Function: {
        const auto& decl = static_cast<const FunctionDeclStmt&>(stmt);
        line("FunctionDecl " + (decl.function ? encodeName(decl.function->name) : ""));
        ++indent_;
        if (decl.function) {
          printFunctionTail(*decl.function);
        }
        --indent_;
        return;
      }
      case StmtKind::Class: {
        const auto& decl = static_cast<const ClassDeclStmt&>(stmt);
        if (decl.classExpr) {
          printClass(*decl.classExpr, "ClassDecl");
        } else {
          line("ClassDecl");
        }
        return;
      }
      case StmtKind::Debugger:
        line("Debugger");
        return;
      case StmtKind::Labeled: {
        const auto& labeled = static_cast<const LabeledStmt&>(stmt);
        line("Labeled " + encodeName(labeled.label));
        if (labeled.body) {
          ++indent_;
          printStmt(*labeled.body);
          --indent_;
        }
        return;
      }
      case StmtKind::Import: {
        const auto& import = static_cast<const ImportStmt&>(stmt);
        line("ImportStmt " + quoteText(import.source));
        ++indent_;
        for (const ImportBinding& binding : import.bindings) {
          const char* kind = "Named";
          if (binding.kind == ImportBinding::Kind::Default) {
            kind = "Default";
          } else if (binding.kind == ImportBinding::Kind::Namespace) {
            kind = "Namespace";
          }
          std::string text(kind);
          text += ' ';
          text += encodeName(binding.local);
          if (binding.kind == ImportBinding::Kind::Named) {
            text += " <- ";
            text += encodeName(binding.imported);
          }
          line(text);
        }
        --indent_;
        return;
      }
      case StmtKind::ExportNamed: {
        const auto& exportStmt = static_cast<const ExportNamedStmt&>(stmt);
        line(exportStmt.hasSource ? "ExportNamedStmt from " + quoteText(exportStmt.source)
                                  : "ExportNamedStmt");
        ++indent_;
        if (exportStmt.declaration) {
          printStmt(*exportStmt.declaration);
        }
        for (const ExportSpecifier& specifier : exportStmt.specifiers) {
          line("Export " + encodeName(specifier.local) + " as " +
               encodeName(specifier.exported));
        }
        --indent_;
        return;
      }
      case StmtKind::ExportDefault: {
        const auto& exportStmt = static_cast<const ExportDefaultStmt&>(stmt);
        line("ExportDefaultStmt");
        ++indent_;
        if (exportStmt.declaration) {
          printStmt(*exportStmt.declaration);
        } else if (exportStmt.expression) {
          printExpr(*exportStmt.expression);
        }
        --indent_;
        return;
      }
      case StmtKind::ExportAll: {
        const auto& exportStmt = static_cast<const ExportAllStmt&>(stmt);
        std::string text = "ExportAllStmt " + quoteText(exportStmt.source);
        if (exportStmt.hasNamespace) {
          text += " as ";
          text += encodeName(exportStmt.namespaceName);
        }
        line(text);
        return;
      }
    }
  }

  void printExpr(const Expr& expr) {
    switch (expr.kind) {
      case ExprKind::NullLiteral:
        line("Null");
        return;
      case ExprKind::BooleanLiteral: {
        const auto& literal = static_cast<const BooleanLiteralExpr&>(expr);
        line(literal.value ? "Bool true" : "Bool false");
        return;
      }
      case ExprKind::NumberLiteral: {
        const auto& literal = static_cast<const NumberLiteralExpr&>(expr);
        line("Number " + formatNumber(literal.value));
        return;
      }
      case ExprKind::StringLiteral: {
        const auto& literal = static_cast<const StringLiteralExpr&>(expr);
        line("String " + quoteText(literal.value));
        return;
      }
      case ExprKind::TemplateLiteral: {
        const auto& literal = static_cast<const TemplateLiteralExpr&>(expr);
        line("Template");
        ++indent_;
        for (std::size_t index = 0; index < literal.quasis.size(); ++index) {
          line("Quasi " + quoteText(literal.quasis[index].cooked));
          if (index < literal.substitutions.size() && literal.substitutions[index]) {
            line("Substitution");
            ++indent_;
            printExpr(*literal.substitutions[index]);
            --indent_;
          }
        }
        --indent_;
        return;
      }
      case ExprKind::Identifier: {
        const auto& identifier = static_cast<const IdentifierExpr&>(expr);
        line("Identifier " + encodeName(identifier.name));
        return;
      }
      case ExprKind::This:
        line("This");
        return;
      case ExprKind::Super:
        line("Super");
        return;
      case ExprKind::ArrayLiteral: {
        const auto& literal = static_cast<const ArrayLiteralExpr&>(expr);
        line("Array");
        ++indent_;
        for (const ExprPtr& element : literal.elements) {
          if (!element) {
            line("Hole");
            continue;
          }
          line("Element");
          ++indent_;
          printExpr(*element);
          --indent_;
        }
        --indent_;
        return;
      }
      case ExprKind::ObjectLiteral: {
        const auto& literal = static_cast<const ObjectLiteralExpr&>(expr);
        line("Object");
        ++indent_;
        for (const ObjectProperty& property : literal.properties) {
          printObjectProperty(property);
        }
        --indent_;
        return;
      }
      case ExprKind::Function: {
        const auto& function = static_cast<const FunctionExpr&>(expr);
        line(function.name.empty() ? "Function" : "Function " + encodeName(function.name));
        ++indent_;
        printFunctionTail(function);
        --indent_;
        return;
      }
      case ExprKind::Arrow: {
        const auto& function = static_cast<const FunctionExpr&>(expr);
        line("Arrow");
        ++indent_;
        printFunctionTail(function);
        --indent_;
        return;
      }
      case ExprKind::Class: {
        const auto& classExpr = static_cast<const ClassExpr&>(expr);
        printClass(classExpr, "Class");
        return;
      }
      case ExprKind::Unary: {
        const auto& unary = static_cast<const UnaryExpr&>(expr);
        line(std::string("Unary ") + unaryOpName(unary.op));
        ++indent_;
        if (unary.operand) {
          printExpr(*unary.operand);
        }
        --indent_;
        return;
      }
      case ExprKind::Update: {
        const auto& update = static_cast<const UpdateExpr&>(expr);
        line(std::string("Update ") + updateOpName(update.op) +
             (update.prefix ? " prefix" : " postfix"));
        ++indent_;
        if (update.operand) {
          printExpr(*update.operand);
        }
        --indent_;
        return;
      }
      case ExprKind::Binary: {
        const auto& binary = static_cast<const BinaryExpr&>(expr);
        line(std::string("Binary ") + binaryOpName(binary.op));
        ++indent_;
        if (binary.left) {
          printExpr(*binary.left);
        }
        if (binary.right) {
          printExpr(*binary.right);
        }
        --indent_;
        return;
      }
      case ExprKind::Logical: {
        const auto& logical = static_cast<const LogicalExpr&>(expr);
        line(logical.isAnd ? "Logical &&" : "Logical ||");
        ++indent_;
        if (logical.left) {
          printExpr(*logical.left);
        }
        if (logical.right) {
          printExpr(*logical.right);
        }
        --indent_;
        return;
      }
      case ExprKind::Conditional: {
        const auto& conditional = static_cast<const ConditionalExpr&>(expr);
        line("Conditional");
        ++indent_;
        if (conditional.test) {
          childExpr("Test", *conditional.test);
        }
        if (conditional.consequent) {
          childExpr("Then", *conditional.consequent);
        }
        if (conditional.alternate) {
          childExpr("Else", *conditional.alternate);
        }
        --indent_;
        return;
      }
      case ExprKind::Assignment: {
        const auto& assignment = static_cast<const AssignmentExpr&>(expr);
        line(std::string("Assignment ") + assignOpName(assignment.op));
        ++indent_;
        if (assignment.target) {
          childExpr("Target", *assignment.target);
        }
        if (assignment.value) {
          childExpr("Value", *assignment.value);
        }
        --indent_;
        return;
      }
      case ExprKind::Sequence: {
        const auto& sequence = static_cast<const SequenceExpr&>(expr);
        line("Sequence");
        ++indent_;
        for (const ExprPtr& element : sequence.expressions) {
          if (element) {
            printExpr(*element);
          }
        }
        --indent_;
        return;
      }
      case ExprKind::Member: {
        const auto& member = static_cast<const MemberExpr&>(expr);
        line(member.computed ? "Member []" : "Member .");
        ++indent_;
        if (member.object) {
          childExpr("Object", *member.object);
        }
        if (member.property) {
          childExpr("Property", *member.property);
        }
        --indent_;
        return;
      }
      case ExprKind::Call: {
        const auto& call = static_cast<const CallExpr&>(expr);
        line("Call");
        ++indent_;
        if (call.callee) {
          childExpr("Callee", *call.callee);
        }
        for (const ExprPtr& argument : call.arguments) {
          if (argument) {
            childExpr("Argument", *argument);
          }
        }
        --indent_;
        return;
      }
      case ExprKind::New: {
        const auto& newExpr = static_cast<const NewExpr&>(expr);
        line("New");
        ++indent_;
        if (newExpr.callee) {
          childExpr("Callee", *newExpr.callee);
        }
        for (const ExprPtr& argument : newExpr.arguments) {
          if (argument) {
            childExpr("Argument", *argument);
          }
        }
        --indent_;
        return;
      }
      case ExprKind::Paren: {
        const auto& paren = static_cast<const ParenExpr&>(expr);
        line("Paren");
        ++indent_;
        if (paren.expression) {
          printExpr(*paren.expression);
        }
        --indent_;
        return;
      }
      case ExprKind::Spread: {
        const auto& spread = static_cast<const SpreadExpr&>(expr);
        line("Spread");
        ++indent_;
        if (spread.argument) {
          printExpr(*spread.argument);
        }
        --indent_;
        return;
      }
    }
  }

  std::ostringstream out_;
  int indent_ = 0;
};

}  // namespace

std::string formatAst(const Program& program) {
  Printer printer;
  return printer.run(program);
}

std::string formatAst(const Stmt& stmt) {
  Printer printer;
  return printer.run(stmt);
}

std::string formatAst(const Expr& expr) {
  Printer printer;
  return printer.run(expr);
}

}  // namespace bmts
