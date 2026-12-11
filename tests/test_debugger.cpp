#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "bytecode/compiler.h"
#include "common/source.h"
#include "harness.h"
#include "runtime/conversions.h"
#include "runtime/utf16.h"
#include "syntax/parser.h"
#include "vm/debugger.h"
#include "vm/vm.h"

namespace {

using namespace bmts;

// 持有一次调试会话的全部对象，声明顺序保证 GC 与模块的生命周期正确。
struct DebugSession {
  GcHeap heap;
  std::unique_ptr<BytecodeModule> module;
  std::unique_ptr<Vm> vm;
  std::unique_ptr<Debugger> debugger;
  std::string diagnostics;

  explicit DebugSession(std::u16string_view text) {
    const SourceFile source("<debug-test>", std::u16string(text));
    ParseResult parsed = parse(source);
    if (!parsed.diagnostics.empty() || parsed.program == nullptr) {
      for (const Diagnostic& diagnostic : parsed.diagnostics) {
        diagnostics += diagnostic.message + "\n";
      }
      return;
    }
    CompileResult compiled = compileProgram(*parsed.program, source, heap);
    for (const Diagnostic& diagnostic : compiled.diagnostics) {
      diagnostics += diagnostic.message + "\n";
    }
    if (!compiled.diagnostics.empty()) {
      return;
    }
    module = std::move(compiled.module);
    vm = std::make_unique<Vm>(heap);
    debugger = std::make_unique<Debugger>(*vm);
    debugger->bindModule(*module);
  }

  bool ready() const { return vm != nullptr; }

  RunResult run() {
    debugger->setStopOnEntry(false);
    return vm->run(*module);
  }

  void breakAt(std::uint32_t line) {
    (void)debugger->setBreakpoints("<debug-test>", {line});
  }

