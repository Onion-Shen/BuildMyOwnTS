#include "bytecode/disassembler.h"

#include <cstddef>
#include <iomanip>
#include <sstream>

#include "runtime/conversions.h"
#include "runtime/utf16.h"

namespace bmts {
namespace {

bool hasOperand(OpCode op) {
  switch (op) {
    case OpCode::PushConstant:
    case OpCode::LoadLocal:
    case OpCode::StoreLocal:
    case OpCode::LoadUpvalue:
    case OpCode::StoreUpvalue:
    case OpCode::MakeClosure:
    case OpCode::Call:
    case OpCode::CallMethod:
    case OpCode::New:
    case OpCode::EnterTry:
    case OpCode::LeaveTry:
    case OpCode::PopHandlers:
    case OpCode::LoadGlobal:
    case OpCode::StoreGlobal:
    case OpCode::ImportModule:
    case OpCode::Jump:
    case OpCode::JumpIfFalse:
    case OpCode::JumpIfTrue:
      return true;
    default:
      return false;
  }
}

std::string quoteText(std::u16string_view text) {
  const std::string utf8 = encodeUtf8(text);
  std::string out = "\"";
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

std::string constantText(const Value& value) {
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
      return quoteText(value.asString()->view());
    case ValueType::Object:
      return "<object>";
    case ValueType::Uninitialized:
      return "<uninitialized>";
  }
  return "<value>";
}

std::string offsetText(std::size_t offset) {
  std::ostringstream out;
  out << std::setw(4) << std::setfill('0') << offset;
  return out.str();
}

std::string disassembleFunction(const FunctionProto& function,
                                const BytecodeModule* module) {
  std::ostringstream out;
  out << "func " << encodeUtf8(function.name) << " (arity " << function.arity
      << ", code " << function.code.size() << ", constants " << function.constants.size()
      << ")\n";

  out << "  constants:\n";
  for (std::size_t index = 0; index < function.constants.size(); ++index) {
    out << "    " << offsetText(index) << ": " << constantText(function.constants[index]) << '\n';
  }

  if (!function.slotNames.empty()) {
    out << "  slots:\n";
    for (std::size_t index = 0; index < function.slotNames.size(); ++index) {
      out << "    " << offsetText(index) << ": ";
      if (function.slotNames[index].empty()) {
        out << "(temp)";
      } else {
        out << encodeUtf8(function.slotNames[index]);
      }
      if (index < function.slotKinds.size() &&
          function.slotKinds[index] == SlotKind::Lexical) {
        out << " (lexical)";
      }
      if (index < function.capturedSlots.size() && function.capturedSlots[index]) {
        out << " (captured)";
      }
      out << '\n';
    }
  }

  if (!function.upvalues.empty()) {
    out << "  upvalues:\n";
    for (std::size_t index = 0; index < function.upvalues.size(); ++index) {
      const UpvalueDescriptor& descriptor = function.upvalues[index];
      out << "    " << offsetText(index) << ": " << encodeUtf8(descriptor.name) << " ; ";
      if (descriptor.fromParentLocal) {
        out << "local " << offsetText(descriptor.index);
      } else {
        out << "upvalue " << offsetText(descriptor.index);
      }
      out << '\n';
    }
  }

  out << "  code:\n";
  for (std::size_t index = 0; index < function.code.size(); ++index) {
    const Instruction& instruction = function.code[index];
    const std::string name = opCodeName(instruction.op);
    out << "    " << offsetText(index) << "  " << name;
    if (hasOperand(instruction.op)) {
      out << std::string(name.size() < 20 ? 20 - name.size() : 1, ' ');
      out << offsetText(instruction.operand);
      if (instruction.op == OpCode::PushConstant) {
        out << " ; ";
        if (instruction.operand < function.constants.size()) {
          out << constantText(function.constants[instruction.operand]);
        } else {
          out << "<bad constant>";
        }
      } else if (instruction.op == OpCode::ImportModule) {
        out << " ; ";
        if (instruction.operand < function.constants.size()) {
          out << constantText(function.constants[instruction.operand]);
        } else {
          out << "<bad constant>";
        }
      } else if (instruction.op == OpCode::LoadLocal ||
                 instruction.op == OpCode::StoreLocal) {
        out << " ; ";
        if (instruction.operand < function.slotNames.size()) {
          if (function.slotNames[instruction.operand].empty()) {
            out << "(temp)";
          } else {
            out << encodeUtf8(function.slotNames[instruction.operand]);
          }
        } else {
          out << "<bad slot>";
        }
      } else if (instruction.op == OpCode::LoadUpvalue ||
                 instruction.op == OpCode::StoreUpvalue) {
        out << " ; ";
        if (instruction.operand < function.upvalues.size()) {
          out << encodeUtf8(function.upvalues[instruction.operand].name);
        } else {
          out << "<bad upvalue>";
        }
      } else if (instruction.op == OpCode::MakeClosure) {
        out << " ; func ";
        if (module != nullptr && instruction.operand < module->functions.size()) {
          out << encodeUtf8(module->functions[instruction.operand].name) << " ("
              << offsetText(instruction.operand) << ")";
        } else {
          out << offsetText(instruction.operand);
        }
      } else if (instruction.op == OpCode::Call ||
                 instruction.op == OpCode::CallMethod ||
                 instruction.op == OpCode::SuperCall ||
                 instruction.op == OpCode::New) {
        out << " ; argc " << instruction.operand;
      } else if (instruction.op == OpCode::EnterTry ||
                 instruction.op == OpCode::LeaveTry) {
        out << " ; handler " << instruction.operand;
      } else if (instruction.op == OpCode::PopHandlers) {
        out << " ; count " << instruction.operand;
      } else if (instruction.op == OpCode::LoadGlobal ||
                 instruction.op == OpCode::StoreGlobal) {
        const bool soft = (instruction.operand & kGlobalSoftFlag) != 0;
        const std::uint32_t constantIndex = instruction.operand & kOperandMask;
        out << " ; ";
        if (constantIndex < function.constants.size()) {
          out << constantText(function.constants[constantIndex]);
        } else {
          out << "<bad constant>";
        }
        if (soft) {
          out << " (soft)";
        }
      } else {
        out << " ; -> " << offsetText(instruction.operand);
      }
    }
    out << '\n';
  }
  return out.str();
}

}  // namespace

std::string disassemble(const FunctionProto& function) {
  return disassembleFunction(function, nullptr);
}

std::string disassemble(const BytecodeModule& module) {
  std::string out;
  for (std::size_t index = 0; index < module.functions.size(); ++index) {
    if (index > 0) {
      out.push_back('\n');
    }
    out += disassembleFunction(module.functions[index], &module);
  }
  return out;
}

}  // namespace bmts
