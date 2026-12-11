#pragma once

#include <string>

#include "bytecode/bytecode.h"

namespace bmts {

// 稳定的文本反汇编，供 CLI 与测试使用。格式：
//   func main (arity 0, code N, constants M)
//     constants:
//       0000: 40
//     code:
//       0000  PUSH_CONST          0000 ; 40
//       0001  RETURN
std::string disassemble(const BytecodeModule& module);
std::string disassemble(const FunctionProto& function);

}  // namespace bmts
