#include "platform/static_modules.h"

#include <vector>

#include "vm/module.h"
#include "vm/vm.h"

namespace bmts {
namespace {

std::vector<const NativeModuleDescriptor*>& staticModules() {
  static std::vector<const NativeModuleDescriptor*> modules;
  return modules;
}

}  // namespace

void addStaticModule(const NativeModuleDescriptor* descriptor) {
  if (descriptor == nullptr) {
    return;
  }
  staticModules().push_back(descriptor);
}

bool registerStaticModules(Vm& vm, std::string* error) {
  for (const NativeModuleDescriptor* descriptor : staticModules()) {
    if (!vm.registerModule(*descriptor, error)) {
      return false;
    }
  }
  return true;
}

}  // namespace bmts
