#include "vm/debugger.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bytecode/closure.h"
#include "common/source.h"
#include "runtime/conversions.h"
#include "runtime/object.h"
#include "runtime/utf16.h"
#include "syntax/ast.h"
#include "syntax/parser.h"
#include "vm/native.h"

namespace bmts {
namespace {

constexpr std::size_t kMaxDisplayItems = 16;
constexpr int kMaxDisplayDepth = 3;

std::string displayType(const Value& value) {
  if (value.isObject()) {
    if (dynamic_cast<GcArray*>(value.asObject()) != nullptr) {
      return "array";
    }
    if (dynamic_cast<GcClosure*>(value.asObject()) != nullptr ||
        dynamic_cast<GcNativeFunction*>(value.asObject()) != nullptr) {
      return "function";
    }
    return "object";
  }
  return encodeUtf8(typeOf(value));
}

std::string quoteString(const std::u16string& text) {
  std::string out = "\"";
  for (const char16_t unit : text) {
    switch (unit) {
      case u'"':
        out += "\\\"";
        break;
      case u'\\':
        out += "\\\\";
        break;
      case u'\n':
        out += "\\n";
        break;
      case u'\r':
        out += "\\r";
        break;
      case u'\t':
        out += "\\t";
        break;
      default:
        if (unit < 0x20 || unit == 0x7F) {
          static constexpr char kHex[] = "0123456789abcdef";
          out += "\\u00";
          out += kHex[(static_cast<unsigned>(unit) >> 4) & 0xF];
          out += kHex[static_cast<unsigned>(unit) & 0xF];
        } else {
          out += encodeUtf8(std::u16string_view(&unit, 1));
        }
        break;
    }
  }
  out += '"';
  return out;
}

bool isExpandableObject(const Value& value) {
  if (!value.isObject()) {
    return false;
  }
  if (dynamic_cast<GcClosure*>(value.asObject()) != nullptr) {
    return false;
  }
  if (dynamic_cast<GcNativeFunction*>(value.asObject()) != nullptr) {
    return false;
  }
  return dynamic_cast<GcRecord*>(value.asObject()) != nullptr;
}

std::string formatImpl(const Value& value, int depth, std::vector<const GcObject*>& seen);

std::string formatArray(const GcArray& array, int depth, std::vector<const GcObject*>& seen) {
  std::string out = "[";
  const std::size_t shown = std::min<std::size_t>(array.length(), kMaxDisplayItems);
  for (std::size_t index = 0; index < shown; ++index) {
    if (index > 0) {
      out += ", ";
    }
    if (!array.hasIndex(index)) {
      out += "<hole>";
      continue;
    }
    out += formatImpl(array.at(index), depth - 1, seen);
  }
  if (array.length() > shown) {
    out += ", ...";
  }
  out += "]";
  return out;
}

std::string formatRecord(const GcRecord& record, int depth, std::vector<const GcObject*>& seen) {
  std::string out = "{";
  const std::vector<std::u16string> keys = record.ownEnumerableKeys();
  const std::size_t shown = std::min<std::size_t>(keys.size(), kMaxDisplayItems);
  for (std::size_t index = 0; index < shown; ++index) {
    if (index > 0) {
      out += ", ";
    }
    out += encodeUtf8(keys[index]);
    out += ": ";
    const std::optional<Property> property = record.getOwnProperty(keys[index]);
    out += formatImpl(property.has_value() ? property->value : Value::undefined(), depth - 1,
                      seen);
  }
  if (keys.size() > shown) {
    out += ", ...";
  }
  out += "}";
  return out;
}

std::string formatImpl(const Value& value, int depth, std::vector<const GcObject*>& seen) {
  switch (value.type()) {
    case ValueType::Undefined:
      return "undefined";
    case ValueType::Null:
      return "null";
    case ValueType::Boolean:
      return value.asBoolean() ? "true" : "false";
    case ValueType::Number:
      return numberToString(value.asNumber());
    case ValueType::String:
      return quoteString(std::u16string(value.asString()->view()));
    case ValueType::Uninitialized:
      return "<uninitialized>";
    case ValueType::Object:
      break;
  }
  GcObject* object = value.asObject();
  if (const auto* closure = dynamic_cast<GcClosure*>(object); closure != nullptr) {
    return "[Function: " + encodeUtf8(closure->function->name) + "]";
  }
  if (const auto* native = dynamic_cast<GcNativeFunction*>(object); native != nullptr) {
    return "[Function: " + encodeUtf8(native->name) + "]";
  }
  if (depth <= 0 ||
      std::find(seen.begin(), seen.end(), object) != seen.end()) {
    return dynamic_cast<GcArray*>(object) != nullptr ? "[...]" : "{...}";
  }
  seen.push_back(object);
  std::string out;
  if (const auto* array = dynamic_cast<GcArray*>(object); array != nullptr) {
    out = formatArray(*array, depth, seen);
  } else if (const auto* record = dynamic_cast<GcRecord*>(object); record != nullptr) {
    out = formatRecord(*record, depth, seen);
  } else {
    out = "[object]";
  }
  seen.pop_back();
  return out;
}

int32_t toInt32(const Value& value) {
  const double number = toNumber(value);
  if (!std::isfinite(number)) {
    return 0;
  }
  double truncated = std::fmod(std::trunc(number), 4294967296.0);
  if (truncated < 0.0) {
    truncated += 4294967296.0;
  }
  if (truncated >= 2147483648.0) {
    truncated -= 4294967296.0;
  }
  return static_cast<int32_t>(truncated);
}

uint32_t toUint32(const Value& value) {
  return static_cast<uint32_t>(toInt32(value));
}

}  // namespace

// 调试器表达式求值器：直接读 AST，不经过字节码，因此可以访问暂停帧的槽位。
// 支持打印/观察常用的表达式子集；赋值、new 与 super 明确报错，避免副作用歧义。
class DebugEval {
 public:
  DebugEval(Vm& vm, std::string& error) : vm_(vm), error_(error) {}

