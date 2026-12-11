#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "bytecode/bytecode.h"
#include "runtime/gc.h"
#include "runtime/value.h"
#include "vm/vm.h"

namespace bmts {

enum class StepMode : std::uint8_t { Continue, Into, Over, Out };

struct BreakpointStatus {
  std::uint32_t line = 0;
  bool verified = false;
  std::string message;  // 未验证时说明原因
};

struct DebugLocation {
  std::string file;
  std::uint32_t line = 0;    // 1 基
  std::uint32_t column = 0;  // 0 基
  bool valid = false;
};

struct DebugFrameInfo {
  std::size_t index = 0;  // 在 Vm::frames_ 中的下标；栈顶最大
  std::u16string name;
  DebugLocation location;
  std::uint32_t pc = 0;
};

struct DebugVariable {
  std::u16string name;
  std::string value;
  std::string type;
  std::uint64_t handle = 0;  // 0 表示不可展开
};

struct DebugStop {
  bool stopped = false;
  std::string reason;  // breakpoint / step / pause / entry / exception / debugger
  DebugLocation location;
  std::size_t depth = 0;
};

// 平台无关的调试核心：持有断点集合与单步状态机，通过 DebugHook 决定何时
// 暂停；对外只暴露栈/变量/求值等原始数据，不涉及 DAP、source map 或 IO。
//
// 约定：除了 requestPause() 可以从读线程调用，其余接口都只在执行线程使用。
class Debugger final : public DebugHook, public GcRoot {
 public:
  explicit Debugger(Vm& vm);
  ~Debugger() override;

  Debugger(const Debugger&) = delete;
  Debugger& operator=(const Debugger&) = delete;

  // 绑定即将执行的模块（必须在 vm.run 之前调用一次）。
  void bindModule(const BytecodeModule& module);

  [[nodiscard]] const std::string& file() const { return file_; }

  // 设置某个文件的断点；返回逐行验证结果。当前实现只支持单一模块文件。
  std::vector<BreakpointStatus> setBreakpoints(const std::string& file,
                                               const std::vector<std::uint32_t>& lines);
  void clearBreakpoints();
  void setExceptionBreakpoints(bool enabled) { exceptionBreak_ = enabled; }
  void setStopOnEntry(bool enabled) { stopOnEntry_ = enabled; }

  // 读线程可调用：下一次指令边界暂停。
  void requestPause() { pauseRequested_.store(true); }

  void resumeContinue();
  void resumeStep(StepMode mode);
  [[nodiscard]] const DebugStop& stop() const { return stop_; }

  [[nodiscard]] std::vector<DebugFrameInfo> stackTrace() const;
  std::vector<DebugVariable> locals(std::size_t frameIndex);
  // 展开对象句柄：数组下标、length 与自有可枚举属性。
  std::vector<DebugVariable> properties(std::uint64_t handle);
  [[nodiscard]] std::uint64_t handleFor(const Value& value);
  [[nodiscard]] bool valueOfHandle(std::uint64_t handle, Value& out) const;

  // 在当前 frame 的作用域里求值表达式（可能执行函数调用，有副作用）。
  bool evaluate(std::u16string_view expression, Value& out, std::string& error);

  // 调试器显示用：原始值转文本，对象做浅层展开并限制循环引用。
  [[nodiscard]] static std::string formatValue(const Value& value);

  // ---------------------------------------------------------------- DebugHook
  bool onInstruction(const Vm& vm, std::uint32_t pc) override;
  bool onThrow(const Vm& vm) override;
  bool onDebugBreak(const Vm& vm) override;
  void trace(GcVisitor& visitor) const override;

 private:
  struct FrameLocation {
    DebugLocation location;
    std::size_t depth = 0;
    std::uint32_t pc = 0;
  };

  [[nodiscard]] FrameLocation locationOf(const Frame& frame) const;
  void pauseAt(const Vm& vm, std::uint32_t pc, std::string reason);
  void clearHandles();
  [[nodiscard]] bool verifyLine(std::uint32_t line) const;
  [[nodiscard]] bool lineHasBreakpoint(std::uint32_t line) const;

  Vm& vm_;
  const BytecodeModule* module_ = nullptr;
  std::string file_;
  std::vector<std::uint32_t> breakpointLines_;  // 保持有序、去重
  bool exceptionBreak_ = false;
  bool stopOnEntry_ = false;
  bool entryReported_ = false;

  std::atomic<bool> pauseRequested_{false};

  bool stopped_ = false;
  DebugStop stop_;
  std::uint32_t pausedPc_ = 0;
  StepMode stepMode_ = StepMode::Continue;
  std::size_t stepDepth_ = 0;
  std::uint32_t stepLine_ = 0;

  // 恢复后跳过当前语句所在行的后续指令：断点与单步都只按「行」触发，
  // 同一条语句编译出的多条指令不应让断点反复命中。向后跳转（pc 变小）
  // 视为重新到达该行（单行循环里的断点仍会再次命中）。
  bool skipPcValid_ = false;
  std::size_t skipDepth_ = 0;
  std::uint32_t skipLine_ = 0;
  std::uint32_t skipPc_ = 0;
  bool skipThrowValid_ = false;
  std::size_t skipThrowDepth_ = 0;
  std::uint32_t skipThrowPc_ = 0;

  bool evaluating_ = false;

  std::unordered_map<std::uint64_t, Value> handles_;
  std::uint64_t nextHandle_ = 1;

  friend class DebugEval;
};

}  // namespace bmts
