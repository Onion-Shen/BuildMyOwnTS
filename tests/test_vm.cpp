#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bytecode/closure.h"
#include "bytecode/compiler.h"
#include "common/source.h"
#include "harness.h"
#include "platform/static_modules.h"
#include "runtime/conversions.h"
#include "runtime/utf16.h"
#include "syntax/parser.h"
#include "vm/vm.h"

namespace {

using namespace bmts;

struct EvalOutcome {
  bool ok = false;
  std::string text;
  std::string error;
  std::vector<std::string> diagnostics;
};

EvalOutcome eval(std::u16string_view expression) {
  EvalOutcome outcome;
  GcHeap heap;
  const SourceFile source("<eval>", std::u16string(expression));
  ExpressionParseResult parsed = parseSingleExpression(source);
  if (!parsed.diagnostics.empty()) {
    for (const Diagnostic& diagnostic : parsed.diagnostics) {
      outcome.diagnostics.push_back(diagnostic.message);
    }
    return outcome;
  }
  CompileResult compiled = compileExpression(*parsed.expression, source, heap);
  if (!compiled.diagnostics.empty()) {
    for (const Diagnostic& diagnostic : compiled.diagnostics) {
      outcome.diagnostics.push_back(diagnostic.message);
    }
    return outcome;
  }
  Vm vm(heap);
  (void)registerStaticModules(vm);
  const RunResult result = vm.run(*compiled.module);
  outcome.ok = result.status == RunStatus::Completed;
  outcome.text = encodeUtf8(toString(result.value));
  outcome.error = result.error;
  return outcome;
}

bool hasRuntimeError(const EvalOutcome& outcome, std::string_view needle) {
  return !outcome.ok && outcome.error.find(needle) != std::string::npos;
}

bool hasDiagnostic(const EvalOutcome& outcome, std::string_view needle) {
  for (const std::string& message : outcome.diagnostics) {
    if (message.find(needle) != std::string::npos) {
      return true;
    }
  }
  return false;
}

// 语句程序的观察方式：在 main 的最后一个 RETURN 前暂停，读取局部槽位。
// 这样不必给运行时加“打印”内置函数，也能直接断言控制流的结果。
struct ProgramOutcome {
  bool ok = false;
  std::string text;
  std::vector<std::pair<std::string, std::string>> locals;
  std::vector<std::string> diagnostics;
  std::string error;
};

std::string localOf(const ProgramOutcome& outcome, std::string_view name) {
  for (const auto& entry : outcome.locals) {
    if (std::string_view(entry.first) == name) {
      return entry.second;
    }
  }
  return "<missing>";
}

bool hasProgramError(const ProgramOutcome& outcome, std::string_view needle) {
  return !outcome.ok && outcome.error.find(needle) != std::string::npos;
}

bool hasProgramDiagnostic(const ProgramOutcome& outcome, std::string_view needle) {
  for (const std::string& message : outcome.diagnostics) {
    if (message.find(needle) != std::string::npos) {
      return true;
    }
  }
  return false;
}

class FinalInstructionHook final : public DebugHook {
 public:
  explicit FinalInstructionHook(std::uint32_t target) : target_(target) {}

  bool onInstruction(const Vm& vm, std::uint32_t pc) override {
    return enabled_ && pc == target_ && vm.frameCount() == 1;
  }

  void disable() { enabled_ = false; }

 private:
  std::uint32_t target_;
  bool enabled_ = true;
};

ProgramOutcome runProgramWith(std::u16string_view text, std::string_view resultName,
                              bool stressGc, std::size_t* collections) {
  ProgramOutcome outcome;
  GcHeap heap;
  const SourceFile source("<program>", std::u16string(text));
  ParseResult parsed = parse(source);
  if (!parsed.diagnostics.empty() || parsed.program == nullptr) {
    for (const Diagnostic& diagnostic : parsed.diagnostics) {
      outcome.diagnostics.push_back(diagnostic.message);
    }
    return outcome;
  }
  CompileResult compiled = compileProgram(*parsed.program, source, heap);
  if (!compiled.diagnostics.empty()) {
    for (const Diagnostic& diagnostic : compiled.diagnostics) {
      outcome.diagnostics.push_back(diagnostic.message);
    }
    return outcome;
  }

  const FunctionProto& function = compiled.module->functions[compiled.module->mainFunction];
  if (function.code.empty()) {
    return outcome;
  }
  Vm vm(heap);
  (void)registerStaticModules(vm);
  if (stressGc) {
    vm.heap().setStressCollect(true);
  }
  FinalInstructionHook hook(static_cast<std::uint32_t>(function.code.size() - 1));
  vm.setDebugHook(&hook);
  const RunResult paused = vm.run(*compiled.module);
  outcome.ok = paused.status == RunStatus::Paused;
  outcome.error = paused.error;
  hook.disable();
  if (paused.status != RunStatus::Paused) {
    return outcome;
  }

  const Frame& frame = vm.frameAt(0);
  for (std::size_t index = 0; index < frame.function->slotNames.size(); ++index) {
    const std::u16string& name = frame.function->slotNames[index];
    if (name.empty()) {
      continue;
    }
    const std::size_t stackIndex = frame.stackBase + index;
    if (stackIndex >= vm.stack().size()) {
      continue;
    }
    const Value& raw = vm.stack()[stackIndex];
    // 被捕获的槽位存的是 cell，测试里需要读取变量值而不是 cell 对象。
    Value value = raw;
    if (index < frame.function->capturedSlots.size() &&
        frame.function->capturedSlots[index] && raw.isObject()) {
      const auto* cell = dynamic_cast<const GcCell*>(raw.asObject());
      if (cell != nullptr) {
        value = cell->value;
      }
    }
    outcome.locals.emplace_back(encodeUtf8(name), encodeUtf8(toString(value)));
  }
  for (const auto& entry : outcome.locals) {
    if (std::string_view(entry.first) == resultName) {
      outcome.text = entry.second;
    }
  }

  vm.setDebugHook(nullptr);
  const RunResult completed = vm.resume();
  outcome.ok = outcome.ok && completed.status == RunStatus::Completed;
  if (!completed.error.empty()) {
    outcome.error = completed.error;
  }
  if (collections != nullptr) {
    *collections = vm.heap().collectionCount();
  }
  return outcome;
}

ProgramOutcome runProgram(std::u16string_view text, std::string_view resultName) {
  return runProgramWith(text, resultName, false, nullptr);
}

// 压力模式：每个指令安全点都回收，结果必须与普通执行完全一致。
ProgramOutcome runProgramStressed(std::u16string_view text, std::string_view resultName,
                                  std::size_t& collections) {
  return runProgramWith(text, resultName, true, &collections);
}

class PcRecorder final : public DebugHook {
 public:
  bool onInstruction(const Vm& /*vm*/, std::uint32_t pc) override {
    pcs.push_back(pc);
    return stopAt.has_value() && *stopAt == pc;
  }

  std::vector<std::uint32_t> pcs;
  std::optional<std::uint32_t> stopAt;
};

}  // namespace

BMTS_TEST(Vm, arithmetic_and_precedence) {
  BMTS_EXPECT_EQ(eval(u"1 + 2 * 3").text, "7");
  BMTS_EXPECT_EQ(eval(u"(1 + 2) * 3").text, "9");
  BMTS_EXPECT_EQ(eval(u"2 ** 3 ** 2").text, "512");
  BMTS_EXPECT_EQ(eval(u"2 ** -1").text, "0.5");
  BMTS_EXPECT_EQ(eval(u"5 % 2").text, "1");
  BMTS_EXPECT_EQ(eval(u"-5 % 2").text, "-1");
  BMTS_EXPECT_EQ(eval(u"0.1 + 0.2").text, "0.30000000000000004");
}

BMTS_TEST(Vm, division_edge_cases) {
  BMTS_EXPECT_EQ(eval(u"1 / 0").text, "Infinity");
  BMTS_EXPECT_EQ(eval(u"-1 / 0").text, "-Infinity");
  BMTS_EXPECT_EQ(eval(u"0 / 0").text, "NaN");
  BMTS_EXPECT_EQ(eval(u"-0").text, "0");
}

BMTS_TEST(Vm, number_formatting) {
  BMTS_EXPECT_EQ(eval(u"1e21").text, "1e+21");
  BMTS_EXPECT_EQ(eval(u"1e-7").text, "1e-7");
  BMTS_EXPECT_EQ(eval(u"0.000001").text, "0.000001");
  BMTS_EXPECT_EQ(eval(u"1e20").text, "100000000000000000000");
}

BMTS_TEST(Vm, string_concatenation) {
  BMTS_EXPECT_EQ(eval(u"\"a\" + \"b\"").text, "ab");
  BMTS_EXPECT_EQ(eval(u"\"x\" + 1").text, "x1");
  BMTS_EXPECT_EQ(eval(u"1 + \"2\"").text, "12");
  BMTS_EXPECT_EQ(eval(u"true + 1").text, "2");
  BMTS_EXPECT_EQ(eval(u"null + 1").text, "1");
}

