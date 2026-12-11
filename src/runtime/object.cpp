#include "runtime/object.h"

#include <algorithm>
#include <limits>

namespace bmts {
namespace {

void traceValue(GcVisitor& visitor, const Value& value) {
  if (value.isString()) {
    visitor.visit(value.asString());
  } else if (value.isObject()) {
    visitor.visit(value.asObject());
  }
}

}  // namespace

std::optional<Property> GcRecord::getOwnProperty(const std::u16string& key) const {
  for (const auto& entry : properties_) {
    if (entry.first == key) {
      return entry.second;
    }
  }
  return std::nullopt;
}

bool GcRecord::defineOwnProperty(const std::u16string& key, Property property) {
  for (auto& entry : properties_) {
    if (entry.first == key) {
      entry.second = std::move(property);
      return true;
    }
  }
  properties_.emplace_back(key, std::move(property));
  return true;
}

bool GcRecord::deleteOwnProperty(const std::u16string& key) {
  for (auto entry = properties_.begin(); entry != properties_.end(); ++entry) {
    if (entry->first != key) {
      continue;
    }
    if (!entry->second.configurable) {
      return false;
    }
    properties_.erase(entry);
    return true;
  }
  return true;
}

std::vector<std::u16string> GcRecord::ownEnumerableKeys() const {
  std::vector<std::u16string> keys;
  keys.reserve(properties_.size());
  for (const auto& entry : properties_) {
    if (entry.second.enumerable) {
      keys.push_back(entry.first);
    }
  }
  return keys;
}

std::optional<GcRecord::Lookup> GcRecord::lookupProperty(const std::u16string& key) const {
  for (const GcRecord* current = this; current != nullptr;
       current = current->prototype_) {
    const std::optional<Property> property = current->getOwnProperty(key);
    if (property.has_value()) {
      return Lookup{const_cast<GcRecord*>(current), *property};
    }
  }
  return std::nullopt;
}

bool GcRecord::hasProperty(const std::u16string& key) const {
  return lookupProperty(key).has_value();
}

void GcRecord::trace(GcVisitor& visitor) const {
  if (prototype_ != nullptr) {
    visitor.visit(prototype_);
  }
  for (const auto& entry : properties_) {
    traceValue(visitor, entry.second.value);
  }
}

bool GcArray::append(Value value) {
  if (elements_.size() >= kMaxArrayLength) {
    return false;
  }
  elements_.push_back(std::move(value));
  present_.push_back(true);
  return true;
}

bool GcArray::elide() {
  if (elements_.size() >= kMaxArrayLength) {
    return false;
  }
  elements_.push_back(Value::undefined());
  present_.push_back(false);
  return true;
}

bool GcArray::hasIndex(std::size_t index) const {
  return index < present_.size() && present_[index];
}

Value GcArray::at(std::size_t index) const {
  if (!hasIndex(index)) {
    return Value::undefined();
  }
  return elements_[index];
}

std::optional<Property> GcArray::getOwnProperty(const std::u16string& key) const {
  if (key == u"length") {
    Property length;
    length.value = Value::number(static_cast<double>(elements_.size()));
    length.enumerable = false;
    length.writable = true;
    length.configurable = false;
    return length;
  }
  std::uint32_t index = 0;
  if (parseArrayIndex(key, index)) {
    if (index >= elements_.size() || !present_[index]) {
      return std::nullopt;
    }
    Property element;
    element.value = elements_[index];
    return element;
  }
  return GcRecord::getOwnProperty(key);
}

bool GcArray::defineOwnProperty(const std::u16string& key, Property property) {
  if (key == u"length") {
    if (!property.value.isNumber()) {
      return false;
    }
    const double raw = property.value.asNumber();
    if (!(raw >= 0.0 && raw <= 4294967295.0) || raw != static_cast<double>(static_cast<std::uint32_t>(raw))) {
      return false;
    }
    const std::size_t length = static_cast<std::size_t>(raw);
    if (length > kMaxArrayLength) {
      return false;
    }
    elements_.resize(length, Value::undefined());
    present_.resize(length, false);
    return true;
  }
  std::uint32_t index = 0;
  if (parseArrayIndex(key, index)) {
    if (static_cast<std::size_t>(index) >= kMaxArrayLength) {
      return false;
    }
    if (static_cast<std::size_t>(index) >= elements_.size()) {
      elements_.resize(static_cast<std::size_t>(index) + 1, Value::undefined());
      present_.resize(static_cast<std::size_t>(index) + 1, false);
    }
    elements_[index] = std::move(property.value);
    present_[index] = true;
    return true;
  }
  return GcRecord::defineOwnProperty(key, std::move(property));
}

bool GcArray::deleteOwnProperty(const std::u16string& key) {
  if (key == u"length") {
    return false;
  }
  std::uint32_t index = 0;
  if (parseArrayIndex(key, index)) {
    if (index < elements_.size()) {
      elements_[index] = Value::undefined();
      present_[index] = false;
    }
    return true;
  }
  return GcRecord::deleteOwnProperty(key);
}

std::vector<std::u16string> GcArray::ownEnumerableKeys() const {
  std::vector<std::u16string> keys;
  keys.reserve(elements_.size() + properties_.size());
  for (std::size_t index = 0; index < elements_.size(); ++index) {
    if (present_[index]) {
      keys.push_back(arrayIndexKey(index));
    }
  }
  const std::vector<std::u16string> named = GcRecord::ownEnumerableKeys();
  keys.insert(keys.end(), named.begin(), named.end());
  return keys;
}

void GcArray::trace(GcVisitor& visitor) const {
  GcRecord::trace(visitor);
  for (const Value& value : elements_) {
    traceValue(visitor, value);
  }
}

bool parseArrayIndex(std::u16string_view key, std::uint32_t& out) {
  if (key.empty() || key.size() > 10) {
    return false;
  }
  if (key.size() > 1 && key.front() == u'0') {
    return false;
  }
  std::uint64_t value = 0;
  for (const char16_t unit : key) {
    if (unit < u'0' || unit > u'9') {
      return false;
    }
    value = value * 10 + static_cast<std::uint64_t>(unit - u'0');
    if (value > 4294967294ull) {
      return false;
    }
  }
  out = static_cast<std::uint32_t>(value);
  return true;
}

std::u16string arrayIndexKey(std::size_t index) {
  const std::string ascii = std::to_string(index);
  return std::u16string(ascii.begin(), ascii.end());
}

}  // namespace bmts