  bool eval(const Expr& expr, Value& out) {
    switch (expr.kind) {
      case ExprKind::NullLiteral:
        out = Value::null();
        return true;
      case ExprKind::BooleanLiteral:
        out = Value::boolean(static_cast<const BooleanLiteralExpr&>(expr).value);
        return true;
      case ExprKind::NumberLiteral:
        out = Value::number(static_cast<const NumberLiteralExpr&>(expr).value);
        return true;
      case ExprKind::StringLiteral:
        out = vm_.makeString(static_cast<const StringLiteralExpr&>(expr).value);
        return true;
      case ExprKind::TemplateLiteral:
        return evalTemplate(static_cast<const TemplateLiteralExpr&>(expr), out);
      case ExprKind::Identifier:
        return evalIdentifier(static_cast<const IdentifierExpr&>(expr).name, out);
      case ExprKind::This:
        return evalThis(out);
      case ExprKind::Paren:
        return eval(*static_cast<const ParenExpr&>(expr).expression, out);
      case ExprKind::ArrayLiteral:
        return evalArray(static_cast<const ArrayLiteralExpr&>(expr), out);
      case ExprKind::ObjectLiteral:
        return evalObject(static_cast<const ObjectLiteralExpr&>(expr), out);
      case ExprKind::Unary:
        return evalUnary(static_cast<const UnaryExpr&>(expr), out);
      case ExprKind::Binary:
        return evalBinary(static_cast<const BinaryExpr&>(expr), out);
      case ExprKind::Logical:
        return evalLogical(static_cast<const LogicalExpr&>(expr), out);
      case ExprKind::Conditional:
        return evalConditional(static_cast<const ConditionalExpr&>(expr), out);
      case ExprKind::Sequence:
        return evalSequence(static_cast<const SequenceExpr&>(expr), out);
      case ExprKind::Member:
        return evalMember(static_cast<const MemberExpr&>(expr), out);
      case ExprKind::Call:
        return evalCall(static_cast<const CallExpr&>(expr), out);
      case ExprKind::Spread:
        return fail("spread is not valid here");
      case ExprKind::Assignment:
        return fail("assignment is not supported in debugger expressions");
      case ExprKind::Update:
        return fail("update expressions are not supported in debugger expressions");
      case ExprKind::New:
        return fail("'new' is not supported in debugger expressions");
      case ExprKind::Super:
        return fail("'super' is not supported in debugger expressions");
      case ExprKind::Function:
      case ExprKind::Arrow:
      case ExprKind::Class:
        return fail("function and class expressions are not supported in debugger expressions");
    }
    return fail("unsupported expression");
  }

