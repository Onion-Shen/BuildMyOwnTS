#include <cstddef>
#include <string>
#include <string_view>

#include "bytecode/compiler.h"
#include "bytecode/disassembler.h"
#include "common/source.h"
#include "harness.h"
#include "syntax/parser.h"

namespace {

using namespace bmts;

std::string disassemblyOf(std::u16string_view text) {
  GcHeap heap;
  const SourceFile source("<test>", std::u16string(text));
  ParseResult parsed = parse(source);
  if (parsed.program == nullptr || !parsed.diagnostics.empty()) {
    return "<parse failed>";
  }
  CompileResult compiled = compileProgram(*parsed.program, source, heap);
  if (!compiled.diagnostics.empty()) {
    return "<compile failed>";
  }
  return disassemble(*compiled.module);
}

std::string compileMessages(std::u16string_view text) {
  GcHeap heap;
  const SourceFile source("<test>", std::u16string(text));
  ParseResult parsed = parse(source);
  CompileResult compiled = compileProgram(*parsed.program, source, heap);
  std::string messages;
  for (const Diagnostic& diagnostic : compiled.diagnostics) {
    messages += diagnostic.message;
    messages.push_back('\n');
  }
  return messages;
}

bool contains(const std::string& text, std::string_view needle) {
  return text.find(needle) != std::string::npos;
}

}  // namespace

BMTS_TEST(Bytecode, disassembles_arithmetic) {
  BMTS_EXPECT_EQ(disassemblyOf(u"1 + 2 * 3;"),
                 "func main (arity 0, code 8, constants 3)\n"
                 "  constants:\n"
                 "    0000: 1\n"
                 "    0001: 2\n"
                 "    0002: 3\n"
                 "  code:\n"
                 "    0000  PUSH_CONST          0000 ; 1\n"
                 "    0001  PUSH_CONST          0001 ; 2\n"
                 "    0002  PUSH_CONST          0002 ; 3\n"
                 "    0003  MULTIPLY\n"
                 "    0004  ADD\n"
                 "    0005  POP\n"
                 "    0006  PUSH_UNDEFINED\n"
                 "    0007  RETURN\n");
}

BMTS_TEST(Bytecode, disassembles_branch_targets) {
  BMTS_EXPECT_EQ(disassemblyOf(u"1 < 2 ? 10 : 20;"),
                 "func main (arity 0, code 10, constants 4)\n"
                 "  constants:\n"
                 "    0000: 1\n"
                 "    0001: 2\n"
                 "    0002: 10\n"
                 "    0003: 20\n"
                 "  code:\n"
                 "    0000  PUSH_CONST          0000 ; 1\n"
                 "    0001  PUSH_CONST          0001 ; 2\n"
                 "    0002  LESS\n"
                 "    0003  JUMP_IF_FALSE       0006 ; -> 0006\n"
                 "    0004  PUSH_CONST          0002 ; 10\n"
                 "    0005  JUMP                0007 ; -> 0007\n"
                 "    0006  PUSH_CONST          0003 ; 20\n"
                 "    0007  POP\n"
                 "    0008  PUSH_UNDEFINED\n"
                 "    0009  RETURN\n");
}