BMTS_TEST(Vm, template_literals) {
  BMTS_EXPECT_EQ(eval(u"`hi ${1 + 1}!`").text, "hi 2!");
  BMTS_EXPECT_EQ(eval(u"`${1}${2}`").text, "12");
  BMTS_EXPECT_EQ(eval(u"``").text, "");
}

BMTS_TEST(Vm, comparisons) {
  BMTS_EXPECT_EQ(eval(u"\"apple\" < \"banana\"").text, "true");
  BMTS_EXPECT_EQ(eval(u"\"10\" < \"9\"").text, "true");
  BMTS_EXPECT_EQ(eval(u"10 < \"9\"").text, "false");
  BMTS_EXPECT_EQ(eval(u"null >= 0").text, "true");
  BMTS_EXPECT_EQ(eval(u"(0 / 0) < 1").text, "false");
  BMTS_EXPECT_EQ(eval(u"3 <= 3").text, "true");
}

BMTS_TEST(Vm, equality) {
  BMTS_EXPECT_EQ(eval(u"null == null").text, "true");
  BMTS_EXPECT_EQ(eval(u"null == 0").text, "false");
  BMTS_EXPECT_EQ(eval(u"0 == \"0\"").text, "true");
  BMTS_EXPECT_EQ(eval(u"0 === \"0\"").text, "false");
  BMTS_EXPECT_EQ(eval(u"(0 / 0) === (0 / 0)").text, "false");
  BMTS_EXPECT_EQ(eval(u"(0 / 0) != (0 / 0)").text, "true");
}

BMTS_TEST(Vm, logical_and_conditional) {
  BMTS_EXPECT_EQ(eval(u"0 || \"x\"").text, "x");
  BMTS_EXPECT_EQ(eval(u"\"\" && 5").text, "");
  BMTS_EXPECT_EQ(eval(u"1 ? \"y\" : \"n\"").text, "y");
  BMTS_EXPECT_EQ(eval(u"0 ? \"y\" : \"n\"").text, "n");
  BMTS_EXPECT_EQ(eval(u"(1, 2, 3)").text, "3");
}

BMTS_TEST(Vm, unary_and_typeof) {
  BMTS_EXPECT_EQ(eval(u"+true").text, "1");
  BMTS_EXPECT_EQ(eval(u"+\"3.5\"").text, "3.5");
  BMTS_EXPECT_EQ(eval(u"-\"2\"").text, "-2");
  BMTS_EXPECT_EQ(eval(u"!0").text, "true");
  BMTS_EXPECT_EQ(eval(u"void 1").text, "undefined");
  BMTS_EXPECT_EQ(eval(u"typeof 1").text, "number");
  BMTS_EXPECT_EQ(eval(u"typeof null").text, "object");
  BMTS_EXPECT_EQ(eval(u"typeof \"s\"").text, "string");
  BMTS_EXPECT_EQ(eval(u"typeof true").text, "boolean");
}

BMTS_TEST(Vm, bitwise_operations) {
  BMTS_EXPECT_EQ(eval(u"~0").text, "-1");
  BMTS_EXPECT_EQ(eval(u"5 & 3").text, "1");
  BMTS_EXPECT_EQ(eval(u"5 | 2").text, "7");
  BMTS_EXPECT_EQ(eval(u"5 ^ 1").text, "4");
  BMTS_EXPECT_EQ(eval(u"1 << 4").text, "16");
  BMTS_EXPECT_EQ(eval(u"-8 >> 1").text, "-4");
  BMTS_EXPECT_EQ(eval(u"-1 >>> 0").text, "4294967295");
}

BMTS_TEST(Vm, reports_unsupported_code) {
  // 未声明名字在 M7 变成运行时 ReferenceError。
  BMTS_EXPECT_TRUE(hasRuntimeError(eval(u"x"), "is not defined"));
  BMTS_EXPECT_TRUE(hasRuntimeError(eval(u"f()"), "is not defined"));
  BMTS_EXPECT_TRUE(hasRuntimeError(eval(u"new Foo()"), "is not defined"));
  // 非严格模式：给未声明名字赋值会创建全局属性，而不是报错。
  BMTS_EXPECT_EQ(eval(u"a = 1").text, "1");
  BMTS_EXPECT_EQ(eval(u"((a, b) => a + b)(...[1, 41])").text, "42");
  BMTS_EXPECT_EQ(
      eval(u"(() => { function A(x) { this.x = x; } class B extends A {} return new B(7).x; })()")
          .text,
      "7");
  BMTS_EXPECT_TRUE(hasDiagnostic(eval(u"1 +"), "expected expression"));
}

BMTS_TEST(Vm, variables_and_initialization) {
  const ProgramOutcome outcome =
      runProgram(u"var a = 1;\nlet b = 2;\nconst c = 3;\nlet result = a + b * c;", "result");
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "7");

  const ProgramOutcome uninitialized = runProgram(u"let x;\nlet result = x;", "result");
  BMTS_ASSERT_TRUE(uninitialized.ok);
  BMTS_EXPECT_EQ(uninitialized.text, "undefined");
}

BMTS_TEST(Vm, var_hoisting_and_block_scope) {
  const ProgramOutcome hoisted =
      runProgram(u"var result = typeof hoisted;\nvar hoisted = 5;", "result");
  BMTS_ASSERT_TRUE(hoisted.ok);
  BMTS_EXPECT_EQ(hoisted.text, "undefined");

  const ProgramOutcome shadowed =
      runProgram(u"let x = 1;\n{ let x = 2; x = x + 1; }\nlet result = x;", "result");
  BMTS_ASSERT_TRUE(shadowed.ok);
  BMTS_EXPECT_EQ(shadowed.text, "1");

  const ProgramOutcome fromBlock =
      runProgram(u"if (true) { var v = 5; }\nlet result = v;", "result");
  BMTS_ASSERT_TRUE(fromBlock.ok);
  BMTS_EXPECT_EQ(fromBlock.text, "5");
}

BMTS_TEST(Vm, assignment_and_update) {
  const ProgramOutcome postfix =
      runProgram(u"let x = 1;\nx += 4;\nx *= 2;\nlet result = (x++, x++);", "result");
  BMTS_ASSERT_TRUE(postfix.ok);
  BMTS_EXPECT_EQ(postfix.text, "11");
  BMTS_EXPECT_EQ(localOf(postfix, "x"), "12");

  const ProgramOutcome prefix =
      runProgram(u"let x = 5;\nlet result = ++x + x++;", "result");
  BMTS_ASSERT_TRUE(prefix.ok);
  BMTS_EXPECT_EQ(prefix.text, "12");
  BMTS_EXPECT_EQ(localOf(prefix, "x"), "7");

  const ProgramOutcome numeric =
      runProgram(u"let x = \"1\";\nlet result = x++ + 1;", "result");
  BMTS_ASSERT_TRUE(numeric.ok);
  BMTS_EXPECT_EQ(numeric.text, "2");
  BMTS_EXPECT_EQ(localOf(numeric, "x"), "2");
}

BMTS_TEST(Vm, conditionals_and_loops) {
  const ProgramOutcome branch =
      runProgram(u"let result = 0;\nif (2 > 1) { result = 1; } else { result = 2; }",
                 "result");
  BMTS_ASSERT_TRUE(branch.ok);
  BMTS_EXPECT_EQ(branch.text, "1");

  const ProgramOutcome loop =
      runProgram(u"let i = 0;\nlet total = 0;\nwhile (i < 5) { total += i; i++; }\nlet result = total;",
                 "result");
  BMTS_ASSERT_TRUE(loop.ok);
  BMTS_EXPECT_EQ(loop.text, "10");

  const ProgramOutcome doWhile =
      runProgram(u"let n = 0;\ndo { n++; } while (n < 0);\nlet result = n;", "result");
  BMTS_ASSERT_TRUE(doWhile.ok);
  BMTS_EXPECT_EQ(doWhile.text, "1");
}

BMTS_TEST(Vm, for_break_and_continue) {
  const ProgramOutcome outcome = runProgram(
      u"let total = 0;\n"
      u"for (let i = 1; i <= 10; i++) {\n"
      u"  if (i === 3) { continue; }\n"
      u"  if (i === 6) { break; }\n"
      u"  total += i;\n"
      u"}\n"
      u"let result = total;",
      "result");
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "12");
}

BMTS_TEST(Vm, labeled_break_and_continue) {
  const ProgramOutcome nested = runProgram(
      u"let result = 0;\n"
      u"outer: for (let i = 0; i < 3; i++) {\n"
      u"  for (let j = 0; j < 3; j++) {\n"
      u"    if (j === 1) { continue outer; }\n"
      u"    if (i === 2) { break outer; }\n"
      u"    result += 1;\n"
      u"  }\n"
      u"}\n",
      "result");
  BMTS_ASSERT_TRUE(nested.ok);
  BMTS_EXPECT_EQ(nested.text, "2");

  const ProgramOutcome block =
      runProgram(u"let result = 0;\nouter: { result = 1; break outer; result = 2; }",
                 "result");
  BMTS_ASSERT_TRUE(block.ok);
  BMTS_EXPECT_EQ(block.text, "1");
}