 private:
  bool fail(std::string message) {
    error_ = std::move(message);
    return false;
  }

  bool evalTemplate(const TemplateLiteralExpr& expr, Value& out) {
    std::u16string text = expr.quasis.front().cooked;
    for (std::size_t index = 0; index < expr.substitutions.size(); ++index) {
      Value part;
      if (!eval(*expr.substitutions[index], part)) {
        return false;
      }
      text += toString(part);
      text += expr.quasis[index + 1].cooked;
    }
    out = vm_.makeString(text);
    return true;
  }

  bool evalThis(Value& out) {
    const Frame& frame = vm_.frameAt(vm_.frameCount() - 1);
    if (frame.function->thisSlot.has_value()) {
      return vm_.readSlot(frame, *frame.function->thisSlot, out);
    }
    out = Value::undefined();
    return true;
  }

  bool lookup(const std::u16string& name, Value& out, bool& found) {
    const Frame& frame = vm_.frameAt(vm_.frameCount() - 1);
    for (std::size_t index = frame.function->slotNames.size(); index > 0; --index) {
      const std::size_t slot = index - 1;
      if (frame.function->slotNames[slot] == name) {
        found = vm_.readSlot(frame, static_cast<std::uint32_t>(slot), out);
        return true;
      }
    }
    if (frame.closure != nullptr) {
      const std::vector<UpvalueDescriptor>& upvalues = frame.function->upvalues;
      for (std::size_t index = 0; index < upvalues.size(); ++index) {
        if (upvalues[index].name == name && index < frame.closure->upvalues.size()) {
          out = frame.closure->upvalues[index]->value;
          found = true;
          return true;
        }
      }
    }
    if (vm_.globalObject()->hasProperty(name)) {
      found = vm_.getProperty(Value::object(vm_.globalObject()), name, out);
      return found;
    }
    found = false;
    out = Value::undefined();
    return true;
  }

  bool evalIdentifier(const std::u16string& name, Value& out) {
    bool found = false;
    if (!lookup(name, out, found)) {
      return fail(vm_.error().empty() ? "cannot read identifier" : vm_.error());
    }
    if (!found) {
      return fail(encodeUtf8(name) + " is not defined");
    }
    if (out.isUninitialized()) {
      return fail("cannot access '" + encodeUtf8(name) + "' before initialization");
    }
    return true;
  }

  bool evalArray(const ArrayLiteralExpr& expr, Value& out) {
    auto* array = vm_.heap_.make<GcArray>(vm_.arrayPrototype());
    for (const ExprPtr& element : expr.elements) {
      if (!element) {
        (void)array->elide();
        continue;
      }
      if (element->kind == ExprKind::Spread) {
        Value source;
        if (!eval(*static_cast<const SpreadExpr&>(*element).argument, source)) {
          return false;
        }
        std::vector<Value> items;
        if (!vm_.iterateToArray(source, items)) {
          return fail(vm_.error().empty() ? "value is not iterable" : vm_.error());
        }
        for (const Value& item : items) {
          (void)array->append(item);
        }
        continue;
      }
      Value value;
      if (!eval(*element, value)) {
        return false;
      }
      (void)array->append(value);
    }
    out = Value::object(array);
    return true;
  }

  bool evalObject(const ObjectLiteralExpr& expr, Value& out) {
    auto* object = vm_.heap_.make<GcRecord>(vm_.objectPrototype());
    for (const ObjectProperty& property : expr.properties) {
      if (property.kind == ObjectProperty::Kind::Spread) {
        Value source;
        if (!eval(*property.value, source)) {
          return false;
        }
        auto* record = source.isObject() ? dynamic_cast<GcRecord*>(source.asObject()) : nullptr;
        if (record == nullptr) {
          continue;
        }
        for (const std::u16string& key : record->ownEnumerableKeys()) {
          const std::optional<Property> copied = record->getOwnProperty(key);
          if (copied.has_value()) {
            (void)object->defineOwnProperty(key, *copied);
          }
        }
        continue;
      }
      if (property.kind != ObjectProperty::Kind::Init) {
        return fail("methods and accessors are not supported in debugger expressions");
      }
      std::u16string key;
      if (property.key.kind == PropertyKey::Kind::Computed) {
        Value keyValue;
        if (!eval(*property.key.expression, keyValue)) {
          return false;
        }
        key = toString(keyValue);
      } else if (property.key.kind == PropertyKey::Kind::Number) {
        key = decodeUtf8(numberToString(property.key.number)).text;
      } else {
        key = property.key.text;
      }
      Value value;
      if (!eval(*property.value, value)) {
        return false;
      }
      Property defined;
      defined.value = value;
      (void)object->defineOwnProperty(key, std::move(defined));
    }
    out = Value::object(object);
    return true;
  }