BMTS_TEST(Bytecode, debug_line_table) {
  GcHeap heap;
  const SourceFile source("<test>", u"1 +\n 2;");
  ParseResult parsed = parse(source);
  BMTS_ASSERT_TRUE(parsed.diagnostics.empty());
  BMTS_ASSERT_TRUE(parsed.program != nullptr);

  CompileResult compiled = compileProgram(*parsed.program, source, heap);
  BMTS_ASSERT_TRUE(compiled.diagnostics.empty());
  const DebugInfo& debug = compiled.module->functions[0].debug;

  BMTS_ASSERT_EQ(debug.entries().size(), std::size_t{4});

  const std::optional<DebugLineEntry> first = debug.lineFor(0);
  BMTS_ASSERT_TRUE(first.has_value());
  BMTS_EXPECT_EQ(first->line, 1u);
  BMTS_EXPECT_EQ(first->column, 0u);

  const std::optional<DebugLineEntry> second = debug.lineFor(1);
  BMTS_ASSERT_TRUE(second.has_value());
  BMTS_EXPECT_EQ(second->line, 2u);
  BMTS_EXPECT_EQ(second->column, 1u);

  const std::optional<DebugLineEntry> add = debug.lineFor(2);
  BMTS_ASSERT_TRUE(add.has_value());
  BMTS_EXPECT_EQ(add->line, 1u);

  const std::optional<DebugLineEntry> tail = debug.lineFor(5);
  BMTS_ASSERT_TRUE(tail.has_value());
  BMTS_EXPECT_EQ(tail->line, 2u);
  BMTS_EXPECT_EQ(tail->column, 3u);

  BMTS_EXPECT_EQ(debug.resolveOffset(2), std::optional<std::uint32_t>{1});
  BMTS_EXPECT_FALSE(debug.resolveOffset(3).has_value());
}

BMTS_TEST(Bytecode, disassembles_locals) {
  BMTS_EXPECT_EQ(disassemblyOf(u"let x = 1; x + 2;"),
                 "func main (arity 0, code 8, constants 2)\n"
                 "  constants:\n"
                 "    0000: 1\n"
                 "    0001: 2\n"
                 "  slots:\n"
                 "    0000: x (lexical)\n"
                 "  code:\n"
                 "    0000  PUSH_CONST          0000 ; 1\n"
                 "    0001  STORE_LOCAL         0000 ; x\n"
                 "    0002  LOAD_LOCAL          0000 ; x\n"
                 "    0003  PUSH_CONST          0001 ; 2\n"
                 "    0004  ADD\n"
                 "    0005  POP\n"
                 "    0006  PUSH_UNDEFINED\n"
                 "    0007  RETURN\n");
}

BMTS_TEST(Bytecode, disassembles_control_flow) {
  const std::string text =
      disassemblyOf(u"let total = 0; for (let i = 0; i < 3; i++) { total += i; }");
  BMTS_EXPECT_TRUE(contains(text, "slots:"));
  BMTS_EXPECT_TRUE(contains(text, "LOAD_LOCAL"));
  BMTS_EXPECT_TRUE(contains(text, "STORE_LOCAL"));
  BMTS_EXPECT_TRUE(contains(text, "JUMP_IF_FALSE"));
  BMTS_EXPECT_TRUE(contains(text, "JUMP "));
}

BMTS_TEST(Bytecode, disassembles_switch_temp_slot) {
  const std::string text = disassemblyOf(u"let x = 1; switch (x) { case 1: break; }");
  BMTS_EXPECT_TRUE(contains(text, "(temp)"));
  BMTS_EXPECT_TRUE(contains(text, "STRICT_EQUAL"));
}

BMTS_TEST(Bytecode, rejects_scope_errors) {
  // 未声明名字与 TDZ 属于运行时语义（M7），不再是编译诊断。
  BMTS_EXPECT_TRUE(compileMessages(u"x;").empty());
  BMTS_EXPECT_TRUE(compileMessages(u"let x = x;").empty());
  BMTS_EXPECT_TRUE(contains(compileMessages(u"let x; let x;"), "already been declared"));
  BMTS_EXPECT_TRUE(contains(compileMessages(u"let x; var x;"), "already been declared"));
  BMTS_EXPECT_TRUE(
      contains(compileMessages(u"const x = 1; x = 2;"), "because it is a constant"));
}

BMTS_TEST(Bytecode, rejects_invalid_jumps) {
  BMTS_EXPECT_TRUE(contains(compileMessages(u"break;"), "'break' is not allowed here"));
  BMTS_EXPECT_TRUE(contains(compileMessages(u"continue;"), "'continue' is not allowed here"));
  BMTS_EXPECT_TRUE(contains(compileMessages(u"break missing;"), "undefined label"));
  BMTS_EXPECT_TRUE(
      contains(compileMessages(u"label: { continue label; }"), "does not denote a loop"));
  BMTS_EXPECT_TRUE(contains(compileMessages(u"label: label: { break label; }"),
                            "has already been declared"));
}

