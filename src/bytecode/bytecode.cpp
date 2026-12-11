#include "bytecode/bytecode.h"

#include <algorithm>
#include <cstddef>

namespace bmts {

const char* opCodeName(OpCode op) {
  switch (op) {
    case OpCode::PushUndefined:
      return "PUSH_UNDEFINED";
    case OpCode::PushNull:
      return "PUSH_NULL";
    case OpCode::PushTrue:
      return "PUSH_TRUE";
    case OpCode::PushFalse:
      return "PUSH_FALSE";
    case OpCode::PushConstant:
      return "PUSH_CONST";
    case OpCode::Pop:
      return "POP";
    case OpCode::Dup:
      return "DUP";
    case OpCode::LoadLocal:
      return "LOAD_LOCAL";
    case OpCode::StoreLocal:
      return "STORE_LOCAL";
    case OpCode::LoadUpvalue:
      return "LOAD_UPVALUE";
    case OpCode::StoreUpvalue:
      return "STORE_UPVALUE";
    case OpCode::MakeClosure:
      return "MAKE_CLOSURE";
    case OpCode::Call:
      return "CALL";
    case OpCode::CallMethod:
      return "CALL_METHOD";
    case OpCode::CallArgs:
      return "CALL_ARGS";
    case OpCode::CallMethodArgs:
      return "CALL_METHOD_ARGS";
    case OpCode::SuperCall:
      return "SUPER_CALL";
    case OpCode::SuperCallArgs:
      return "SUPER_CALL_ARGS";
    case OpCode::New:
      return "NEW";
    case OpCode::NewArgs:
      return "NEW_ARGS";
    case OpCode::NewArray:
      return "NEW_ARRAY";
    case OpCode::ArrayAppend:
      return "ARRAY_APPEND";
    case OpCode::ArrayElide:
      return "ARRAY_ELIDE";
    case OpCode::ArrayAppendAll:
      return "ARRAY_APPEND_ALL";
    case OpCode::NewObject:
      return "NEW_OBJECT";
    case OpCode::ObjectAssign:
      return "OBJECT_ASSIGN";
    case OpCode::GetProperty:
      return "GET_PROPERTY";
    case OpCode::SetProperty:
      return "SET_PROPERTY";
    case OpCode::DeleteProperty:
      return "DELETE_PROPERTY";
    case OpCode::In:
      return "IN";
    case OpCode::InstanceOf:
      return "INSTANCE_OF";
    case OpCode::OwnKeys:
      return "OWN_KEYS";
    case OpCode::Iterate:
      return "ITERATE";
    case OpCode::Dup2:
      return "DUP2";
    case OpCode::EnterTry:
      return "ENTER_TRY";
    case OpCode::LeaveTry:
      return "LEAVE_TRY";
    case OpCode::PopHandlers:
      return "POP_HANDLERS";
    case OpCode::Throw:
      return "THROW";
    case OpCode::LoadGlobal:
      return "LOAD_GLOBAL";
    case OpCode::StoreGlobal:
      return "STORE_GLOBAL";
    case OpCode::ImportModule:
      return "IMPORT_MODULE";
    case OpCode::CopyExports:
      return "COPY_EXPORTS";
    case OpCode::Add:
      return "ADD";
    case OpCode::Subtract:
      return "SUBTRACT";
    case OpCode::Multiply:
      return "MULTIPLY";
    case OpCode::Divide:
      return "DIVIDE";
    case OpCode::Remainder:
      return "REMAINDER";
    case OpCode::Power:
      return "POWER";
    case OpCode::BitAnd:
      return "BIT_AND";
    case OpCode::BitOr:
      return "BIT_OR";
    case OpCode::BitXor:
      return "BIT_XOR";
    case OpCode::ShiftLeft:
      return "SHIFT_LEFT";
    case OpCode::ShiftRight:
      return "SHIFT_RIGHT";
    case OpCode::ShiftRightUnsigned:
      return "SHIFT_RIGHT_UNSIGNED";
    case OpCode::Negate:
      return "NEGATE";
    case OpCode::UnaryPlus:
      return "UNARY_PLUS";
    case OpCode::LogicalNot:
      return "LOGICAL_NOT";
    case OpCode::BitNot:
      return "BIT_NOT";
    case OpCode::TypeOf:
      return "TYPEOF";
    case OpCode::Less:
      return "LESS";
    case OpCode::Greater:
      return "GREATER";
    case OpCode::LessEqual:
      return "LESS_EQUAL";
    case OpCode::GreaterEqual:
      return "GREATER_EQUAL";
    case OpCode::Equal:
      return "EQUAL";
    case OpCode::NotEqual:
      return "NOT_EQUAL";
    case OpCode::StrictEqual:
      return "STRICT_EQUAL";
    case OpCode::StrictNotEqual:
      return "STRICT_NOT_EQUAL";
    case OpCode::Jump:
      return "JUMP";
    case OpCode::JumpIfFalse:
      return "JUMP_IF_FALSE";
    case OpCode::JumpIfTrue:
      return "JUMP_IF_TRUE";
    case OpCode::LoadSuper:
      return "LOAD_SUPER";
    case OpCode::SetHome:
      return "SET_HOME";
    case OpCode::InheritHome:
      return "INHERIT_HOME";
    case OpCode::SetPrototype:
      return "SET_PROTOTYPE";
    case OpCode::Return:
      return "RETURN";
    case OpCode::DebugBreak:
      return "DEBUG_BREAK";
  }
  return "UNKNOWN";
}

void DebugInfo::record(std::uint32_t codeOffset, std::uint32_t line, std::uint32_t column) {
  if (!entries_.empty()) {
    const DebugLineEntry& last = entries_.back();
    if (last.line == line && last.column == column) {
      return;
    }
  }
  DebugLineEntry entry;
  entry.codeOffset = codeOffset;
  entry.line = line;
  entry.column = column;
  entries_.push_back(entry);
}

std::optional<DebugLineEntry> DebugInfo::lineFor(std::uint32_t codeOffset) const {
  if (entries_.empty()) {
    return std::nullopt;
  }
  const auto it = std::upper_bound(
      entries_.begin(), entries_.end(), codeOffset,
      [](std::uint32_t offset, const DebugLineEntry& entry) {
        return offset < entry.codeOffset;
      });
  if (it == entries_.begin()) {
    return std::nullopt;
  }
  return *(it - 1);
}

std::optional<std::uint32_t> DebugInfo::resolveOffset(std::uint32_t line) const {
  // 行号在编译器发射顺序下单调不减；这里用线性扫描，避免对不变量做过度假设。
  for (const DebugLineEntry& entry : entries_) {
    if (entry.line == line) {
      return entry.codeOffset;
    }
  }
  return std::nullopt;
}

}  // namespace bmts
