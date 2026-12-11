#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "common/span.h"
#include "runtime/value.h"

namespace bmts {

// 固定宽度的栈式字节码。每条指令占一项（逻辑上 8 字节：op + operand），
// pc 是「指令下标」；调试信息中的 codeOffset 同样以指令下标计。
enum class OpCode : std::uint8_t {
  PushUndefined,
  PushNull,
  PushTrue,
  PushFalse,
  PushConstant,  // operand: constants 下标
  Pop,
  Dup,
  LoadLocal,   // operand: 局部槽位下标
  StoreLocal,  // operand: 局部槽位下标；弹出栈顶写入槽位
  LoadUpvalue,   // operand: 闭包 upvalue 下标
  StoreUpvalue,  // operand: 闭包 upvalue 下标；弹出栈顶写入 cell
  MakeClosure,   // operand: 模块内函数下标；按描述符捕获 cell
  Call,          // operand: 实参个数；栈上是 callee 后跟实参
  CallMethod,    // operand: 实参个数；栈上是 receiver、callee、实参
  CallArgs,      // [callee, argArray] -> [result]；用于展开实参
  CallMethodArgs,  // [receiver, callee, argArray] -> [result]
  SuperCall,     // operand: 实参个数；[receiver, parentCtor, args...] -> [result]
  SuperCallArgs, // [receiver, parentCtor, argArray] -> [result]
  New,           // operand: 实参个数；栈上是 callee 后跟实参
  NewArgs,       // [callee, argArray] -> [result]；展开实参的构造调用
  NewArray,      // 创建一个空数组
  ArrayAppend,   // [array, value] -> [array]
  ArrayElide,    // [array] -> [array]；追加空洞
  ArrayAppendAll,  // [array, iterable] -> [array]
  NewObject,     // 创建一个空对象
  ObjectAssign,  // [target, source] -> [target]；复制 source 的自有可枚举属性
  GetProperty,   // [object, key] -> [value]
  SetProperty,   // [object, key, value] -> [value]
  DeleteProperty,  // [object, key] -> [bool]
  In,            // [key, object] -> [bool]
  InstanceOf,    // [object, constructor] -> [bool]
  OwnKeys,       // [object] -> [array of string keys]
  Iterate,       // [iterable] -> [array]；按迭代协议物化
  Dup2,          // [a, b] -> [a, b, a, b]
  EnterTry,      // operand: handlers 下标；压入运行时处理器
  LeaveTry,      // operand: handlers 下标；正常离开 try/catch 时弹出处理器
  PopHandlers,   // operand: 个数；break/continue 跳出 try 时丢弃处理器
  Throw,         // 弹出栈顶并开始展开
  LoadGlobal,    // operand: 名字字符串在 constants 中的下标
  StoreGlobal,   // operand: 同上；弹出栈顶写入全局对象
  ImportModule,  // operand: 模块说明符字符串在 constants 中的下标；压入导出命名空间
  CopyExports,   // [target, source] -> [target]；复制 source 的自有可枚举属性（跳过 default）
  Add,
  Subtract,
  Multiply,
  Divide,
  Remainder,
  Power,
  BitAnd,
  BitOr,
  BitXor,
  ShiftLeft,
  ShiftRight,
  ShiftRightUnsigned,
  Negate,
  UnaryPlus,
  LogicalNot,
  BitNot,
  TypeOf,
  Less,
  Greater,
  LessEqual,
  GreaterEqual,
  Equal,
  NotEqual,
  StrictEqual,
  StrictNotEqual,
  Jump,         // operand: 目标指令下标
  JumpIfFalse,  // 弹出条件；为假时跳转
  JumpIfTrue,   // 弹出条件；为真时跳转
  LoadSuper,    // 压入当前闭包 home object 的原型（类继承的 super 查找起点）
  SetHome,      // [closure, home] -> [closure]
  InheritHome,  // [closure] -> [closure]；箭头函数继承外层的 home object
  SetPrototype, // [object, proto] -> [object]
  Return,
  // `debugger;`：无操作；挂钩子时停在这里（语句已经执行完，恢复后不会重复）。
  DebugBreak,
};

[[nodiscard]] const char* opCodeName(OpCode op);

struct Instruction {
  OpCode op = OpCode::Return;
  std::uint32_t operand = 0;
};

// 调试行表条目：只记录源码位置发生变化的指令（类似 Lua 的 lineinfo）。
// line 为 1 基，column 为 0 基，与 DAP 的约定一致。
struct DebugLineEntry {
  std::uint32_t codeOffset = 0;
  std::uint32_t line = 1;
  std::uint32_t column = 0;
};

class DebugInfo {
 public:
  // 由编译器在发射指令时调用；与上一条位置相同时自动忽略。
  void record(std::uint32_t codeOffset, std::uint32_t line, std::uint32_t column);

