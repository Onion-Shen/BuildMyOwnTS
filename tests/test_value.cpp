#include "harness.h"

#include <cmath>

#include "runtime/value.h"

namespace bmts {
namespace {

BMTS_TEST(Value, DefaultsToUndefined) {
  const Value value;
  BMTS_EXPECT_EQ(value.type(), ValueType::Undefined);
  BMTS_EXPECT_TRUE(value.isUndefined());
}

BMTS_TEST(Value, ExposesBasicTypes) {
  BMTS_EXPECT_EQ(Value::null().type(), ValueType::Null);
  BMTS_EXPECT_TRUE(Value::boolean(true).asBoolean());
  BMTS_EXPECT_FALSE(Value::boolean(false).asBoolean());
  BMTS_EXPECT_EQ(Value::number(1.5).asNumber(), 1.5);
  BMTS_EXPECT_EQ(Value::number(-0.0).type(), ValueType::Number);
}

BMTS_TEST(Value, StrictEqualsUsesNumberSemantics) {
  BMTS_EXPECT_FALSE(Value::number(std::nan("")).strictEquals(Value::number(std::nan(""))));
  BMTS_EXPECT_TRUE(Value::number(0.0).strictEquals(Value::number(-0.0)));
  BMTS_EXPECT_TRUE(Value::number(3.0).strictEquals(Value::number(3.0)));
}

BMTS_TEST(Value, SameValueDistinguishesSignedZero) {
  BMTS_EXPECT_TRUE(Value::number(std::nan("")).sameValue(Value::number(std::nan(""))));
  BMTS_EXPECT_FALSE(Value::number(0.0).sameValue(Value::number(-0.0)));
}

BMTS_TEST(Value, ComparesStringsByContent) {
  GcHeap heap;
  GcString* first = heap.make<GcString>(u"abc");
  GcString* second = heap.make<GcString>(u"abc");

  BMTS_EXPECT_TRUE(Value::string(first).strictEquals(Value::string(second)));
  BMTS_EXPECT_TRUE(Value::string(first).sameValue(Value::string(second)));
}

BMTS_TEST(Value, ComparesObjectsByIdentity) {
  GcHeap heap;
  GcObject* first = heap.make<GcString>(u"x");
  GcObject* second = heap.make<GcString>(u"y");

  BMTS_EXPECT_TRUE(Value::object(first).strictEquals(Value::object(first)));
  BMTS_EXPECT_FALSE(Value::object(first).strictEquals(Value::object(second)));
}

BMTS_TEST(Value, DifferentTypesAreNeverEqual) {
  BMTS_EXPECT_FALSE(Value::undefined().strictEquals(Value::null()));
  BMTS_EXPECT_FALSE(Value::boolean(true).strictEquals(Value::number(1)));
  BMTS_EXPECT_FALSE(Value::undefined().sameValue(Value::null()));
}

BMTS_TEST(GcString, ReportsLengthInCodeUnits) {
  GcHeap heap;
  GcString* text = heap.make<GcString>(u"A\U0001F600B");

  BMTS_EXPECT_EQ(text->length(), 4u);
  BMTS_EXPECT_EQ(text->codeUnitAt(1), u'\xD83D');
  BMTS_EXPECT_EQ(text->codePointAt(0), static_cast<char32_t>(u'A'));
  BMTS_EXPECT_EQ(text->codePointAt(1), static_cast<char32_t>(0x1F600));
}

}  // namespace
}  // namespace bmts