  bool evalUnary(const UnaryExpr& expr, Value& out) {
    if (expr.op == UnaryOp::Typeof) {
      if (expr.operand->kind == ExprKind::Identifier) {
        const std::u16string& name = static_cast<const IdentifierExpr&>(*expr.operand).name;
        Value value;
        bool found = false;
        if (!lookup(name, value, found)) {
          return fail("typeof failed");
        }
        out = vm_.makeString(found ? typeOf(value) : u"undefined");
        return true;
      }
      Value value;
      if (!eval(*expr.operand, value)) {
        return false;
      }
      out = vm_.makeString(typeOf(value));
      return true;
    }
    Value value;
    if (!eval(*expr.operand, value)) {
      return false;
    }
    switch (expr.op) {
      case UnaryOp::Void:
        out = Value::undefined();
        return true;
      case UnaryOp::Plus:
        out = Value::number(toNumber(value));
        return true;
      case UnaryOp::Minus:
        out = Value::number(-toNumber(value));
        return true;
      case UnaryOp::Not:
        out = Value::boolean(!toBoolean(value));
        return true;
      case UnaryOp::BitNot:
        out = Value::number(static_cast<double>(~toInt32(value)));
        return true;
      case UnaryOp::Delete:
        return fail("'delete' is not supported in debugger expressions");
      case UnaryOp::Typeof:
        break;
    }
    return fail("unsupported unary operator");
  }

  bool evalBinary(const BinaryExpr& expr, Value& out) {
    Value left;
    Value right;
    if (!eval(*expr.left, left) || !eval(*expr.right, right)) {
      return false;
    }
    switch (expr.op) {
      case BinaryOp::Add:
        if (left.isString() || right.isString()) {
          out = vm_.makeString(toString(left) + toString(right));
        } else {
          out = Value::number(toNumber(left) + toNumber(right));
        }
        return true;
      case BinaryOp::Subtract:
        out = Value::number(toNumber(left) - toNumber(right));
        return true;
      case BinaryOp::Multiply:
        out = Value::number(toNumber(left) * toNumber(right));
        return true;
      case BinaryOp::Divide:
        out = Value::number(toNumber(left) / toNumber(right));
        return true;
      case BinaryOp::Remainder:
        out = Value::number(std::fmod(toNumber(left), toNumber(right)));
        return true;
      case BinaryOp::Power:
        out = Value::number(std::pow(toNumber(left), toNumber(right)));
        return true;
      case BinaryOp::ShiftLeft:
        out = Value::number(static_cast<double>(toInt32(left) << (toUint32(right) & 31u)));
        return true;
      case BinaryOp::ShiftRight:
        out = Value::number(static_cast<double>(toInt32(left) >> (toUint32(right) & 31u)));
        return true;
      case BinaryOp::ShiftRightUnsigned:
        out = Value::number(
            static_cast<double>(toUint32(left) >> (toUint32(right) & 31u)));
        return true;
      case BinaryOp::BitAnd:
        out = Value::number(static_cast<double>(toInt32(left) & toInt32(right)));
        return true;
      case BinaryOp::BitXor:
        out = Value::number(static_cast<double>(toInt32(left) ^ toInt32(right)));
        return true;
      case BinaryOp::BitOr:
        out = Value::number(static_cast<double>(toInt32(left) | toInt32(right)));
        return true;
      case BinaryOp::Less:
        out = Value::boolean(lessThan(left, right));
        return true;
      case BinaryOp::Greater:
        out = Value::boolean(lessThan(right, left));
        return true;
      case BinaryOp::LessEqual:
        out = Value::boolean(lessEqual(left, right));
        return true;
      case BinaryOp::GreaterEqual:
        out = Value::boolean(lessEqual(right, left));
        return true;
      case BinaryOp::Equal:
        out = Value::boolean(looseEquals(left, right));
        return true;
      case BinaryOp::NotEqual:
        out = Value::boolean(!looseEquals(left, right));
        return true;
      case BinaryOp::StrictEqual:
        out = Value::boolean(left.strictEquals(right));
        return true;
      case BinaryOp::StrictNotEqual:
        out = Value::boolean(!left.strictEquals(right));
        return true;
      case BinaryOp::In:
        return fail("'in' is not supported in debugger expressions");
      case BinaryOp::InstanceOf:
        return fail("'instanceof' is not supported in debugger expressions");
    }
    return fail("unsupported binary operator");
  }

