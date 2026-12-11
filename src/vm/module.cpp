#include "vm/module.h"

#include <utility>

#include "runtime/object.h"
#include "vm/vm.h"

namespace bmts {
namespace {

void defineExport(GcRecord* exports, std::u16string_view name, Value value) {
  Property property;
  property.value = std::move(value);
  property.enumerable = true;
  property.writable = true;
  property.configurable = true;
  exports->defineOwnProperty(std::u16string(name), std::move(property));
}

}  // namespace

bool defineModuleFunction(Vm& vm, GcRecord* exports, std::u16string_view name,
                          NativeFn function) {
  if (exports == nullptr || function == nullptr) {
    return false;
  }
  defineExport(exports, name, vm.makeNative(name, function));
  return true;
}

bool defineModuleValue(GcRecord* exports, std::u16string_view name, const Value& value) {
  if (exports == nullptr) {
    return false;
  }
  defineExport(exports, name, value);
  return true;
}

}  // namespace bmts