  // 查 pc 对应的源码位置（取不大于 pc 的最近条目）。
  [[nodiscard]] std::optional<DebugLineEntry> lineFor(std::uint32_t codeOffset) const;

  // 返回第一条位于指定行的指令下标；该行没有可执行代码时为空。
  [[nodiscard]] std::optional<std::uint32_t> resolveOffset(std::uint32_t line) const;

  [[nodiscard]] const std::vector<DebugLineEntry>& entries() const { return entries_; }

 private:
  std::vector<DebugLineEntry> entries_;
};

// 闭包捕获描述：创建闭包时，从父帧的某个局部槽位（fromParentLocal）或
// 父闭包的某个 upvalue 取出一个 cell。name 只用于反汇编与调试。
struct UpvalueDescriptor {
  std::u16string name;
  bool fromParentLocal = false;
  std::uint32_t index = 0;
};

// 槽位进入帧时的初始状态。var/参数/临时槽位从 undefined 开始；
// let/const 槽位从「未初始化」开始，声明语句执行后才可读（运行时 TDZ）。
enum class SlotKind : std::uint8_t { Local, Lexical };

// try 的处理器表。两个目标都可以为空；catch 优先于 finally，
// finally 通过编译期内联展开，这里的目标只用于异常转移（随后重新抛出）。
inline constexpr std::uint32_t kNoHandlerTarget = 0xFFFFFFFFu;

// LOAD_GLOBAL 操作数的高位：软读取。名字不存在时得到 undefined 而不是
// ReferenceError，供 `typeof 未声明名字` 使用；低位仍是常量下标。
inline constexpr std::uint32_t kGlobalSoftFlag = 0x80000000u;

// BreakContinue 之外的 PopHandlers 计数上限：操作数低 31 位。
inline constexpr std::uint32_t kOperandMask = 0x7FFFFFFFu;

struct HandlerInfo {
  std::uint32_t catchTarget = kNoHandlerTarget;
  std::uint32_t finallyTarget = kNoHandlerTarget;
};

struct FunctionProto {
  std::u16string name;
  bool isArrow = false;
  // class 构造器只能通过 NEW 调用，普通 CALL/CALL_METHOD 会抛 TypeError。
  bool isClassConstructor = false;
  // 固定参数个数；rest 参数不占 parameterSlots，实参从这里开始收集。
  std::uint32_t arity = 0;
  std::optional<std::uint32_t> restSlot;
  // 参数到槽位的映射。this/self 是隐式槽位，可能出现在参数之前或之后，
  // 因此不能假设参数总在 0..arity-1。
  std::vector<std::uint32_t> parameterSlots;
  // 使用 `this` 时由编译器分配；普通调用写入 undefined，M6 的方法调用写入接收者。
  std::optional<std::uint32_t> thisSlot;
  // 模块入口的隐藏槽位：exports 来自 ESM 导出对象；其余三个只在 CommonJS
  // 包装器中出现。它们和普通局部槽一样参与捕获与 GC 扫描。
  std::optional<std::uint32_t> exportsSlot;
  std::optional<std::uint32_t> moduleSlot;
  std::optional<std::uint32_t> filenameSlot;
  std::optional<std::uint32_t> dirnameSlot;
  // 具名函数表达式的自身名字绑定；调用时写入闭包对象本身。
  std::optional<std::uint32_t> selfSlot;
  // 局部槽位名：下标即槽位号；空名字表示编译器临时槽位。
  // 槽位总数等于 slotNames.size()，帧进入时全部初始化为 undefined。
  std::vector<std::u16string> slotNames;
  // 被内层函数捕获的槽位在运行时存放 GcCell*，读写自动解引用。
  std::vector<bool> capturedSlots;
  // 与 slotNames 对齐的槽位初始状态。
  std::vector<SlotKind> slotKinds;
  std::vector<HandlerInfo> handlers;
  std::vector<UpvalueDescriptor> upvalues;
  std::vector<Instruction> code;
  std::vector<Value> constants;
  DebugInfo debug;
  Span sourceSpan;
};

struct BytecodeModule {
  std::vector<FunctionProto> functions;
  std::uint32_t mainFunction = 0;
  // 调试器用它把断点请求与模块对应起来。反汇编与执行不读取该字段。
  std::string sourceName;
};

}  // namespace bmts