BMTS_TEST(Vm, switch_statement) {
  const ProgramOutcome match = runProgram(
      u"let result = 0;\n"
      u"let x = 2;\n"
      u"switch (x) {\n"
      u"  case 1: result = 10; break;\n"
      u"  case 2: result = 20; break;\n"
      u"  default: result = 30;\n"
      u"}\n",
      "result");
  BMTS_ASSERT_TRUE(match.ok);
  BMTS_EXPECT_EQ(match.text, "20");

  const ProgramOutcome fallthrough = runProgram(
      u"let result = 0;\n"
      u"switch (1) { case 1: result += 1; case 2: result += 2; break; default: result += 100; }",
      "result");
  BMTS_ASSERT_TRUE(fallthrough.ok);
  BMTS_EXPECT_EQ(fallthrough.text, "3");

  const ProgramOutcome defaultFallsThrough = runProgram(
      u"let result = 0;\n"
      u"switch (9) { case 1: result = 1; break; default: result = 50; case 2: result += 7; }",
      "result");
  BMTS_ASSERT_TRUE(defaultFallsThrough.ok);
  BMTS_EXPECT_EQ(defaultFallsThrough.text, "57");

  const ProgramOutcome strict = runProgram(
      u"let result = 0;\n"
      u"switch (\"2\") { case 2: result = 1; break; default: result = 2; }",
      "result");
  BMTS_ASSERT_TRUE(strict.ok);
  BMTS_EXPECT_EQ(strict.text, "2");

  const ProgramOutcome noDefault = runProgram(
      u"let result = 0;\nswitch (3) { case 1: result = 1; break; }", "result");
  BMTS_ASSERT_TRUE(noDefault.ok);
  BMTS_EXPECT_EQ(noDefault.text, "0");

  const ProgramOutcome breakOnlySwitch = runProgram(
      u"let result = 0;\n"
      u"for (let i = 0; i < 2; i++) {\n"
      u"  switch (i) { case 0: break; default: result += 10; }\n"
      u"  result += 1;\n"
      u"}\n",
      "result");
  BMTS_ASSERT_TRUE(breakOnlySwitch.ok);
  BMTS_EXPECT_EQ(breakOnlySwitch.text, "12");
}

BMTS_TEST(Vm, program_scope_diagnostics) {
  BMTS_EXPECT_TRUE(hasProgramError(runProgram(u"x;", "x"), "is not defined"));
  BMTS_EXPECT_TRUE(hasProgramError(runProgram(u"let result = x;\nlet x = 1;", "result"),
                                   "before initialization"));
  BMTS_EXPECT_TRUE(
      hasProgramDiagnostic(runProgram(u"const x = 1;\nx = 2;", "x"), "because it is a constant"));
  BMTS_EXPECT_TRUE(
      hasProgramDiagnostic(runProgram(u"let x;\nlet x;", "x"), "already been declared"));
  BMTS_EXPECT_TRUE(
      hasProgramDiagnostic(runProgram(u"let x;\nvar x;", "x"), "already been declared"));
  BMTS_EXPECT_TRUE(
      hasProgramDiagnostic(runProgram(u"break;", ""), "'break' is not allowed here"));
  BMTS_EXPECT_TRUE(
      hasProgramDiagnostic(runProgram(u"continue;", ""), "'continue' is not allowed here"));
  BMTS_EXPECT_TRUE(hasProgramDiagnostic(runProgram(u"label: { continue label; }", ""),
                                        "does not denote a loop"));
  BMTS_EXPECT_TRUE(
      hasProgramDiagnostic(runProgram(u"break missing;", ""), "undefined label"));
  BMTS_EXPECT_TRUE(hasProgramDiagnostic(runProgram(u"return 1;", ""), "inside functions"));
  BMTS_EXPECT_TRUE(hasProgramDiagnostic(runProgram(u"if (true) let x = 1;", "x"),
                                        "lexical declaration is not allowed here"));
  BMTS_EXPECT_TRUE(hasProgramError(runProgram(u"for (x in y) {}", ""),
                                   "is not defined"));
  BMTS_EXPECT_TRUE(hasProgramDiagnostic(runProgram(u"function f(a) { let a; }", ""),
                                        "already been declared"));
  const ProgramOutcome defaults =
      runProgram(u"function f(a = 1) { return a + 1; }\nlet result = f();", "result");
  BMTS_EXPECT_EQ(defaults.text, "2");
  BMTS_EXPECT_TRUE(hasProgramDiagnostic(runProgram(u"({ get x() { return 1; } });", ""),
                                        "getters and setters"));
  BMTS_EXPECT_TRUE(hasProgramError(runProgram(u"throw 1;", ""), "Uncaught 1"));
  BMTS_EXPECT_TRUE(hasProgramDiagnostic(runProgram(u"class A { static prototype() {} }", ""),
                                        "static property named 'prototype'"));
  BMTS_EXPECT_TRUE(hasProgramDiagnostic(
      runProgram(u"class A { constructor() {} constructor() {} }", ""),
      "only have one constructor"));
  BMTS_EXPECT_TRUE(hasProgramDiagnostic(runProgram(u"if (true) function f() {}", ""),
                                        "declarations are not allowed here"));

  const ProgramOutcome typeofMissing =
      runProgram(u"let result = typeof missing;", "result");
  BMTS_ASSERT_TRUE(typeofMissing.ok);
  BMTS_EXPECT_EQ(typeofMissing.text, "undefined");
}

BMTS_TEST(Vm, function_calls_and_parameters) {
  const ProgramOutcome sum = runProgram(
      u"function add(a, b) { return a + b; }\n"
      u"let result = add(2, 3) * 10;",
      "result");
  BMTS_ASSERT_TRUE(sum.ok);
  BMTS_EXPECT_EQ(sum.text, "50");

  const ProgramOutcome missing = runProgram(
      u"function missing(a) { return typeof a; }\n"
      u"let result = missing();",
      "result");
  BMTS_ASSERT_TRUE(missing.ok);
  BMTS_EXPECT_EQ(missing.text, "undefined");

  const ProgramOutcome extra = runProgram(
      u"function first(a) { return a; }\n"
      u"let result = first(7, 8);",
      "result");
  BMTS_ASSERT_TRUE(extra.ok);
  BMTS_EXPECT_EQ(extra.text, "7");

  const ProgramOutcome expression = runProgram(
      u"let add = function (a, b) { return a + b; };\n"
      u"let result = add(1, 2);",
      "result");
  BMTS_ASSERT_TRUE(expression.ok);
  BMTS_EXPECT_EQ(expression.text, "3");

  const ProgramOutcome functionType = runProgram(
      u"function f() {}\n"
      u"let result = typeof f;",
      "result");
  BMTS_ASSERT_TRUE(functionType.ok);
  BMTS_EXPECT_EQ(functionType.text, "function");
}

BMTS_TEST(Vm, function_declarations_hoist_and_recurse) {
  const ProgramOutcome hoisted =
      runProgram(u"let result = f();\nfunction f() { return 3; }", "result");
  BMTS_ASSERT_TRUE(hoisted.ok);
  BMTS_EXPECT_EQ(hoisted.text, "3");

  const ProgramOutcome factorial = runProgram(
      u"let result = fact(5);\n"
      u"function fact(n) { if (n <= 1) { return 1; } return n * fact(n - 1); }",
      "result");
  BMTS_ASSERT_TRUE(factorial.ok);
  BMTS_EXPECT_EQ(factorial.text, "120");

  const ProgramOutcome mutual = runProgram(
      u"let result = isEven(10);\n"
      u"function isEven(n) { return n === 0 ? true : isOdd(n - 1); }\n"
      u"function isOdd(n) { return n === 0 ? false : isEven(n - 1); }",
      "result");
  BMTS_ASSERT_TRUE(mutual.ok);
  BMTS_EXPECT_EQ(mutual.text, "true");
}

BMTS_TEST(Vm, closures_capture_cells) {
  const ProgramOutcome counter = runProgram(
      u"function makeCounter() {\n"
      u"  let count = 0;\n"
      u"  return function () { count += 1; return count; };\n"
      u"}\n"
      u"let counter = makeCounter();\n"
      u"counter();\n"
      u"counter();\n"
      u"let result = counter();",
      "result");
  BMTS_ASSERT_TRUE(counter.ok);
  BMTS_EXPECT_EQ(counter.text, "3");

  const ProgramOutcome shared = runProgram(
      u"function run() {\n"
      u"  let value = 0;\n"
      u"  let get = () => value;\n"
      u"  let set = (v) => { value = v; };\n"
      u"  set(5);\n"
      u"  return get();\n"
      u"}\n"
      u"let result = run();",
      "result");
  BMTS_ASSERT_TRUE(shared.ok);
  BMTS_EXPECT_EQ(shared.text, "5");

  const ProgramOutcome parameter = runProgram(
      u"function make(a) { return () => a; }\n"
      u"let result = make(9)();",
      "result");
  BMTS_ASSERT_TRUE(parameter.ok);
  BMTS_EXPECT_EQ(parameter.text, "9");

  const ProgramOutcome block = runProgram(
      u"let f;\n"
      u"{ let x = 5; f = () => x; }\n"
      u"let result = f();",
      "result");
  BMTS_ASSERT_TRUE(block.ok);
  BMTS_EXPECT_EQ(block.text, "5");

  const ProgramOutcome named = runProgram(
      u"let result = (function fact(n) {\n"
      u"  if (n <= 1) { return 1; }\n"
      u"  return n * fact(n - 1);\n"
      u"})(5);",
      "result");
  BMTS_ASSERT_TRUE(named.ok);
  BMTS_EXPECT_EQ(named.text, "120");

  const ProgramOutcome siblings = runProgram(
      u"let value = 3;\n"
      u"function first() { return value; }\n"
      u"function second() { return value + 1; }\n"
      u"let result = first() * 10 + second();",
      "result");
  BMTS_ASSERT_TRUE(siblings.ok);
  BMTS_EXPECT_EQ(siblings.text, "34");
}