  bool evalLogical(const LogicalExpr& expr, Value& out) {
    Value left;
    if (!eval(*expr.left, left)) {
      return false;
    }
    const bool takeRight = expr.isAnd ? toBoolean(left) : !toBoolean(left);
    if (!takeRight) {
      out = left;
      return true;
    }
    return eval(*expr.right, out);
  }

  bool evalConditional(const ConditionalExpr& expr, Value& out) {
    Value test;
    if (!eval(*expr.test, test)) {
      return false;
    }
    return eval(toBoolean(test) ? *expr.consequent : *expr.alternate, out);
  }

  bool evalSequence(const SequenceExpr& expr, Value& out) {
    for (const ExprPtr& item : expr.expressions) {
      if (!eval(*item, out)) {
        return false;
      }
    }
    return true;
  }

  // 非计算成员键是 Identifier，求值会查找同名变量；这里单独取出名字。
  bool memberKey(const MemberExpr& expr, std::u16string& key) {
    if (!expr.computed && expr.property->kind == ExprKind::Identifier) {
      key = static_cast<const IdentifierExpr&>(*expr.property).name;
      return true;
    }
    Value value;
    if (!eval(*expr.property, value)) {
      return false;
    }
    key = toString(value);
    return true;
  }

  bool evalMember(const MemberExpr& expr, Value& out) {
    Value object;
    if (!eval(*expr.object, object)) {
      return false;
    }
    std::u16string key;
    if (!memberKey(expr, key)) {
      return false;
    }
    if (!vm_.getProperty(object, key, out)) {
      return fail(vm_.error().empty() ? "cannot read property" : vm_.error());
    }
    return true;
  }

  bool evalArguments(const std::vector<ExprPtr>& arguments, std::vector<Value>& out) {
    for (const ExprPtr& argument : arguments) {
      if (argument->kind == ExprKind::Spread) {
        Value source;
        if (!eval(*static_cast<const SpreadExpr&>(*argument).argument, source)) {
          return false;
        }
        std::vector<Value> items;
        if (!vm_.iterateToArray(source, items)) {
          return fail(vm_.error().empty() ? "value is not iterable" : vm_.error());
        }
        for (Value& item : items) {
          out.push_back(std::move(item));
        }
        continue;
      }
      Value value;
      if (!eval(*argument, value)) {
        return false;
      }
      out.push_back(std::move(value));
    }
    return true;
  }

  bool evalCall(const CallExpr& expr, Value& out) {
    Value callee;
    Value receiver = Value::undefined();
    if (expr.callee->kind == ExprKind::Member) {
      const auto& member = static_cast<const MemberExpr&>(*expr.callee);
      if (!eval(*member.object, receiver)) {
        return false;
      }
      std::u16string key;
      if (!memberKey(member, key)) {
        return false;
      }
      if (!vm_.getProperty(receiver, key, callee)) {
        return fail(vm_.error().empty() ? "cannot read property" : vm_.error());
      }
    } else if (!eval(*expr.callee, callee)) {
      return false;
    }
    std::vector<Value> arguments;
    if (!evalArguments(expr.arguments, arguments)) {
      return false;
    }
    if (!vm_.callValue(callee, receiver, std::move(arguments), out)) {
      return fail(vm_.error().empty() ? "call failed" : vm_.error());
    }
    return true;
  }

