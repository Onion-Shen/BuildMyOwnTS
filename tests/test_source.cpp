#include "harness.h"

#include <cstdint>
#include <string>
#include <vector>

#include "common/source.h"

namespace bmts {
namespace {

BMTS_TEST(SourceFile, CountsLinesWithLf) {
  const SourceFile source("t.ts", u"let a;\nlet b;\n");
  BMTS_EXPECT_EQ(source.lineCount(), 3u);
  BMTS_EXPECT_EQ(source.line(1), u"let a;");
  BMTS_EXPECT_EQ(source.line(2), u"let b;");
  BMTS_EXPECT_EQ(source.line(3), u"");
}

BMTS_TEST(SourceFile, TreatsCrLfAsOneTerminator) {
  const SourceFile source("t.ts", u"one\r\ntwo");
  BMTS_EXPECT_EQ(source.lineCount(), 2u);
  BMTS_EXPECT_EQ(source.line(1), u"one");
  BMTS_EXPECT_EQ(source.line(2), u"two");
  BMTS_EXPECT_EQ(source.lineSpan(1), (Span{0, 5}));
}

BMTS_TEST(SourceFile, TreatsCrAloneAsTerminator) {
  const SourceFile source("t.ts", u"a\rb");
  BMTS_EXPECT_EQ(source.lineCount(), 2u);
  BMTS_EXPECT_EQ(source.line(1), u"a");
  BMTS_EXPECT_EQ(source.line(2), u"b");
}

BMTS_TEST(SourceFile, SupportsUnicodeLineSeparators) {
  const SourceFile source("t.ts", u"a\u2028b\u2029c");
  BMTS_EXPECT_EQ(source.lineCount(), 3u);
  BMTS_EXPECT_EQ(source.line(1), u"a");
  BMTS_EXPECT_EQ(source.line(2), u"b");
  BMTS_EXPECT_EQ(source.line(3), u"c");
}

BMTS_TEST(SourceFile, ReportsLineAndColumn) {
  const SourceFile source("t.ts", u"let a;\nlet b;\r\nlet c;");
  BMTS_EXPECT_EQ(source.lineColumnAt(0), (SourceFile::LineColumn{1, 1}));
  BMTS_EXPECT_EQ(source.lineColumnAt(6), (SourceFile::LineColumn{1, 7}));
  BMTS_EXPECT_EQ(source.lineColumnAt(7), (SourceFile::LineColumn{2, 1}));
  BMTS_EXPECT_EQ(source.lineColumnAt(13), (SourceFile::LineColumn{2, 7}));
  BMTS_EXPECT_EQ(source.lineColumnAt(15), (SourceFile::LineColumn{3, 1}));
}

BMTS_TEST(SourceFile, ClampsOutOfRangeOffsets) {
  const SourceFile source("t.ts", u"ab");
  BMTS_EXPECT_EQ(source.lineColumnAt(99), (SourceFile::LineColumn{1, 3}));
}

BMTS_TEST(SourceFile, FromUtf8RecordsInvalidOffsets) {
  std::vector<std::uint32_t> invalid;
  const SourceFile source = SourceFile::fromUtf8("t.ts", "a\xFFz", &invalid);
  BMTS_EXPECT_EQ(source.text(), u"a\uFFFDz");
  BMTS_EXPECT_EQ(invalid, (std::vector<std::uint32_t>{1}));
}

}  // namespace
}  // namespace bmts