BMTS_TEST(Vm, this_is_lexical_in_arrows) {
  const ProgramOutcome top = runProgram(u"let result = typeof this;", "result");
  BMTS_ASSERT_TRUE(top.ok);
  BMTS_EXPECT_EQ(top.text, "undefined");

  const ProgramOutcome plain = runProgram(
      u"let result = typeof (function () { return this; })();", "result");
  BMTS_ASSERT_TRUE(plain.ok);
  BMTS_EXPECT_EQ(plain.text, "undefined");

  const ProgramOutcome arrow = runProgram(
      u"function outer() { return (() => this)(); }\n"
      u"let result = typeof outer();",
      "result");
  BMTS_ASSERT_TRUE(arrow.ok);
  BMTS_EXPECT_EQ(arrow.text, "undefined");

  const ProgramOutcome nested = runProgram(
      u"function outer() { return (() => () => this)()(); }\n"
      u"let result = typeof outer();",
      "result");
  BMTS_ASSERT_TRUE(nested.ok);
  BMTS_EXPECT_EQ(nested.text, "undefined");

  const ProgramOutcome returned = runProgram(
      u"function make() { return () => this; }\n"
      u"let result = typeof make()();",
      "result");
  BMTS_ASSERT_TRUE(returned.ok);
  BMTS_EXPECT_EQ(returned.text, "undefined");
}

BMTS_TEST(Vm, function_block_scope) {
  const ProgramOutcome scoped = runProgram(
      u"let result = typeof inner;\n"
      u"{ function inner() { return 1; } }",
      "result");
  BMTS_ASSERT_TRUE(scoped.ok);
  BMTS_EXPECT_EQ(scoped.text, "undefined");

  const ProgramOutcome hoisted = runProgram(
      u"let result;\n"
      u"{ result = later(); function later() { return 4; } }",
      "result");
  BMTS_ASSERT_TRUE(hoisted.ok);
  BMTS_EXPECT_EQ(hoisted.text, "4");
}

BMTS_TEST(Vm, runtime_call_errors) {
  const ProgramOutcome notFunction = runProgram(
      u"function call(value) { return value(); }\n"
      u"call(1);",
      "");
  BMTS_EXPECT_FALSE(notFunction.ok);
  BMTS_EXPECT_TRUE(notFunction.error.find("not a function") != std::string::npos);

  const ProgramOutcome overflow = runProgram(
      u"function recurse() { return recurse(); }\n"
      u"recurse();",
      "");
  BMTS_EXPECT_FALSE(overflow.ok);
  BMTS_EXPECT_TRUE(overflow.error.find("maximum call stack") != std::string::npos);

  const ProgramOutcome arrowNew = runProgram(
      u"let Arrow = () => {};\n"
      u"new Arrow();",
      "");
  BMTS_EXPECT_FALSE(arrowNew.ok);
  BMTS_EXPECT_TRUE(arrowNew.error.find("not a constructor") != std::string::npos);

  const ProgramOutcome classCall = runProgram(
      u"class Example {}\n"
      u"Example();",
      "");
  BMTS_EXPECT_FALSE(classCall.ok);
  BMTS_EXPECT_TRUE(classCall.error.find("without 'new'") != std::string::npos);

  const ProgramOutcome hugeLength = runProgram(
      u"let values = [];\n"
      u"values.length = 4294967295;",
      "");
  BMTS_EXPECT_FALSE(hugeLength.ok);
  BMTS_EXPECT_TRUE(hugeLength.error.find("invalid array length") != std::string::npos);

  const ProgramOutcome hugeIndex = runProgram(
      u"let values = [];\n"
      u"values[20000000] = 1;",
      "");
  BMTS_EXPECT_FALSE(hugeIndex.ok);
  BMTS_EXPECT_TRUE(hugeIndex.error.find("invalid array length") != std::string::npos);
}

class CollectAndStopHook final : public DebugHook {
 public:
  CollectAndStopHook(GcHeap& heap, std::uint32_t callPc, std::uint32_t finalPc)
      : heap_(heap), callPc_(callPc), finalPc_(finalPc) {}

  bool onInstruction(const Vm& vm, std::uint32_t pc) override {
    if (vm.frameCount() == 1 && pc == callPc_ && !collected_) {
      collected_ = true;
      heap_.collect();
    }
    return vm.frameCount() == 1 && pc == finalPc_;
  }

 private:
  GcHeap& heap_;
  std::uint32_t callPc_;
  std::uint32_t finalPc_;
  bool collected_ = false;
};

BMTS_TEST(Vm, closure_survives_collection) {
  GcHeap heap;
  const SourceFile source(
      "<test>",
      u"function make() { let x = 1; return () => x; }\n"
      u"let f = make();\n"
      u"let result = f();");
  ParseResult parsed = parse(source);
  BMTS_ASSERT_TRUE(parsed.diagnostics.empty());
  BMTS_ASSERT_TRUE(parsed.program != nullptr);
  CompileResult compiled = compileProgram(*parsed.program, source, heap);
  BMTS_ASSERT_TRUE(compiled.diagnostics.empty());

  const FunctionProto& main = compiled.module->functions[compiled.module->mainFunction];
  std::optional<std::uint32_t> callPc;
  for (std::size_t index = 0; index < main.code.size(); ++index) {
    if (main.code[index].op == OpCode::Call) {
      callPc = static_cast<std::uint32_t>(index);
    }
  }
  BMTS_ASSERT_TRUE(callPc.has_value());

  Vm vm(heap);
  (void)registerStaticModules(vm);
  CollectAndStopHook hook(heap, *callPc,
                          static_cast<std::uint32_t>(main.code.size() - 1));
  vm.setDebugHook(&hook);
  const RunResult paused = vm.run(*compiled.module);
  BMTS_EXPECT_EQ(paused.status, RunStatus::Paused);

  const Frame& frame = vm.frameAt(0);
  std::string resultText = "<missing>";
  for (std::size_t index = 0; index < frame.function->slotNames.size(); ++index) {
    if (frame.function->slotNames[index] == u"result") {
      resultText = encodeUtf8(toString(vm.stack()[frame.stackBase + index]));
    }
  }
  BMTS_EXPECT_EQ(resultText, "1");

  vm.setDebugHook(nullptr);
  const RunResult completed = vm.resume();
  BMTS_EXPECT_EQ(completed.status, RunStatus::Completed);
}

BMTS_TEST(Vm, debug_hook_observes_each_instruction) {
  GcHeap heap;
  const SourceFile source("<test>", u"1 + 2");
  ExpressionParseResult parsed = parseSingleExpression(source);
  BMTS_ASSERT_TRUE(parsed.diagnostics.empty());
  CompileResult compiled = compileExpression(*parsed.expression, source, heap);
  BMTS_ASSERT_TRUE(compiled.diagnostics.empty());

  Vm vm(heap);
  (void)registerStaticModules(vm);
  PcRecorder recorder;
  vm.setDebugHook(&recorder);
  const RunResult result = vm.run(*compiled.module);
  BMTS_EXPECT_EQ(result.status, RunStatus::Completed);
  BMTS_EXPECT_EQ(result.value.asNumber(), 3.0);
  BMTS_ASSERT_EQ(recorder.pcs.size(), std::size_t{4});
  BMTS_EXPECT_EQ(recorder.pcs[0], 0u);
  BMTS_EXPECT_EQ(recorder.pcs[3], 3u);
}