  Vm& vm_;
  std::string& error_;
};

Debugger::Debugger(Vm& vm) : vm_(vm) {
  vm_.heap().addRoot(this);
  vm_.setDebugHook(this);
}

Debugger::~Debugger() {
  if (vm_.hook_ == this) {
    vm_.setDebugHook(nullptr);
  }
  vm_.heap().removeRoot(this);
}

void Debugger::bindModule(const BytecodeModule& module) {
  module_ = &module;
  file_ = module.sourceName;
  entryReported_ = false;
}

bool Debugger::verifyLine(std::uint32_t line) const {
  if (module_ == nullptr) {
    return false;
  }
  for (const FunctionProto& function : module_->functions) {
    if (function.debug.resolveOffset(line).has_value()) {
      return true;
    }
  }
  return false;
}

std::vector<BreakpointStatus> Debugger::setBreakpoints(
    const std::string& file, const std::vector<std::uint32_t>& lines) {
  breakpointLines_.clear();
  std::vector<BreakpointStatus> statuses;
  statuses.reserve(lines.size());
  if (!file_.empty() && file != file_) {
    for (const std::uint32_t line : lines) {
      statuses.push_back(
          BreakpointStatus{line, false, "breakpoints must target the running file"});
    }
    return statuses;
  }
  for (const std::uint32_t line : lines) {
    if (line == 0) {
      statuses.push_back(BreakpointStatus{line, false, "invalid line"});
      continue;
    }
    if (!verifyLine(line)) {
      statuses.push_back(
          BreakpointStatus{line, false, "no executable code at this line"});
      continue;
    }
    breakpointLines_.push_back(line);
    statuses.push_back(BreakpointStatus{line, true, {}});
  }
  std::sort(breakpointLines_.begin(), breakpointLines_.end());
  breakpointLines_.erase(std::unique(breakpointLines_.begin(), breakpointLines_.end()),
                         breakpointLines_.end());
  return statuses;
}

void Debugger::clearBreakpoints() { breakpointLines_.clear(); }

bool Debugger::lineHasBreakpoint(std::uint32_t line) const {
  return std::binary_search(breakpointLines_.begin(), breakpointLines_.end(), line);
}

Debugger::FrameLocation Debugger::locationOf(const Frame& frame) const {
  FrameLocation result;
  if (frame.function == nullptr) {
    return result;
  }
  const std::optional<DebugLineEntry> entry = frame.function->debug.lineFor(frame.pc);
  if (!entry.has_value()) {
    return result;
  }
  result.location.file = file_;
  result.location.line = entry->line;
  result.location.column = entry->column;
  result.location.valid = true;
  return result;
}

void Debugger::pauseAt(const Vm& vm, std::uint32_t pc, std::string reason) {
  if (vm.frameCount() == 0) {
    return;
  }
  const Frame& frame = vm.frameAt(vm.frameCount() - 1);
  Frame probe = frame;
  probe.pc = pc;
  const FrameLocation location = locationOf(probe);
  stop_.stopped = true;
  stop_.reason = std::move(reason);
  stop_.location = location.location;
  stop_.depth = vm.frameCount();
  pausedPc_ = pc;
  clearHandles();
}

bool Debugger::onInstruction(const Vm& vm, const std::uint32_t pc) {
  if (evaluating_ || vm.frameCount() == 0) {
    return false;
  }
  if (module_ == nullptr && vm.module() != nullptr) {
    bindModule(*vm.module());
  }
  const std::size_t depth = vm.frameCount();
  if (pauseRequested_.exchange(false)) {
    pauseAt(vm, pc, "pause");
    return true;
  }
  const Frame& frame = vm.frameAt(depth - 1);
  const std::optional<DebugLineEntry> entry = frame.function->debug.lineFor(pc);
  if (skipPcValid_) {
    if (depth == skipDepth_) {
      const bool sameLine =
          entry.has_value() && entry->line == skipLine_ && pc >= skipPc_;
      if (sameLine) {
        return false;
      }
      skipPcValid_ = false;
    } else if (depth < skipDepth_) {
      skipPcValid_ = false;
    }
    // depth > skipDepth_（正在执行被调函数）：保留跳过状态，等返回后再按行判断，
    // 否则回到调用行的剩余指令会立刻再次命中断点。
  }
  if (stopOnEntry_ && !entryReported_) {
    entryReported_ = true;
    pauseAt(vm, pc, "entry");
    return true;
  }
  if (entry.has_value() && lineHasBreakpoint(entry->line)) {
    pauseAt(vm, pc, "breakpoint");
    return true;
  }
  if (stepMode_ != StepMode::Continue) {
    bool hit = false;
    const std::uint32_t line = entry.has_value() ? entry->line : 0;
    switch (stepMode_) {
      case StepMode::Into:
        hit = depth < stepDepth_ || line != stepLine_;
        break;
      case StepMode::Over:
        hit = depth < stepDepth_ || (depth == stepDepth_ && line != stepLine_);
        break;
      case StepMode::Out:
        hit = depth < stepDepth_;
        break;
      case StepMode::Continue:
        break;
    }
    if (hit) {
      stepMode_ = StepMode::Continue;
      pauseAt(vm, pc, "step");
      return true;
    }
  }
  return false;
}

bool Debugger::onThrow(const Vm& vm) {
  if (evaluating_ || !exceptionBreak_ || vm.frameCount() == 0) {
    return false;
  }
  const std::size_t depth = vm.frameCount();
  const std::uint32_t pc = vm.frameAt(depth - 1).pc - 1;
  if (skipThrowValid_) {
    if (depth == skipThrowDepth_ && pc == skipThrowPc_) {
      skipThrowValid_ = false;
      return false;
    }
    skipThrowValid_ = false;
  }
  pauseAt(vm, pc, "exception");
  return true;
}

bool Debugger::onDebugBreak(const Vm& vm) {
  if (evaluating_ || vm.frameCount() == 0) {
    return false;
  }
  pauseAt(vm, vm.frameAt(vm.frameCount() - 1).pc - 1, "debugger");
  return true;
}

void Debugger::resumeContinue() {
  skipPcValid_ = stop_.stopped;
  skipDepth_ = stop_.depth;
  skipLine_ = stop_.location.line;
  skipPc_ = pausedPc_;
  if (stop_.reason == "exception") {
    skipThrowValid_ = true;
    skipThrowDepth_ = stop_.depth;
    skipThrowPc_ = pausedPc_;
  }
  stepMode_ = StepMode::Continue;
  stopped_ = false;
  stop_.stopped = false;
  clearHandles();
}

void Debugger::resumeStep(const StepMode mode) {
  skipPcValid_ = stop_.stopped;
  skipDepth_ = stop_.depth;
  skipLine_ = stop_.location.line;
  skipPc_ = pausedPc_;
  if (stop_.reason == "exception") {
    skipThrowValid_ = true;
    skipThrowDepth_ = stop_.depth;
    skipThrowPc_ = pausedPc_;
  }
  stepMode_ = mode;
  stepDepth_ = stop_.depth;
  stepLine_ = stop_.location.line;
  stopped_ = false;
  stop_.stopped = false;
  clearHandles();
}

std::vector<DebugFrameInfo> Debugger::stackTrace() const {
  std::vector<DebugFrameInfo> frames;
  const std::size_t count = vm_.frameCount();
  frames.reserve(count);
  for (std::size_t index = count; index > 0; --index) {
    const std::size_t frameIndex = index - 1;
    const Frame& frame = vm_.frameAt(frameIndex);
    DebugFrameInfo info;
    info.index = frameIndex;
    info.name = frame.function != nullptr ? frame.function->name : u"<unknown>";
    Frame probe = frame;
    if (stop_.stopped && frameIndex + 1 == stop_.depth) {
      probe.pc = pausedPc_;
    }
    info.pc = probe.pc;
    const FrameLocation location = locationOf(probe);
    info.location = location.location;
    info.location.file = file_;
    frames.push_back(std::move(info));
  }
  return frames;
}

std::uint64_t Debugger::handleFor(const Value& value) {
  if (!isExpandableObject(value)) {
    return 0;
  }
  const std::uint64_t handle = nextHandle_++;
  handles_.emplace(handle, value);
  return handle;
}

bool Debugger::valueOfHandle(const std::uint64_t handle, Value& out) const {
  const auto it = handles_.find(handle);
  if (it == handles_.end()) {
    return false;
  }
  out = it->second;
  return true;
}

void Debugger::clearHandles() {
  handles_.clear();
  nextHandle_ = 1;
}

std::vector<DebugVariable> Debugger::locals(const std::size_t frameIndex) {
  std::vector<DebugVariable> variables;
  if (frameIndex >= vm_.frameCount()) {
    return variables;
  }
  const Frame& frame = vm_.frameAt(frameIndex);
  const FunctionProto& function = *frame.function;
  for (std::size_t slot = 0; slot < function.slotNames.size(); ++slot) {
    const std::u16string& name = function.slotNames[slot];
    if (name.empty()) {
      continue;
    }
    Value value;
    if (!vm_.readSlot(frame, static_cast<std::uint32_t>(slot), value)) {
      continue;
    }
    DebugVariable variable;
    variable.name = name;
    variable.value = formatValue(value);
    variable.type = displayType(value);
    variable.handle = handleFor(value);
    variables.push_back(std::move(variable));
  }
  return variables;
}

std::vector<DebugVariable> Debugger::properties(const std::uint64_t handle) {
  std::vector<DebugVariable> variables;
  const auto it = handles_.find(handle);
  if (it == handles_.end() || !it->second.isObject()) {
    return variables;
  }
  const Value value = it->second;
  if (const auto* array = dynamic_cast<GcArray*>(value.asObject()); array != nullptr) {
    DebugVariable length;
    length.name = u"length";
    length.value = numberToString(static_cast<double>(array->length()));
    length.type = "number";
    variables.push_back(std::move(length));
    for (std::size_t index = 0; index < array->length(); ++index) {
      if (!array->hasIndex(index)) {
        continue;
      }
      DebugVariable variable;
      variable.name = arrayIndexKey(index);
      const Value element = array->at(index);
      variable.value = formatValue(element);
      variable.type = displayType(element);
      variable.handle = handleFor(element);
      variables.push_back(std::move(variable));
    }
  }
  auto* record = dynamic_cast<GcRecord*>(value.asObject());
  if (record != nullptr && dynamic_cast<GcArray*>(record) == nullptr) {
    for (const std::u16string& key : record->ownEnumerableKeys()) {
      const std::optional<Property> property = record->getOwnProperty(key);
      if (!property.has_value()) {
        continue;
      }
      DebugVariable variable;
      variable.name = key;
      variable.value = formatValue(property->value);
      variable.type = displayType(property->value);
      variable.handle = handleFor(property->value);
      variables.push_back(std::move(variable));
    }
  }
  return variables;
}

bool Debugger::evaluate(const std::u16string_view expression, Value& out,
                        std::string& error) {
  if (!stop_.stopped || vm_.frameCount() == 0) {
    error = "program is not paused";
    return false;
  }
  SourceFile source("<debug>", std::u16string(expression));
  ExpressionParseResult parsed = parseSingleExpression(source);
  if (!parsed.diagnostics.empty()) {
    error = "syntax error: " + parsed.diagnostics.front().message;
    return false;
  }
  if (!parsed.expression) {
    error = "empty expression";
    return false;
  }

  // 求值可能抛异常。VM 的异常展开会改写帧栈、处理器与值栈，因此整段
  // 快照并在结束后恢复，保证暂停现场不被破坏。
  const std::vector<Frame> savedFrames = vm_.frames_;
  const std::vector<Vm::HandlerEntry> savedHandlers = vm_.handlers_;
  const std::vector<Value> savedStack = vm_.stack_;
  const bool savedPaused = vm_.paused_;
  const std::string savedError = vm_.error_;
  const Value savedResult = vm_.lastResult_;
  vm_.error_.clear();
  const auto restore = [&]() {
    vm_.frames_ = savedFrames;
    vm_.handlers_ = savedHandlers;
    vm_.stack_ = savedStack;
    vm_.paused_ = savedPaused;
    vm_.error_ = savedError;
    vm_.lastResult_ = savedResult;
  };

  evaluating_ = true;
  DebugEval evaluator(vm_, error);
  const bool ok = evaluator.eval(*parsed.expression, out);
  evaluating_ = false;
  restore();
  return ok;
}

std::string Debugger::formatValue(const Value& value) {
  std::vector<const GcObject*> seen;
  return formatImpl(value, kMaxDisplayDepth, seen);
}

void Debugger::trace(GcVisitor& visitor) const {
  for (const auto& entry : handles_) {
    const Value& value = entry.second;
    if (value.isObject()) {
      visitor.visit(value.asObject());
    } else if (value.isString()) {
      visitor.visit(value.asString());
    }
  }
}

}  // namespace bmts
