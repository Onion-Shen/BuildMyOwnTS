#include "harness.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "runtime/utf16.h"

namespace bmts {
namespace {

BMTS_TEST(Utf16, DecodesAscii) {
  const Utf8DecodeResult result = decodeUtf8("hello");
  BMTS_EXPECT_EQ(result.text, u"hello");
  BMTS_EXPECT_TRUE(result.invalidOffsets.empty());
}

BMTS_TEST(Utf16, DecodesMultibyteSequences) {
  // é = U+00E9, 好 = U+597D, 😀 = U+1F600
  const Utf8DecodeResult result = decodeUtf8("caf\xC3\xA9 \xE5\xA5\xBD \xF0\x9F\x98\x80");
  BMTS_EXPECT_EQ(result.text, u"café 好 \U0001F600");
  BMTS_EXPECT_TRUE(result.invalidOffsets.empty());
}

BMTS_TEST(Utf16, PreservesNulCodeUnit) {
  const Utf8DecodeResult result = decodeUtf8(std::string_view("\0", 1));
  BMTS_ASSERT_EQ(result.text.size(), 1u);
  BMTS_EXPECT_EQ(result.text[0], u'\0');
  BMTS_EXPECT_TRUE(result.invalidOffsets.empty());
}

BMTS_TEST(Utf16, ReplacesInvalidLeadBytes) {
  const Utf8DecodeResult result = decodeUtf8("\xFF\xFE");
  BMTS_EXPECT_EQ(result.text, u"\uFFFD\uFFFD");
  BMTS_EXPECT_EQ(result.invalidOffsets, (std::vector<std::uint32_t>{0, 1}));
}

BMTS_TEST(Utf16, RejectsOverlongEncoding) {
  const Utf8DecodeResult result = decodeUtf8("\xC0\xAF");
  BMTS_EXPECT_EQ(result.text, u"\uFFFD\uFFFD");
  BMTS_EXPECT_EQ(result.invalidOffsets, (std::vector<std::uint32_t>{0, 1}));
}

BMTS_TEST(Utf16, RejectsUtf8EncodedSurrogates) {
  const Utf8DecodeResult result = decodeUtf8("\xED\xA0\x80");
  BMTS_EXPECT_EQ(result.text, u"\uFFFD\uFFFD\uFFFD");
  BMTS_EXPECT_EQ(result.invalidOffsets, (std::vector<std::uint32_t>{0, 1, 2}));
}

BMTS_TEST(Utf16, RejectsCodePointsAboveUnicodeMax) {
  const Utf8DecodeResult result = decodeUtf8("\xF4\x90\x80\x80");
  BMTS_EXPECT_EQ(result.text, u"\uFFFD\uFFFD\uFFFD\uFFFD");
  BMTS_EXPECT_EQ(result.invalidOffsets, (std::vector<std::uint32_t>{0, 1, 2, 3}));
}

BMTS_TEST(Utf16, ReplacesTruncatedSequenceOneByteAtATime) {
  const Utf8DecodeResult result = decodeUtf8("\xE4\xBD");
  BMTS_EXPECT_EQ(result.text, u"\uFFFD\uFFFD");
  BMTS_EXPECT_EQ(result.invalidOffsets, (std::vector<std::uint32_t>{0, 1}));
}

BMTS_TEST(Utf16, EncodesAsciiAndMultibyte) {
  BMTS_EXPECT_EQ(encodeUtf8(u"café 好 \U0001F600"), "caf\xC3\xA9 \xE5\xA5\xBD \xF0\x9F\x98\x80");
}

BMTS_TEST(Utf16, EncodesSurrogatePairAsFourBytes) {
  BMTS_EXPECT_EQ(encodeUtf8(u"\U0001F600"), "\xF0\x9F\x98\x80");
}

BMTS_TEST(Utf16, ReplacesLoneSurrogatesOnEncode) {
  std::u16string text;
  text.push_back(u'\xD800');
  text.push_back(u'A');

  std::uint32_t errors = 0;
  BMTS_EXPECT_EQ(encodeUtf8(text, &errors), "\xEF\xBF\xBD" "A");
  BMTS_EXPECT_EQ(errors, 1u);
}

BMTS_TEST(Utf16, RoundTripsValidText) {
  const std::u16string original = u"aé好\U0001F600z\u007F";
  const Utf8DecodeResult decoded = decodeUtf8(encodeUtf8(original));
  BMTS_EXPECT_EQ(decoded.text, original);
  BMTS_EXPECT_TRUE(decoded.invalidOffsets.empty());
}

}  // namespace
}  // namespace bmts
