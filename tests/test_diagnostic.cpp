#include "harness.h"

#include <string>

#include "common/diagnostic.h"
#include "common/source.h"

namespace bmts {
namespace {

BMTS_TEST(Diagnostic, RendersCaretUnderSpan) {
  const SourceFile source("test.ts", u"let x = ;\n");
  const Diagnostic diagnostic{Severity::Error, "expected expression", Span{8, 9}};

  const std::string expected = "error: expected expression\n"
                               " --> test.ts:1:9\n"
                               "  |\n"
                               "1 | let x = ;\n"
                               "  | " +
                               std::string(8, ' ') + "^\n";
  BMTS_EXPECT_EQ(diagnostic.render(source), expected);
}

BMTS_TEST(Diagnostic, AlignsMultiDigitLineNumbers) {
  std::u16string text;
  for (int line = 0; line < 9; ++line) {
    text += u"line\n";
  }
  text += u"bad;\n";

  const SourceFile source("t.ts", text);
  const Diagnostic diagnostic{Severity::Warning, "careful", Span{45, 48}};

  const std::string expected = "warning: careful\n"
                               " --> t.ts:10:1\n"
                               "   |\n"
                               "10 | bad;\n"
                               "   | ^^^\n";
  BMTS_EXPECT_EQ(diagnostic.render(source), expected);
}

BMTS_TEST(Diagnostic, ClampsSpanToLineEnd) {
  const SourceFile source("t.ts", u"ab\ncd");
  const Diagnostic diagnostic{Severity::Error, "boom", Span{1, 99}};

  const std::string rendered = diagnostic.render(source);
  BMTS_EXPECT_NE(rendered.find("  |  ^\n"), std::string::npos);
}

}  // namespace
}  // namespace bmts
