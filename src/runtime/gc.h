#pragma once

#include <cstddef>
#include <type_traits>
#include <utility>
#include <vector>

namespace bmts {

class GcHeap;
class GcObject;

// 标记阶段使用的访问者。实现必须只做标记，不得在回收过程中分配 GC 对象。
class GcVisitor {
 public:
  GcVisitor() = default;
  GcVisitor(const GcVisitor&) = delete;
  GcVisitor& operator=(const GcVisitor&) = delete;
  virtual ~GcVisitor() = default;

  virtual void visit(GcObject* object) = 0;
};

// 所有堆对象的基类。tracing GC 要求每个对象能报告自己持有的 GC 指针；
// 字符串等叶子对象继承默认的空实现。
class GcObject {
 public:
  GcObject() = default;
  GcObject(const GcObject&) = delete;
  GcObject& operator=(const GcObject&) = delete;
  virtual ~GcObject() = default;

  virtual void trace(GcVisitor& visitor) const;

 private:
  friend class GcHeap;

  bool marked_ = false;
  GcObject* next_ = nullptr;
};

// 以访问者方式报告根的接口。VM 的栈与常量池里存的是 Value 而不是裸
// GcObject*，无法用 addRoot(slot) 注册，因此提供一个 trace 回调，由持有者
// 决定哪些字段是 GC 指针。
class GcRoot {
 public:
  GcRoot() = default;
  GcRoot(const GcRoot&) = delete;
  GcRoot& operator=(const GcRoot&) = delete;
  virtual ~GcRoot() = default;

  virtual void trace(GcVisitor& visitor) const = 0;
};

// Stop-the-world 精确标记-清除堆。
//
// 根集有两种注册方式：addRoot(slot) 适合长期存在的单个槽位；
// addRoot(root) 适合 VM 这类需要遍历整片 Value 区域的持有者。
//
// 自动回收由外部「安全点」驱动：VM 只在指令边界、且没有原生函数持有
// 未入根集的 C++ 局部 Value 时调用 shouldCollect()/collect()。
class GcHeap {
 public:
  // 默认阈值兼顾教学程序：内置库安装后约 90 个对象，正常小脚本不会触发。
  static constexpr std::size_t kDefaultThreshold = 4096;

  GcHeap();
  ~GcHeap();

  GcHeap(const GcHeap&) = delete;
  GcHeap& operator=(const GcHeap&) = delete;

  template <typename T, typename... Args>
  T* make(Args&&... args) {
    static_assert(std::is_base_of_v<GcObject, T>, "GC objects must derive from bmts::GcObject");
    T* object = new T(std::forward<Args>(args)...);
    object->next_ = objects_;
    objects_ = object;
    ++objectCount_;
    return object;
  }

  // slot 必须指向一个生命周期长于注册关系的 GC 指针（如 VM 栈槽、局部变量）。
  // slot 的内容可以为 nullptr，标记阶段会跳过。
  void addRoot(GcObject** slot);
  void removeRoot(GcObject** slot);

  // root 必须长于注册关系；标记阶段调用 root->trace(visitor)。
  void addRoot(GcRoot* root);
  void removeRoot(GcRoot* root);

  // 精确标记-清除：标记所有从根可达的对象，然后释放其余对象。
  // 灰色栈是堆的成员，容量跨回收保留，稳态回收不分配内存。
  void collect();

  [[nodiscard]] std::size_t objectCount() const { return objectCount_; }
  [[nodiscard]] std::size_t collectionCount() const { return collectionCount_; }

  // 自动回收策略：对象数达到阈值后 shouldCollect() 返回 true。
  // 每次 collect() 后阈值提升到 max(基准, 存活数 * 2)，避免刚回收就再次触发。
  // threshold == 0 关闭自动回收（显式 collect() 仍可用）。
  void setAutoCollectThreshold(std::size_t threshold);

  // 压力模式：每次安全点都回收，用于测试根集覆盖与「越收越挂」类 bug。
  void setStressCollect(bool enabled) { stressCollect_ = enabled; }

  [[nodiscard]] bool shouldCollect() const {
    return stressCollect_ || (threshold_ != 0 && objectCount_ >= threshold_);
  }

 private:
  struct Marker;

  void markObject(GcObject* object);
  void sweep();

  GcObject* objects_ = nullptr;
  std::vector<GcObject**> roots_;
  std::vector<GcRoot*> rootObjects_;
  std::size_t objectCount_ = 0;
  std::size_t collectionCount_ = 0;

  std::vector<GcObject*> gray_;  // 显式灰色栈，跨回收复用
  std::size_t baseThreshold_ = kDefaultThreshold;
  std::size_t threshold_ = kDefaultThreshold;
  bool stressCollect_ = false;
};

}  // namespace bmts