  std::string evaluate(std::u16string_view expression) {
    Value value;
    std::string error;
    if (!debugger->evaluate(expression, value, error)) {
      return "<error: " + error + ">";
    }
    return Debugger::formatValue(value);
  }
};

BMTS_TEST(Debugger, breakpoint_stack_locals_and_evaluate) {
  DebugSession session(u"let x = 1;\nlet y = x + 2;\nlet z = y * 2;\n");
  BMTS_ASSERT_TRUE(session.ready());
  BMTS_EXPECT_EQ(session.diagnostics, std::string{});

  session.breakAt(2);
  const RunResult paused = session.run();
  BMTS_EXPECT_TRUE(paused.status == RunStatus::Paused);
  BMTS_ASSERT_TRUE(session.debugger->stop().stopped);
  BMTS_EXPECT_EQ(session.debugger->stop().reason, std::string("breakpoint"));
  BMTS_EXPECT_EQ(session.debugger->stop().location.line, 2u);

  const std::vector<DebugFrameInfo> frames = session.debugger->stackTrace();
  BMTS_ASSERT_TRUE(frames.size() == 1);
  BMTS_EXPECT_EQ(encodeUtf8(frames.front().name), std::string("main"));
  BMTS_EXPECT_EQ(frames.front().location.line, 2u);

  const std::vector<DebugVariable> locals = session.debugger->locals(frames.front().index);
  bool sawX = false;
  for (const DebugVariable& variable : locals) {
    if (variable.name == u"x") {
      sawX = true;
      BMTS_EXPECT_EQ(variable.value, std::string("1"));
      BMTS_EXPECT_EQ(variable.type, std::string("number"));
    }
  }
  BMTS_EXPECT_TRUE(sawX);

  BMTS_EXPECT_EQ(session.evaluate(u"x + 1"), std::string("2"));
  BMTS_EXPECT_TRUE(session.evaluate(u"y").find("before initialization") != std::string::npos);
  BMTS_EXPECT_TRUE(session.evaluate(u"missing").find("not defined") != std::string::npos);

  session.debugger->resumeContinue();
  const RunResult finished = session.vm->resume();
  BMTS_EXPECT_TRUE(finished.status == RunStatus::Completed);
}

BMTS_TEST(Debugger, step_into_over_and_out) {
  DebugSession session(
      u"function add(a) {\n"
      u"  let b = a + 1;\n"
      u"  let c = b + 1;\n"
      u"  return c;\n"
      u"}\n"
      u"let total = add(1);\n"
      u"let done = total + 1;\n");
  BMTS_ASSERT_TRUE(session.ready());

  session.breakAt(6);
  BMTS_EXPECT_TRUE(session.run().status == RunStatus::Paused);

  session.debugger->resumeStep(StepMode::Into);
  BMTS_EXPECT_TRUE(session.vm->resume().status == RunStatus::Paused);
  BMTS_ASSERT_TRUE(session.debugger->stop().stopped);
  BMTS_EXPECT_EQ(session.debugger->stop().location.line, 2u);
  BMTS_EXPECT_EQ(session.debugger->stop().depth, 2u);

  const std::vector<DebugFrameInfo> frames = session.debugger->stackTrace();
  BMTS_ASSERT_TRUE(frames.size() == 2);
  BMTS_EXPECT_EQ(encodeUtf8(frames.front().name), std::string("add"));
  const std::vector<DebugVariable> locals = session.debugger->locals(frames.front().index);
  bool sawA = false;
  for (const DebugVariable& variable : locals) {
    if (variable.name == u"a") {
      sawA = true;
      BMTS_EXPECT_EQ(variable.value, std::string("1"));
    }
  }
  BMTS_EXPECT_TRUE(sawA);

  session.debugger->resumeStep(StepMode::Over);
  BMTS_EXPECT_TRUE(session.vm->resume().status == RunStatus::Paused);
  BMTS_EXPECT_EQ(session.debugger->stop().location.line, 3u);
  BMTS_EXPECT_EQ(session.debugger->stop().depth, 2u);

  session.debugger->resumeStep(StepMode::Out);
  BMTS_EXPECT_TRUE(session.vm->resume().status == RunStatus::Paused);
  BMTS_EXPECT_EQ(session.debugger->stop().location.line, 6u);
  BMTS_EXPECT_EQ(session.debugger->stop().depth, 1u);

  session.debugger->resumeStep(StepMode::Over);
  BMTS_EXPECT_TRUE(session.vm->resume().status == RunStatus::Paused);
  BMTS_EXPECT_EQ(session.debugger->stop().location.line, 7u);

  session.debugger->resumeContinue();
  BMTS_EXPECT_TRUE(session.vm->resume().status == RunStatus::Completed);
}

BMTS_TEST(Debugger, debugger_statement_pauses_without_breakpoints) {
  DebugSession session(u"let a = 1;\ndebugger;\nlet b = a + 1;\n");
  BMTS_ASSERT_TRUE(session.ready());
  BMTS_EXPECT_TRUE(session.run().status == RunStatus::Paused);
  BMTS_EXPECT_EQ(session.debugger->stop().reason, std::string("debugger"));
  BMTS_EXPECT_EQ(session.debugger->stop().location.line, 2u);
  session.debugger->resumeContinue();
  BMTS_EXPECT_TRUE(session.vm->resume().status == RunStatus::Completed);
}

BMTS_TEST(Debugger, exception_breakpoint_pauses_before_unwind) {
  DebugSession session(u"let a = 1;\nthrow 42;\n");
  BMTS_ASSERT_TRUE(session.ready());
  session.debugger->setExceptionBreakpoints(true);
  BMTS_EXPECT_TRUE(session.run().status == RunStatus::Paused);
  BMTS_EXPECT_EQ(session.debugger->stop().reason, std::string("exception"));
  BMTS_EXPECT_EQ(session.debugger->stop().location.line, 2u);
  session.debugger->resumeContinue();
  const RunResult failed = session.vm->resume();
  BMTS_EXPECT_TRUE(failed.status == RunStatus::Failed);
  BMTS_EXPECT_TRUE(failed.error.find("42") != std::string::npos);
}

BMTS_TEST(Debugger, object_handles_expand_and_breakpoints_verify_lines) {
  DebugSession session(
      u"let items = [10, 20];\nlet info = { tag: \"x\", n: 1 };\nlet done = items.length;\n");
  BMTS_ASSERT_TRUE(session.ready());

  const std::vector<BreakpointStatus> statuses =
      session.debugger->setBreakpoints("<debug-test>", {3, 99});
  BMTS_ASSERT_TRUE(statuses.size() == 2);
  BMTS_EXPECT_TRUE(statuses[0].verified);
  BMTS_EXPECT_TRUE(!statuses[1].verified);
  BMTS_EXPECT_TRUE(statuses[1].message.find("no executable code") != std::string::npos);

  BMTS_EXPECT_TRUE(session.run().status == RunStatus::Paused);
  const std::vector<DebugFrameInfo> frames = session.debugger->stackTrace();
  BMTS_ASSERT_TRUE(!frames.empty());
  const std::vector<DebugVariable> locals = session.debugger->locals(frames.front().index);

  std::uint64_t itemsHandle = 0;
  std::uint64_t infoHandle = 0;
  for (const DebugVariable& variable : locals) {
    if (variable.name == u"items") {
      itemsHandle = variable.handle;
      BMTS_EXPECT_EQ(variable.value, std::string("[10, 20]"));
    }
    if (variable.name == u"info") {
      infoHandle = variable.handle;
    }
  }
  BMTS_ASSERT_TRUE(itemsHandle != 0);
  BMTS_ASSERT_TRUE(infoHandle != 0);

  const std::vector<DebugVariable> elements = session.debugger->properties(itemsHandle);
  BMTS_EXPECT_TRUE(elements.size() >= 3);
  for (const DebugVariable& variable : elements) {
    if (variable.name == u"length") {
      BMTS_EXPECT_EQ(variable.value, std::string("2"));
    }
    if (variable.name == u"1") {
      BMTS_EXPECT_EQ(variable.value, std::string("20"));
    }
  }

  session.debugger->resumeContinue();
  BMTS_EXPECT_TRUE(session.vm->resume().status == RunStatus::Completed);
}

}  // namespace