BMTS_TEST(Vm, debug_hook_can_pause_and_resume) {
  GcHeap heap;
  const SourceFile source("<test>", u"1 + 2");
  ExpressionParseResult parsed = parseSingleExpression(source);
  BMTS_ASSERT_TRUE(parsed.diagnostics.empty());
  CompileResult compiled = compileExpression(*parsed.expression, source, heap);
  BMTS_ASSERT_TRUE(compiled.diagnostics.empty());

  Vm vm(heap);
  (void)registerStaticModules(vm);
  PcRecorder recorder;
  recorder.stopAt = 2;
  vm.setDebugHook(&recorder);

  const RunResult paused = vm.run(*compiled.module);
  BMTS_EXPECT_EQ(paused.status, RunStatus::Paused);
  BMTS_EXPECT_TRUE(vm.isPaused());
  BMTS_ASSERT_EQ(recorder.pcs.size(), std::size_t{3});
  BMTS_EXPECT_EQ(recorder.pcs.back(), 2u);
  BMTS_ASSERT_EQ(vm.frameCount(), std::size_t{1});
  BMTS_EXPECT_EQ(vm.frameAt(0).pc, 2u);

  const std::optional<DebugLineEntry> line = vm.frameAt(0).function->debug.lineFor(2);
  BMTS_ASSERT_TRUE(line.has_value());
  BMTS_EXPECT_EQ(line->line, 1u);

  recorder.stopAt.reset();
  const RunResult completed = vm.resume();
  BMTS_EXPECT_EQ(completed.status, RunStatus::Completed);
  BMTS_EXPECT_EQ(completed.value.asNumber(), 3.0);
  BMTS_EXPECT_FALSE(vm.isPaused());
}

BMTS_TEST(Vm, result_string_survives_collection) {
  GcHeap heap;
  const SourceFile source("<test>", u"\"a\" + \"b\"");
  ExpressionParseResult parsed = parseSingleExpression(source);
  BMTS_ASSERT_TRUE(parsed.diagnostics.empty());
  CompileResult compiled = compileExpression(*parsed.expression, source, heap);
  BMTS_ASSERT_TRUE(compiled.diagnostics.empty());

  Vm vm(heap);
  (void)registerStaticModules(vm);
  const std::size_t baseline = heap.objectCount();
  const RunResult result = vm.run(*compiled.module);
  BMTS_EXPECT_EQ(result.status, RunStatus::Completed);
  heap.collect();
  BMTS_EXPECT_EQ(toString(result.value), u"ab");
  // 常量 "a"、"b" 已在 baseline 里；运行后只新增结果 "ab"，它必须存活。
  BMTS_EXPECT_EQ(heap.objectCount(), baseline + 1);
}

BMTS_TEST(Vm, object_literals_and_members) {
  const ProgramOutcome outcome = runProgram(
      u"let base = 2;\n"
      u"let obj = { a: 1, b: base, double() { return this.b * 2; } };\n"
      u"obj.c = 3;\n"
      u"obj[\"d\"] = 4;\n"
      u"delete obj.a;\n"
      u"let result = ((\"a\" in obj) ? 0 : 10) + obj.b + obj.c + obj.d + obj.double();",
      "result");
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "23");

  const ProgramOutcome updates = runProgram(
      u"let box = { n: 1 };\n"
      u"box.n += 2;\n"
      u"let old = box.n++;\n"
      u"let result = old * 10 + box.n;",
      "result");
  BMTS_ASSERT_TRUE(updates.ok);
  BMTS_EXPECT_EQ(updates.text, "34");
}

BMTS_TEST(Vm, arrays_holes_and_spread) {
  const ProgramOutcome holes = runProgram(
      u"let values = [1, 2, , 4];\n"
      u"let result = values.length * 10 + ((2 in values) ? 1 : 0) + ((3 in values) ? 2 : 0);",
      "result");
  BMTS_ASSERT_TRUE(holes.ok);
  BMTS_EXPECT_EQ(holes.text, "42");

  const ProgramOutcome spread = runProgram(
      u"let values = [...[1, 2], 3];\n"
      u"let result = values.length * 10 + values[2];",
      "result");
  BMTS_ASSERT_TRUE(spread.ok);
  BMTS_EXPECT_EQ(spread.text, "33");

  const ProgramOutcome resized = runProgram(
      u"let values = [1, 2, 3];\n"
      u"values.length = 1;\n"
      u"let result = values.length * 10 + ((0 in values) ? 1 : 0) + ((2 in values) ? 100 : 0);",
      "result");
  BMTS_ASSERT_TRUE(resized.ok);
  BMTS_EXPECT_EQ(resized.text, "11");

  const ProgramOutcome lockedLength = runProgram(
      u"let values = [];\n"
      u"let result = delete values.length ? 1 : 2;",
      "result");
  BMTS_ASSERT_TRUE(lockedLength.ok);
  BMTS_EXPECT_EQ(lockedLength.text, "2");

  const ProgramOutcome spreadText = runProgram(
      u"let values = [...\"\U0001F600a\"];\n"
      u"let result = values.length;",
      "result");
  BMTS_ASSERT_TRUE(spreadText.ok);
  BMTS_EXPECT_EQ(spreadText.text, "2");
}

BMTS_TEST(Vm, for_of_iterates_values) {
  const ProgramOutcome numbers = runProgram(
      u"let total = 0;\n"
      u"for (const value of [1, 2, 3]) { total += value; }\n"
      u"let result = total;",
      "result");
  BMTS_ASSERT_TRUE(numbers.ok);
  BMTS_EXPECT_EQ(numbers.text, "6");

  const ProgramOutcome text = runProgram(
      u"let joined = \"\";\n"
      u"for (const ch of \"ab\") { joined += ch; }\n"
      u"let result = joined;",
      "result");
  BMTS_ASSERT_TRUE(text.ok);
  BMTS_EXPECT_EQ(text.text, "ab");

  const ProgramOutcome codePoints = runProgram(
      u"let count = 0;\n"
      u"for (const ch of \"\U0001F600\") { count += 1; }\n"
      u"let result = count;",
      "result");
  BMTS_ASSERT_TRUE(codePoints.ok);
  BMTS_EXPECT_EQ(codePoints.text, "1");

  const ProgramOutcome rest = runProgram(
      u"function sum(...values) {\n"
      u"  let total = 0;\n"
      u"  for (const value of values) { total += value; }\n"
      u"  return total;\n"
      u"}\n"
      u"let result = sum(1, 2, 3);",
      "result");
  BMTS_ASSERT_TRUE(rest.ok);
  BMTS_EXPECT_EQ(rest.text, "6");

  const ProgramOutcome fixedAndRest = runProgram(
      u"function head(first, ...rest) { return first * 10 + rest.length; }\n"
      u"let result = head(1, 2, 3);",
      "result");
  BMTS_ASSERT_TRUE(fixedAndRest.ok);
  BMTS_EXPECT_EQ(fixedAndRest.text, "12");

  const ProgramOutcome labeled = runProgram(
      u"let total = 0;\n"
      u"outer: for (const value of [1, 2, 3]) {\n"
      u"  if (value === 2) { continue outer; }\n"
      u"  total += value;\n"
      u"}\n"
      u"let result = total;",
      "result");
  BMTS_ASSERT_TRUE(labeled.ok);
  BMTS_EXPECT_EQ(labeled.text, "4");
}

BMTS_TEST(Vm, for_in_iterates_enumerable_keys) {
  const ProgramOutcome outcome = runProgram(
      u"let source = { a: 1, b: 2 };\n"
      u"let total = 0;\n"
      u"let count = 0;\n"
      u"for (const key in source) {\n"
      u"  total += source[key];\n"
      u"  count += 1;\n"
      u"}\n"
      u"let result = total * 10 + count;",
      "result");
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "32");
}

BMTS_TEST(Vm, prototypes_new_and_instanceof) {
  const ProgramOutcome method = runProgram(
      u"function Point(x) { this.x = x; }\n"
      u"Point.prototype.get = function () { return this.x; };\n"
      u"let point = new Point(7);\n"
      u"let result = point.get() + (point instanceof Point ? 1 : 0) +\n"
      u"             ((\"x\" in point) ? 10 : 0);",
      "result");
  BMTS_ASSERT_TRUE(method.ok);
  BMTS_EXPECT_EQ(method.text, "18");

  const ProgramOutcome returned = runProgram(
      u"function Wrapper() { this.hidden = 1; return { visible: 2 }; }\n"
      u"let wrapped = new Wrapper();\n"
      u"let result = wrapped.visible * 10 + ((\"hidden\" in wrapped) ? 1 : 0);",
      "result");
  BMTS_ASSERT_TRUE(returned.ok);
  BMTS_EXPECT_EQ(returned.text, "20");

  const ProgramOutcome lexicalThis = runProgram(
      u"function Box(value) { this.value = value; }\n"
      u"Box.prototype.read = function () { let read = () => this.value; return read(); };\n"
      u"let box = new Box(9);\n"
      u"let result = box.read();",
      "result");
  BMTS_ASSERT_TRUE(lexicalThis.ok);
  BMTS_EXPECT_EQ(lexicalThis.text, "9");

  const ProgramOutcome inheritedKey = runProgram(
      u"function Proto() {}\n"
      u"Proto.prototype.method = function () { return 1; };\n"
      u"let instance = new Proto();\n"
      u"let result = (\"method\" in instance ? 1 : 0) + (\"missing\" in instance ? 10 : 0);",
      "result");
  BMTS_ASSERT_TRUE(inheritedKey.ok);
  BMTS_EXPECT_EQ(inheritedKey.text, "1");
}

