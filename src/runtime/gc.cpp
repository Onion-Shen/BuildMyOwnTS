#include "runtime/gc.h"

#include <algorithm>
#include <cstddef>

namespace bmts {

void GcObject::trace(GcVisitor& /*visitor*/) const {
  // 叶子对象（字符串、数值包装等）没有指向其他 GC 对象的引用。
}

struct GcHeap::Marker final : GcVisitor {
  explicit Marker(GcHeap& heapRef) : heap(heapRef) {}

  void visit(GcObject* object) override { heap.markObject(object); }

  GcHeap& heap;
};

GcHeap::GcHeap() = default;

GcHeap::~GcHeap() {
  GcObject* object = objects_;
  while (object != nullptr) {
    GcObject* next = object->next_;
    delete object;
    object = next;
  }
}

void GcHeap::addRoot(GcObject** slot) {
  roots_.push_back(slot);
}

void GcHeap::removeRoot(GcObject** slot) {
  const auto it = std::find(roots_.begin(), roots_.end(), slot);
  if (it != roots_.end()) {
    roots_.erase(it);
  }
}

void GcHeap::addRoot(GcRoot* root) {
  rootObjects_.push_back(root);
}

void GcHeap::removeRoot(GcRoot* root) {
  const auto it = std::find(rootObjects_.begin(), rootObjects_.end(), root);
  if (it != rootObjects_.end()) {
    rootObjects_.erase(it);
  }
}

void GcHeap::setAutoCollectThreshold(std::size_t threshold) {
  baseThreshold_ = threshold;
  threshold_ = threshold;
}

void GcHeap::markObject(GcObject* object) {
  if (object == nullptr || object->marked_) {
    return;
  }
  object->marked_ = true;
  gray_.push_back(object);
}

void GcHeap::collect() {
  // 灰色栈复用上一轮的容量；标记阶段只入栈、不回退，弹出后再 trace 子节点。
  gray_.clear();
  Marker marker(*this);

  for (GcObject** slot : roots_) {
    markObject(*slot);
  }
  for (const GcRoot* root : rootObjects_) {
    root->trace(marker);
  }

  while (!gray_.empty()) {
    GcObject* object = gray_.back();
    gray_.pop_back();
    object->trace(marker);
  }

  sweep();
  ++collectionCount_;

  // 存活对象翻倍后再考虑下一次自动回收；基准阈值是下限。
  if (baseThreshold_ != 0) {
    const std::size_t doubled = objectCount_ * 2;
    threshold_ = doubled > baseThreshold_ ? doubled : baseThreshold_;
  }
}

void GcHeap::sweep() {
  GcObject** link = &objects_;
  std::size_t live = 0;
  while (*link != nullptr) {
    GcObject* object = *link;
    if (object->marked_) {
      object->marked_ = false;
      ++live;
      link = &object->next_;
    } else {
      *link = object->next_;
      delete object;
    }
  }
  objectCount_ = live;
}

}  // namespace bmts
