#include "harness.h"

#include "runtime/gc.h"
#include "runtime/object.h"
#include "runtime/string.h"

namespace bmts {
namespace {

class StringRoot final : public GcRoot {
 public:
  explicit StringRoot(GcString* value) : text(value) {}

  void trace(GcVisitor& visitor) const override {
    if (text != nullptr) {
      visitor.visit(text);
    }
  }

  GcString* text;
};

class RecordRoot final : public GcRoot {
 public:
  explicit RecordRoot(GcRecord* value) : record(value) {}

  void trace(GcVisitor& visitor) const override {
    if (record != nullptr) {
      visitor.visit(record);
    }
  }

  GcRecord* record;
};

BMTS_TEST(GcHeap, VisitorRootsKeepObjectsAlive) {
  GcHeap heap;
  StringRoot root(heap.make<GcString>(u"kept"));
  heap.addRoot(&root);
  heap.make<GcString>(u"garbage");

  heap.collect();
  BMTS_EXPECT_EQ(heap.objectCount(), 1u);

  root.text = nullptr;
  heap.collect();
  BMTS_EXPECT_EQ(heap.objectCount(), 0u);
  heap.removeRoot(&root);
}

BMTS_TEST(GcHeap, TracksAllocations) {
  GcHeap heap;
  BMTS_EXPECT_EQ(heap.objectCount(), 0u);

  GcObject* first = heap.make<GcString>(u"a");
  GcObject* second = heap.make<GcString>(u"b");

  BMTS_EXPECT_NE(first, second);
  BMTS_EXPECT_EQ(heap.objectCount(), 2u);
}

BMTS_TEST(GcHeap, KeepsReachableObjects) {
  GcHeap heap;
  GcObject* root = heap.make<GcString>(u"kept");
  heap.addRoot(&root);
  heap.make<GcString>(u"garbage");

  heap.collect();

  BMTS_EXPECT_EQ(heap.objectCount(), 1u);
  auto* text = dynamic_cast<GcString*>(root);
  BMTS_ASSERT_NE(text, nullptr);
  BMTS_EXPECT_TRUE(text->equals(u"kept"));
}

BMTS_TEST(GcHeap, FreesUnrootedObjects) {
  GcHeap heap;
  GcObject* root = heap.make<GcString>(u"kept");
  heap.addRoot(&root);

  heap.collect();
  BMTS_EXPECT_EQ(heap.objectCount(), 1u);

  heap.removeRoot(&root);
  root = nullptr;
  heap.collect();
  BMTS_EXPECT_EQ(heap.objectCount(), 0u);
}

BMTS_TEST(GcHeap, IgnoresNullRootSlots) {
  GcHeap heap;
  GcObject* slot = nullptr;
  heap.addRoot(&slot);
  heap.make<GcString>(u"garbage");

  heap.collect();

  BMTS_EXPECT_EQ(heap.objectCount(), 0u);
}

BMTS_TEST(GcHeap, KeepsObjectsWhileAnyRootReferencesThem) {
  GcHeap heap;
  GcObject* object = heap.make<GcString>(u"shared");
  GcObject* first = object;
  GcObject* second = object;
  heap.addRoot(&first);
  heap.addRoot(&second);

  heap.removeRoot(&first);
  heap.collect();
  BMTS_EXPECT_EQ(heap.objectCount(), 1u);

  heap.removeRoot(&second);
  second = nullptr;
  heap.collect();
  BMTS_EXPECT_EQ(heap.objectCount(), 0u);
}

BMTS_TEST(GcHeap, CollectIsIdempotent) {
  GcHeap heap;
  GcObject* root = heap.make<GcString>(u"kept");
  heap.addRoot(&root);

  heap.collect();
  heap.collect();
  heap.collect();

  BMTS_EXPECT_EQ(heap.objectCount(), 1u);
}

BMTS_TEST(GcHeap, TracesObjectGraph) {
  GcHeap heap;
  auto* prototype = heap.make<GcRecord>();
  auto* record = heap.make<GcRecord>(prototype);
  auto* text = heap.make<GcString>(u"value");
  auto* array = heap.make<GcArray>();
  auto* item = heap.make<GcString>(u"item");
  array->append(Value::string(item));

  Property textProperty;
  textProperty.value = Value::string(text);
  record->defineOwnProperty(u"text", textProperty);
  Property itemsProperty;
  itemsProperty.value = Value::object(array);
  record->defineOwnProperty(u"items", itemsProperty);

  RecordRoot root(record);
  heap.addRoot(&root);
  heap.collect();

  BMTS_EXPECT_EQ(heap.objectCount(), 5u);
  BMTS_EXPECT_TRUE(text->equals(u"value"));
  BMTS_EXPECT_TRUE(item->equals(u"item"));
  BMTS_EXPECT_TRUE(record->prototype() == prototype);

  heap.removeRoot(&root);
  heap.collect();
  BMTS_EXPECT_EQ(heap.objectCount(), 0u);
}


BMTS_TEST(GcHeap, AutoCollectPolicyUsesThresholds) {
  GcHeap heap;
  heap.setAutoCollectThreshold(3);
  BMTS_EXPECT_FALSE(heap.shouldCollect());

  GcObject* first = heap.make<GcString>(u"a");
  GcObject* second = heap.make<GcString>(u"b");
  BMTS_EXPECT_FALSE(heap.shouldCollect());
  GcObject* third = heap.make<GcString>(u"c");
  BMTS_EXPECT_TRUE(heap.shouldCollect());

  heap.addRoot(&first);
  heap.addRoot(&second);
  heap.addRoot(&third);
  heap.collect();
  BMTS_EXPECT_EQ(heap.objectCount(), 3u);
  BMTS_EXPECT_EQ(heap.collectionCount(), 1u);
  // 阈值提升到 max(3, 存活 3 * 2) = 6。
  BMTS_EXPECT_FALSE(heap.shouldCollect());
  heap.make<GcString>(u"d");
  heap.make<GcString>(u"e");
  heap.make<GcString>(u"f");
  BMTS_EXPECT_TRUE(heap.shouldCollect());

  heap.removeRoot(&first);
  heap.removeRoot(&second);
  heap.removeRoot(&third);
  heap.collect();
  BMTS_EXPECT_EQ(heap.objectCount(), 0u);
  BMTS_EXPECT_FALSE(heap.shouldCollect());
}

BMTS_TEST(GcHeap, StressModeAlwaysRequestsCollection) {
  GcHeap heap;
  heap.setStressCollect(true);
  BMTS_EXPECT_TRUE(heap.shouldCollect());
  heap.collect();
  BMTS_EXPECT_EQ(heap.collectionCount(), 1u);
  BMTS_EXPECT_TRUE(heap.shouldCollect());

  heap.setStressCollect(false);
  heap.setAutoCollectThreshold(0);
  BMTS_EXPECT_FALSE(heap.shouldCollect());
}

}  // namespace
}  // namespace bmts