BMTS_TEST(Vm, classes_build_prototypes_and_statics) {
  const ProgramOutcome outcome = runProgram(
      u"class Point {\n"
      u"  constructor(x, y) { this.x = x; this.y = y; }\n"
      u"  sum() { return this.x + this.y; }\n"
      u"  static origin() { return 0; }\n"
      u"}\n"
      u"let point = new Point(2, 3);\n"
      u"let result = point.sum() + Point.origin() + (point instanceof Point ? 1 : 0);",
      "result");
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "6");

  const ProgramOutcome empty = runProgram(
      u"class Empty {}\n"
      u"let value = new Empty();\n"
      u"let result = (value instanceof Empty ? 1 : 0) + ((\"x\" in value) ? 10 : 0);",
      "result");
  BMTS_ASSERT_TRUE(empty.ok);
  BMTS_EXPECT_EQ(empty.text, "1");

  const ProgramOutcome defaultWithMethod = runProgram(
      u"class Default { value() { return 5; } }\n"
      u"let value = new Default();\n"
      u"let result = value.value() + (value instanceof Default ? 1 : 0);",
      "result");
  BMTS_ASSERT_TRUE(defaultWithMethod.ok);
  BMTS_EXPECT_EQ(defaultWithMethod.text, "6");

  const ProgramOutcome expression = runProgram(
      u"let Counter = class Named {\n"
      u"  constructor() { this.value = 1; }\n"
      u"  get() { return this.value; }\n"
      u"};\n"
      u"let counter = new Counter();\n"
      u"let result = counter.get();",
      "result");
  BMTS_ASSERT_TRUE(expression.ok);
  BMTS_EXPECT_EQ(expression.text, "1");

  const ProgramOutcome selfReference = runProgram(
      u"class Factory {\n"
      u"  static create() { return new Factory(); }\n"
      u"  label() { return \"ok\"; }\n"
      u"}\n"
      u"let result = Factory.create().label();",
      "result");
  BMTS_ASSERT_TRUE(selfReference.ok);
  BMTS_EXPECT_EQ(selfReference.text, "ok");

  const ProgramOutcome hiddenName = runProgram(
      u"let Counter = class Named {};\n"
      u"let result = typeof Named;",
      "result");
  BMTS_ASSERT_TRUE(hiddenName.ok);
  BMTS_EXPECT_EQ(hiddenName.text, "undefined");

  const ProgramOutcome stringConstructor = runProgram(
      u"let Counter = class {\n"
      u"  \"constructor\"(value) { this.value = value; }\n"
      u"  read() { return this.value; }\n"
      u"};\n"
      u"let result = new Counter(4).read();",
      "result");
  BMTS_ASSERT_TRUE(stringConstructor.ok);
  BMTS_EXPECT_EQ(stringConstructor.text, "4");
}

BMTS_TEST(Vm, try_catch_basic) {
  const ProgramOutcome caught = runProgram(
      u"let result = \"\";\n"
      u"try { throw \"boom\"; } catch (error) { result = error.length; }",
      "result");
  BMTS_ASSERT_TRUE(caught.ok);
  BMTS_EXPECT_EQ(caught.text, "4");

  const ProgramOutcome reference = runProgram(
      u"let name = \"\";\n"
      u"try { missing; } catch (error) { name = error.name; }\n"
      u"let result = name;",
      "result");
  BMTS_ASSERT_TRUE(reference.ok);
  BMTS_EXPECT_EQ(reference.text, "ReferenceError");

  const ProgramOutcome scoped = runProgram(
      u"let result = \"\";\n"
      u"try { throw 1; } catch (error) { result = typeof error; }\n"
      u"let error = 5;\n"
      u"result += error;",
      "result");
  BMTS_ASSERT_TRUE(scoped.ok);
  BMTS_EXPECT_EQ(scoped.text, "number5");
}

BMTS_TEST(Vm, finally_runs_on_every_exit) {
  const ProgramOutcome returned = runProgram(
      u"let log = \"\";\n"
      u"function f() { try { log += \"T\"; return \"R\"; } finally { log += \"F\"; } }\n"
      u"let result = f() + log;",
      "result");
  BMTS_ASSERT_TRUE(returned.ok);
  BMTS_EXPECT_EQ(returned.text, "RTF");

  const ProgramOutcome loop = runProgram(
      u"let log = \"\";\n"
      u"let total = 0;\n"
      u"for (let i = 0; i < 4; i++) {\n"
      u"  try {\n"
      u"    if (i === 1) { continue; }\n"
      u"    if (i === 3) { break; }\n"
      u"    total += i;\n"
      u"  } finally { log += i; }\n"
      u"}\n"
      u"let result = total + \":\" + log;",
      "result");
  BMTS_ASSERT_TRUE(loop.ok);
  BMTS_EXPECT_EQ(loop.text, "2:0123");

  const ProgramOutcome nested = runProgram(
      u"let log = \"\";\n"
      u"function f() {\n"
      u"  try {\n"
      u"    try { return 1; } finally { log += \"inner\"; }\n"
      u"  } finally { log += \"outer\"; }\n"
      u"}\n"
      u"let result = f() + \":\" + log;",
      "result");
  BMTS_ASSERT_TRUE(nested.ok);
  BMTS_EXPECT_EQ(nested.text, "1:innerouter");

  const ProgramOutcome overridden = runProgram(
      u"function f() { try { return 1; } finally { return 2; } }\n"
      u"let result = f();",
      "result");
  BMTS_ASSERT_TRUE(overridden.ok);
  BMTS_EXPECT_EQ(overridden.text, "2");
}

BMTS_TEST(Vm, finally_preserves_and_replaces_completion) {
  const ProgramOutcome rethrow = runProgram(
      u"let log = \"\";\n"
      u"try {\n"
      u"  try { throw \"x\"; } finally { log += \"F1\"; }\n"
      u"} catch (error) { log += \"C:\" + error; }\n"
      u"let result = log;",
      "result");
  BMTS_ASSERT_TRUE(rethrow.ok);
  BMTS_EXPECT_EQ(rethrow.text, "F1C:x");

  const ProgramOutcome suppressed = runProgram(
      u"let log = \"\";\n"
      u"function f() { try { throw \"boom\"; } finally { log = \"clean\"; } }\n"
      u"try { f(); } catch (error) { log += \"|caught\"; }\n"
      u"let result = log;",
      "result");
  BMTS_ASSERT_TRUE(suppressed.ok);
  BMTS_EXPECT_EQ(suppressed.text, "clean|caught");

  const ProgramOutcome uncaught = runProgram(u"throw new Error(\"bad\");", "");
  BMTS_EXPECT_TRUE(hasProgramError(uncaught, "Uncaught Error: bad"));
}

BMTS_TEST(Vm, typeof_tdz_still_throws) {
  const ProgramOutcome outcome = runProgram(
      u"let result = \"\";\n"
      u"try { result = typeof later; } catch (error) { result = error.name; }\n"
      u"let later = 1;",
      "result");
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "ReferenceError");

  const ProgramOutcome global = runProgram(
      u"let result = typeof missing + \"|\" + typeof Array;", "result");
  BMTS_ASSERT_TRUE(global.ok);
  BMTS_EXPECT_EQ(global.text, "undefined|function");
}

BMTS_TEST(Vm, builtins_math_and_conversions) {
  const ProgramOutcome outcome = runProgram(
      u"let result = Math.max(1, 5, 3) + Math.floor(2.9) + parseInt(\"7px\") +\n"
      u"             Number(\"2\") + (isNaN(\"x\") ? 1 : 0) + parseFloat(\"1.5\");",
      "result");
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "18.5");
}

BMTS_TEST(Vm, builtins_array_and_string_methods) {
  const ProgramOutcome array = runProgram(
      u"let values = [1, 2, 3];\n"
      u"values.push(4);\n"
      u"let popped = values.pop();\n"
      u"let result = values.join(\"-\") + \":\" + popped + \":\" + values.slice(1).length +\n"
      u"             \":\" + (values.includes(2) ? 1 : 0) + values.indexOf(3);",
      "result");
  BMTS_ASSERT_TRUE(array.ok);
  BMTS_EXPECT_EQ(array.text, "1-2-3:4:2:12");

  const ProgramOutcome strings = runProgram(
      u"let text = \"  hello world  \".trim();\n"
      u"let result = text.toUpperCase() + \"|\" + text.slice(0, 5) + \"|\" +\n"
      u"             text.indexOf(\"world\") + \"|\" + text.split(\" \").length + \"|\" +\n"
      u"             \"ab\".repeat(3) + \"|\" + \"hello\".at(-2);",
      "result");
  BMTS_ASSERT_TRUE(strings.ok);
  BMTS_EXPECT_EQ(strings.text, "HELLO WORLD|hello|6|2|ababab|l");
}

BMTS_TEST(Vm, builtins_object_and_cast_functions) {
  const ProgramOutcome outcome = runProgram(
      u"let source = { a: 1, b: 2 };\n"
      u"let copy = Object.assign({}, source);\n"
      u"let created = Object.create(source);\n"
      u"let result = Object.keys(copy).length + \":\" + created.a + \":\" +\n"
      u"             String(Number(Boolean(0))) + \":\" + Array.isArray([]);",
      "result");
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "2:1:0:true");
}