BMTS_TEST(Bytecode, disassembles_functions_and_closures) {
  const std::string text = disassemblyOf(
      u"function make(x) { return () => x; }\n"
      u"let f = make(1);");
  BMTS_EXPECT_TRUE(contains(text, "MAKE_CLOSURE"));
  BMTS_EXPECT_TRUE(contains(text, "CALL"));
  BMTS_EXPECT_TRUE(contains(text, "; argc 1"));
  BMTS_EXPECT_TRUE(contains(text, "upvalues:"));
  BMTS_EXPECT_TRUE(contains(text, "LOAD_UPVALUE"));
  BMTS_EXPECT_TRUE(contains(text, "(captured)"));
  BMTS_EXPECT_TRUE(contains(text, "func make (arity 1"));
  BMTS_EXPECT_TRUE(contains(text, "func <arrow>"));
}

BMTS_TEST(Bytecode, disassembles_hoisted_function) {
  const std::string text =
      disassemblyOf(u"let result = f();\nfunction f() { return 1; }");
  BMTS_EXPECT_TRUE(contains(text, "MAKE_CLOSURE"));
  BMTS_EXPECT_TRUE(contains(text, "func f"));
  BMTS_EXPECT_TRUE(contains(text, "STORE_LOCAL"));
}

BMTS_TEST(Bytecode, rejects_deferred_statements) {
  BMTS_EXPECT_TRUE(compileMessages(u"throw 1;").empty());
  BMTS_EXPECT_TRUE(contains(compileMessages(u"return 1;"), "inside functions"));
  BMTS_EXPECT_TRUE(
      contains(compileMessages(u"if (true) let x = 1;"), "lexical declaration is not allowed"));
  BMTS_EXPECT_TRUE(contains(compileMessages(u"if (true) function f() {}"),
                            "declarations are not allowed here"));
}

BMTS_TEST(Bytecode, rejects_parameter_features) {
  BMTS_EXPECT_TRUE(compileMessages(u"function f(a = 1) {}").empty());
  BMTS_EXPECT_TRUE(
      contains(compileMessages(u"function f(a) { let a; }"), "already been declared"));
  BMTS_EXPECT_TRUE(
      compileMessages(u"function f(...rest) { return rest; } f(...[1]);").empty());
}

BMTS_TEST(Bytecode, rejects_unsupported_expressions) {
  BMTS_EXPECT_TRUE(compileMessages(u"class A extends B {}").empty());
  BMTS_EXPECT_TRUE(contains(compileMessages(u"({ get x() { return 1; } });"),
                            "getters and setters"));
  BMTS_EXPECT_TRUE(compileMessages(u"function f(a) {} f(...[1]);").empty());
}

BMTS_TEST(Bytecode, disassembles_spread_and_super) {
  const std::string spread =
      disassemblyOf(u"function f(a) { return a; }\nf(...[1]);\nnew f(...[2]);");
  BMTS_EXPECT_TRUE(contains(spread, "CALL_ARGS"));
  BMTS_EXPECT_TRUE(contains(spread, "NEW_ARGS"));

  const std::string super_calls = disassemblyOf(
      u"class A { constructor(x) { this.x = x; } m() { return 1; } }\n"
      u"class B extends A { constructor() { super(...[1]); } m() { return super.m(); } }");
  BMTS_EXPECT_TRUE(contains(super_calls, "SUPER_CALL_ARGS"));
  BMTS_EXPECT_TRUE(contains(super_calls, "LOAD_SUPER"));
  BMTS_EXPECT_TRUE(contains(super_calls, "SET_HOME"));
  BMTS_EXPECT_TRUE(contains(super_calls, "INHERIT_HOME") == false);

  const std::string defaults = disassemblyOf(u"function f(a = 1) { return a; }");
  BMTS_EXPECT_TRUE(contains(defaults, "STRICT_EQUAL"));
}
