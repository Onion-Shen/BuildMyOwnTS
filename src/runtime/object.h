#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "runtime/gc.h"
#include "runtime/value.h"

namespace bmts {

// M6 的数据属性。访问器（get/set）留给后续里程碑，编译器会对它们给出诊断。
struct Property {
  Value value = Value::undefined();
  bool enumerable = true;
  bool writable = true;
  bool configurable = true;
};

// 普通对象：一条原型链 + 按插入顺序保存的自有属性。属性数量通常很小，
// 线性查找换来确定性的枚举顺序和更直观的教学实现。
class GcRecord : public GcObject {
 public:
  GcRecord() = default;
  explicit GcRecord(GcRecord* prototype) : prototype_(prototype) {}

  GcRecord(const GcRecord&) = delete;
  GcRecord& operator=(const GcRecord&) = delete;

  [[nodiscard]] GcRecord* prototype() const { return prototype_; }
  // 只有类继承（extends）需要改写原型链；其余场景在构造时固定。
  void setPrototype(GcRecord* prototype) { prototype_ = prototype; }

  [[nodiscard]] virtual std::optional<Property> getOwnProperty(
      const std::u16string& key) const;
  virtual bool defineOwnProperty(const std::u16string& key, Property property);
  virtual bool deleteOwnProperty(const std::u16string& key);
  [[nodiscard]] virtual std::vector<std::u16string> ownEnumerableKeys() const;

  struct Lookup {
    GcRecord* owner = nullptr;
    Property property;
  };

  // 沿原型链查找；找不到返回空。
  [[nodiscard]] std::optional<Lookup> lookupProperty(const std::u16string& key) const;
  [[nodiscard]] bool hasProperty(const std::u16string& key) const;

  void trace(GcVisitor& visitor) const override;

 protected:
  std::vector<std::pair<std::u16string, Property>> properties_;

 private:
  GcRecord* prototype_ = nullptr;
};

// 数组：稠密存储 + present 位图记录空洞（[, 1] 的第一个下标不存在）。
// 额外命名属性仍存放在基类的属性表里。
class GcArray final : public GcRecord {
 public:
  GcArray() = default;
  explicit GcArray(GcRecord* prototype) : GcRecord(prototype) {}

  bool append(Value value);
  bool elide();

  [[nodiscard]] std::size_t length() const { return elements_.size(); }
  [[nodiscard]] bool hasIndex(std::size_t index) const;
  [[nodiscard]] Value at(std::size_t index) const;

  [[nodiscard]] std::optional<Property> getOwnProperty(
      const std::u16string& key) const override;
  bool defineOwnProperty(const std::u16string& key, Property property) override;
  bool deleteOwnProperty(const std::u16string& key) override;
  [[nodiscard]] std::vector<std::u16string> ownEnumerableKeys() const override;

  void trace(GcVisitor& visitor) const override;

 private:
  std::vector<Value> elements_;
  std::vector<bool> present_;
};

// 数组使用稠密存储；上限防止 `a.length = 2**32-1` 直接耗尽内存。
inline constexpr std::size_t kMaxArrayLength = 1u << 24;

// 规范数组下标："0" 或 [1-9][0-9]*，且小于 2^32 - 1。
[[nodiscard]] bool parseArrayIndex(std::u16string_view key, std::uint32_t& out);
[[nodiscard]] std::u16string arrayIndexKey(std::size_t index);

}  // namespace bmts