BMTS_TEST(Vm, error_objects_carry_type_and_message) {
  const ProgramOutcome outcome = runProgram(
      u"let error = new TypeError(\"bad\");\n"
      u"let result = (error instanceof TypeError ? 1 : 0) +\n"
      u"             (error instanceof Error ? 10 : 0) + error.name + \":\" + error.message;\n"
      u"result += \"|\" + String(error) + \"|\" + String(new Error());",
      "result");
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "11TypeError:bad|TypeError: bad|Error");
}

BMTS_TEST(Vm, function_call_and_apply) {
  const ProgramOutcome outcome = runProgram(
      u"function add(a, b) { return a + b; }\n"
      u"let result = add.call(null, 1, 2) + add.apply(null, [3, 4]);",
      "result");
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "10");
}

BMTS_TEST(Vm, custom_iterables_via_symbol_iterator) {
  const ProgramOutcome outcome = runProgram(
      u"let iterable = {};\n"
      u"iterable[Symbol.iterator] = function () {\n"
      u"  let index = 0;\n"
      u"  return {\n"
      u"    next: function () {\n"
      u"      index += 1;\n"
      u"      if (index <= 3) { return { done: false, value: index }; }\n"
      u"      return { done: true };\n"
      u"    }\n"
      u"  };\n"
      u"};\n"
      u"let total = 0;\n"
      u"for (const value of iterable) { total += value; }\n"
      u"let spread = [0, ...iterable];\n"
      u"let result = total + \":\" + spread.length + \":\" + Array.from(iterable).length;",
      "result");
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "6:4:3");
}

BMTS_TEST(Vm, array_callbacks_receive_values) {
  const ProgramOutcome mapped = runProgram(
      u"let doubled = [1, 2, 3].map(function (value) { return value * 2; });\n"
      u"let total = 0;\n"
      u"[1, 2, 3].forEach(function (value) { total += value; });\n"
      u"let result = doubled.join(\"-\") + \":\" + total;",
      "result");
  BMTS_ASSERT_TRUE(mapped.ok);
  BMTS_EXPECT_EQ(mapped.text, "2-4-6:6");

  const ProgramOutcome throwing = runProgram(
      u"let result = \"\";\n"
      u"try { [1].forEach(function () { missing; }); }\n"
      u"catch (error) { result = error.name; }",
      "result");
  BMTS_ASSERT_TRUE(throwing.ok);
  BMTS_EXPECT_EQ(throwing.text, "ReferenceError");
}

BMTS_TEST(Vm, stress_gc_keeps_closures_and_iteration_alive) {
  std::size_t collections = 0;
  const ProgramOutcome outcome = runProgramStressed(
      u"function counter(start) { let value = start; return function () { value += 1; return value; }; }\n"
      u"let tick = counter(10);\n"
      u"let values = [];\n"
      u"for (let i = 0; i < 5; i++) { values.push(tick()); }\n"
      u"let doubled = values.map(function (value) { return value * 2; });\n"
      u"let iterable = {};\n"
      u"iterable[Symbol.iterator] = function () {\n"
      u"  let index = 0;\n"
      u"  return { next: function () { index += 1; return { done: index > 3, value: index }; } };\n"
      u"};\n"
      u"let total = 0;\n"
      u"for (const value of iterable) { total += value; }\n"
      u"let result = doubled.join(\",\") + \":\" + total + \":\" + values.length;",
      "result", collections);
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "22,24,26,28,30:6:5");
  BMTS_ASSERT_TRUE(collections > 0);
}

BMTS_TEST(Vm, stress_gc_keeps_exception_state_alive) {
  std::size_t collections = 0;
  const ProgramOutcome outcome = runProgramStressed(
      u"let log = \"\";\n"
      u"function fail(tag) { try { throw new Error(tag); } finally { log += \"F\"; } }\n"
      u"try { fail(\"x\"); } catch (error) { log += \":\" + error.message; }\n"
      u"let result = log;",
      "result", collections);
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "F:x");
  BMTS_ASSERT_TRUE(collections > 0);
}

BMTS_TEST(Vm, stress_gc_keeps_builtins_and_prototypes) {
  std::size_t collections = 0;
  const ProgramOutcome outcome = runProgramStressed(
      u"let point = { x: 1, y: 2 };\n"
      u"let keys = Object.keys(point);\n"
      u"let text = \"abc\".toUpperCase() + Math.max(1, 2) + keys.length;\n"
      u"class Box { constructor(value) { this.value = value; } get() { return this.value; } }\n"
      u"let box = new Box([1, 2, 3]);\n"
      u"let result = text + \":\" + box.get().length + \":\" + (box instanceof Box);",
      "result", collections);
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "ABC22:3:true");
  BMTS_ASSERT_TRUE(collections > 0);
}

BMTS_TEST(Vm, automatic_collect_bounds_heap_growth) {
  GcHeap heap;
  const SourceFile source(
      "<eval>",
      u"(function () { let text = \"\"; for (let i = 0; i < 400; i++) { text = \"item-\" + i; } return text; })()");
  ExpressionParseResult parsed = parseSingleExpression(source);
  BMTS_ASSERT_TRUE(parsed.diagnostics.empty());
  CompileResult compiled = compileExpression(*parsed.expression, source, heap);
  BMTS_ASSERT_TRUE(compiled.diagnostics.empty());

  Vm vm(heap);
  (void)registerStaticModules(vm);
  vm.heap().setAutoCollectThreshold(64);
  const RunResult result = vm.run(*compiled.module);
  BMTS_ASSERT_TRUE(result.status == RunStatus::Completed);
  BMTS_EXPECT_EQ(encodeUtf8(toString(result.value)), "item-399");
  BMTS_ASSERT_TRUE(vm.heap().collectionCount() > 0);
  BMTS_ASSERT_TRUE(vm.heap().objectCount() < 4096);
}

BMTS_TEST(Vm, stress_gc_keeps_frames_and_globals_alive) {
  std::size_t collections = 0;
  const ProgramOutcome outcome = runProgramStressed(
      u"function depth(n) { if (n === 0) { return 0; } return 1 + depth(n - 1); }\n"
      u"userGlobal = \"kept\";\n"
      u"let result = depth(40) + \":\" + userGlobal;",
      "result", collections);
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "40:kept");
  BMTS_ASSERT_TRUE(collections > 0);
}

BMTS_TEST(Vm, undeclared_assignment_creates_global) {
  const ProgramOutcome outcome = runProgram(
      u"userGlobal = \"kept\";\n"
      u"let result = typeof userGlobal + \":\" + userGlobal;",
      "result");
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "string:kept");
}

BMTS_TEST(Vm, builtin_throw_is_catchable) {
  // 原生函数返回 throwError 的“是否被接住”不能当成成功：异常被 catch 后
  // CALL 不能继续压入未定义的返回值，必须跳转到处理器。
  const EvalOutcome outcome = eval(
      u"(function () { try { \"x\".repeat(-1); } catch (error) { return error.name; } "
      u"return \"none\"; })()");
  BMTS_EXPECT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, std::string("RangeError"));
}

BMTS_TEST(Vm, inheritance_and_super_calls) {
  const ProgramOutcome outcome = runProgram(
      u"class Animal {\n"
      u"  constructor(name) { this.name = name; }\n"
      u"  speak() { return this.name + \"!\"; }\n"
      u"  static kind() { return \"animal\"; }\n"
      u"}\n"
      u"class Dog extends Animal {\n"
      u"  speak() { return super.speak() + \"woof\"; }\n"
      u"  static kind() { return super.kind() + \":dog\"; }\n"
      u"}\n"
      u"let dog = new Dog(\"Rex\");\n"
      u"let result = dog.speak() + \"|\" + Dog.kind() + \"|\" +\n"
      u"  (dog instanceof Dog) + (dog instanceof Animal);",
      "result");
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "Rex!woof|animal:dog|truetrue");

  const ProgramOutcome defaultConstructor = runProgram(
      u"class Base { constructor(a, b) { this.sum = a + b; } }\n"
      u"class Child extends Base {}\n"
      u"let result = new Child(3, 4).sum;",
      "result");
  BMTS_ASSERT_TRUE(defaultConstructor.ok);
  BMTS_EXPECT_EQ(defaultConstructor.text, "7");

  const ProgramOutcome arrowSuper = runProgram(
      u"class Base2 { hello() { return \"base\"; } }\n"
      u"class Child2 extends Base2 {\n"
      u"  make() { return () => super.hello() + \"+arrow\"; }\n"
      u"}\n"
      u"let result = new Child2().make()();",
      "result");
  BMTS_ASSERT_TRUE(arrowSuper.ok);
  BMTS_EXPECT_EQ(arrowSuper.text, "base+arrow");

  const ProgramOutcome invalidSuper = runProgram(
      u"function f() { return super.toString; }\nlet result = f();", "result");
  BMTS_ASSERT_TRUE(!invalidSuper.ok);
  BMTS_EXPECT_TRUE(hasProgramDiagnostic(invalidSuper, "only valid inside class"));
}

