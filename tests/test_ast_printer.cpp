#include <string>
#include <string_view>

#include "common/source.h"
#include "harness.h"
#include "syntax/ast_printer.h"
#include "syntax/parser.h"

namespace {

using namespace bmts;

std::string printProgram(std::u16string_view text) {
  const SourceFile source("<test>", std::u16string(text));
  ParseResult result = parse(source);
  if (result.program == nullptr) {
    return "<parse failed>";
  }
  return formatAst(*result.program);
}

bool contains(const std::string& text, std::string_view needle) {
  return text.find(needle) != std::string::npos;
}

}  // namespace

BMTS_TEST(AstPrinter, variable_declaration_golden) {
  BMTS_EXPECT_EQ(printProgram(u"const answer = 40 + 2;"),
                 "Program\n"
                 "  VariableStmt const\n"
                 "    Declarator answer\n"
                 "      Init\n"
                 "        Binary +\n"
                 "          Number 40\n"
                 "          Number 2\n");
}

BMTS_TEST(AstPrinter, function_declaration_golden) {
  BMTS_EXPECT_EQ(printProgram(u"function add(a, b) { return a + b; }"),
                 "Program\n"
                 "  FunctionDecl add\n"
                 "    Param a\n"
                 "    Param b\n"
                 "    Body\n"
                 "      Block\n"
                 "        Return\n"
                 "          Argument\n"
                 "            Binary +\n"
                 "              Identifier a\n"
                 "              Identifier b\n");
}

BMTS_TEST(AstPrinter, string_escaping) {
  const std::string output = printProgram(u"x = \"a\\nb\\t\\\"c\\\\\";");
  BMTS_EXPECT_TRUE(contains(output, "String \"a\\nb\\t\\\"c\\\\\""));
}

BMTS_TEST(AstPrinter, integer_number_format) {
  const std::string output = printProgram(u"x = 1e21; y = 0.5;");
  BMTS_EXPECT_TRUE(contains(output, "Number 1e+21"));
  BMTS_EXPECT_TRUE(contains(output, "Number 0.5"));
}

BMTS_TEST(AstPrinter, class_members) {
  const std::string output = printProgram(
      u"class A { static create() {} get value() { return 1; } }");
  BMTS_EXPECT_TRUE(contains(output, "ClassDecl A"));
  BMTS_EXPECT_TRUE(contains(output, "Static Method"));
  BMTS_EXPECT_TRUE(contains(output, "Getter"));
}

BMTS_TEST(AstPrinter, template_literal) {
  const std::string output = printProgram(u"`hi ${name}!`;");
  BMTS_EXPECT_TRUE(contains(output, "Template"));
  BMTS_EXPECT_TRUE(contains(output, "Quasi \"hi \""));
  BMTS_EXPECT_TRUE(contains(output, "Substitution"));
  BMTS_EXPECT_TRUE(contains(output, "Identifier name"));
}

BMTS_TEST(AstPrinter, array_holes_and_object_shorthand) {
  const std::string output = printProgram(u"f([1, , 2], { x, m() {} });");
  BMTS_EXPECT_TRUE(contains(output, "Hole"));
  BMTS_EXPECT_TRUE(contains(output, "Shorthand x"));
  BMTS_EXPECT_TRUE(contains(output, "Method m"));
}

BMTS_TEST(AstPrinter, statements_roundtrip) {
  const std::string output = printProgram(
      u"let i = 0; while (i < 3) { i++; } try { f(); } catch (e) { g(); }");
  BMTS_EXPECT_TRUE(contains(output, "VariableStmt let"));
  BMTS_EXPECT_TRUE(contains(output, "While"));
  BMTS_EXPECT_TRUE(contains(output, "Update ++ postfix"));
  BMTS_EXPECT_TRUE(contains(output, "Catch e"));
}