BMTS_TEST(Vm, default_parameters_and_length) {
  const ProgramOutcome outcome = runProgram(
      u"function f(a, b = a + 1, c = 10) { return a + b + c; }\n"
      u"let result = f(1) + \":\" + f(1, 2) + \":\" + f(1, 2, 3) + \":\" + f.length;",
      "result");
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text, "13:13:6:1");

  const ProgramOutcome laterArguments = runProgram(
      u"function g(a = 7, b) { return a + \":\" + b; }\n"
      u"let result = g(undefined, 2) + \"|\" + g(1, 2) + \"|\" + g.length;",
      "result");
  BMTS_ASSERT_TRUE(laterArguments.ok);
  BMTS_EXPECT_EQ(laterArguments.text, "7:2|1:2|0");

  const EvalOutcome arrow = eval(u"((x = 2, y = 3) => x * y)()");
  BMTS_EXPECT_TRUE(arrow.ok);
  BMTS_EXPECT_EQ(arrow.text, std::string("6"));
}

BMTS_TEST(Vm, spread_arguments_and_object_literals) {
  const ProgramOutcome spread = runProgram(
      u"function sum(a, b, c) { return a + b + c; }\n"
      u"function join(a, b) { return a + b; }\n"
      u"class Pair { constructor(a, b) { this.value = a * 10 + b; } }\n"
      u"let result = sum(...[1, 2, 3]) + \":\" + join(...[\"x\", \"y\"]) + \":\" +\n"
      u"  sum(1, ...[2, 3]) + \":\" + new Pair(...[4, 5]).value;",
      "result");
  BMTS_ASSERT_TRUE(spread.ok);
  BMTS_EXPECT_EQ(spread.text, "6:xy:6:45");

  const ProgramOutcome objects = runProgram(
      u"let base = { a: 1, b: 2 };\n"
      u"let extra = { ...base, c: 3, b: 9 };\n"
      u"let result = extra.a + \":\" + extra.b + \":\" + extra.c;",
      "result");
  BMTS_ASSERT_TRUE(objects.ok);
  BMTS_EXPECT_EQ(objects.text, "1:9:3");

  const ProgramOutcome nullSpread = runProgram(
      u"let result = { ...null, ...undefined, x: 1 }.x;",
      "result");
  BMTS_ASSERT_TRUE(nullSpread.ok);
  BMTS_EXPECT_EQ(nullSpread.text, "1");
}

BMTS_TEST(Vm, es6_builtin_methods) {
  const ProgramOutcome arrays = runProgram(
      u"let values = [3, 1, 2, 4];\n"
      u"let result = values.filter(function (x) { return x % 2 === 0; }).join(\",\") + \"|\" +\n"
      u"  values.reduce(function (s, x) { return s + x; }, 0) + \"|\" +\n"
      u"  values.some(function (x) { return x > 3; }) + \"|\" +\n"
      u"  values.every(function (x) { return x > 0; }) + \"|\" +\n"
      u"  values.find(function (x) { return x > 2; }) + \"|\" +\n"
      u"  values.findIndex(function (x) { return x === 1; });",
      "result");
  BMTS_ASSERT_TRUE(arrays.ok);
  BMTS_EXPECT_EQ(arrays.text, "2,4|10|true|true|3|1");

  const ProgramOutcome sorting = runProgram(
      u"let sorted = [10, 2, 1].sort();\n"
      u"let custom = [1, 10, 2].sort(function (a, b) { return b - a; });\n"
      u"let result = sorted.join(\",\") + \"|\" + custom.join(\",\") + \"|\" +\n"
      u"  [1, 2, 3].reduceRight(function (s, x) { return s + \"\" + x; }) + \"|\" +\n"
      u"  [1, [2, [3]]].flat(2).length + \"|\" + [1, 2].reverse().join(\"\") + \"|\" +\n"
      u"  [1, 2, 3].fill(0, 1).join(\"\");",
      "result");
  BMTS_ASSERT_TRUE(sorting.ok);
  BMTS_EXPECT_EQ(sorting.text, "1,10,2|10,2,1|321|3|21|100");

  const ProgramOutcome strings = runProgram(
      u"let result = \"hello\".replace(\"l\", \"L\") + \"|\" +\n"
      u"  \"hello\".replaceAll(\"l\", \"L\") + \"|\" +\n"
      u"  \"abc\".replace(\"b\", \"[$&]\") + \"|\" +\n"
      u"  \"5\".padStart(3, \"0\") + \"|\" + \"5\".padEnd(3, \"0\") + \"|\" +\n"
      u"  (\"  x \".trimStart().length) + \"|\" + (\"  x \".trimEnd().length) + \"|\" +\n"
      u"  \"a😀b\".codePointAt(1) + \"|\" + \"abcabc\".lastIndexOf(\"bc\");",
      "result");
  BMTS_ASSERT_TRUE(strings.ok);
  BMTS_EXPECT_EQ(strings.text, "heLlo|heLLo|a[b]c|005|500|2|3|128512|4");

  const ProgramOutcome misc = runProgram(
      u"let result = Number.isInteger(4) + \":\" + Number.isInteger(4.5) + \":\" +\n"
      u"  Number.isFinite(1 / 0) + \":\" + Number.isNaN(0 / 0) + \":\" +\n"
      u"  Object.values({ a: 1, b: 2 }).join(\"\") + \":\" +\n"
      u"  Object.entries({ a: 1 })[0].join(\":\") + \":\" +\n"
      u"  Object.is(0 / 0, 0 / 0) + \":\" + Math.sign(-3) + \":\" + Math.hypot(3, 4);",
      "result");
  BMTS_ASSERT_TRUE(misc.ok);
  BMTS_EXPECT_EQ(misc.text, "true:false:false:true:12:a:1:true:-1:5");
}

BMTS_TEST(Vm, json_roundtrip_and_errors) {
  const ProgramOutcome roundtrip = runProgram(
      u"let data = { name: \"Ada\", tags: [\"m\", \"c\"], meta: { ok: true, n: 2.5 }, skip: undefined };\n"
      u"let text = JSON.stringify(data);\n"
      u"let back = JSON.parse(text);\n"
      u"let result = text + \"|\" + back.name + \":\" + back.tags.join(\"\") + \":\" +\n"
      u"  back.meta.n + \":\" + (\"skip\" in back);",
      "result");
  BMTS_ASSERT_TRUE(roundtrip.ok);
  BMTS_EXPECT_EQ(roundtrip.text,
                 "{\"name\":\"Ada\",\"tags\":[\"m\",\"c\"],\"meta\":{\"ok\":true,\"n\":2.5}}"
                 "|Ada:mc:2.5:false");

  const ProgramOutcome escapes = runProgram(
      u"let result = JSON.stringify(\"a\\\"b\") + \"|\" + JSON.parse(\"\\\"\\\\u0041\\\"\") + \"|\" +\n"
      u"  JSON.stringify([1, undefined, null]);",
      "result");
  BMTS_ASSERT_TRUE(escapes.ok);
  BMTS_EXPECT_EQ(escapes.text, "\"a\\\"b\"|A|[1,null,null]");

  const ProgramOutcome pretty = runProgram(
      u"let parsed = JSON.parse(\"{\\\"a\\\":1}\");\n"
      u"let result = JSON.stringify(parsed, null, 2);",
      "result");
  BMTS_ASSERT_TRUE(pretty.ok);
  BMTS_EXPECT_EQ(pretty.text, "{\n  \"a\": 1\n}");

  const EvalOutcome syntaxError = eval(
      u"(() => { try { JSON.parse(\"{bad}\"); } catch (e) { return e.name + \":\" +\n"
      u"  (e instanceof SyntaxError) + \":\" + (e instanceof Error); } return \"none\"; })()");
  BMTS_EXPECT_TRUE(syntaxError.ok);
  BMTS_EXPECT_EQ(syntaxError.text, std::string("SyntaxError:true:true"));

  const EvalOutcome circular = eval(
      u"(() => { let o = {}; o.self = o; try { JSON.stringify(o); } catch (e) { return e.name; }\n"
      u"  return \"none\"; })()");
  BMTS_EXPECT_TRUE(circular.ok);
  BMTS_EXPECT_EQ(circular.text, std::string("TypeError"));
}

BMTS_TEST(Vm, stress_gc_keeps_builtin_results_alive) {
  std::size_t collections = 0;
  const ProgramOutcome outcome = runProgramStressed(
      u"let text = JSON.stringify({ key: [1, 2, 3], nested: { flag: true } });\n"
      u"let parsed = JSON.parse(text);\n"
      u"let filtered = parsed.key.filter(function (x) { return x > 1; });\n"
      u"let result = text + \"|\" + filtered.map(function (x) { return x * 2; }).join(\",\");",
      "result", collections);
  BMTS_ASSERT_TRUE(outcome.ok);
  BMTS_EXPECT_EQ(outcome.text,
                 "{\"key\":[1,2,3],\"nested\":{\"flag\":true}}|4,6");
  BMTS_ASSERT_TRUE(collections > 0);
}
