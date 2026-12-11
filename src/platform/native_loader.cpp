#include "platform/native_loader.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "vm/module.h"
#include "vm/vm.h"

// 平台差异只出现在这个文件：解释器核心与 VM 从不直接接触 dlopen/LoadLibrary。
// iOS 连动态库符号查找都不可用，只能走 platform/static_modules.h 的静态表。

#if defined(BMTS_PLATFORM_IOS)

namespace bmts {

bool loadNativeModule(Vm&, const std::string&, std::string& error) {
  error = "dynamic module loading is unavailable on iOS; use BMTS_STATIC_NATIVE_MODULE";
  return false;
}

}  // namespace bmts

#elif defined(_WIN32)

#include <windows.h>

namespace bmts {
namespace {

using AbiFn = std::uint32_t (*)();
using DescriptorFn = const NativeModuleDescriptor* (*)();

std::vector<HMODULE>& loadedHandles() {
  static std::vector<HMODULE> handles;
  return handles;
}

template <typename Fn>
Fn loadSymbol(HMODULE handle, const char* name) {
  return reinterpret_cast<Fn>(GetProcAddress(handle, name));
}

bool reject(std::string& error, HMODULE handle, std::string message) {
  if (handle != nullptr) {
    FreeLibrary(handle);
  }
  error = std::move(message);
  return false;
}

}  // namespace

bool loadNativeModule(Vm& vm, const std::string& path, std::string& error) {
  HMODULE handle = LoadLibraryA(path.c_str());
  if (handle == nullptr) {
    error = "LoadLibrary failed with error " + std::to_string(GetLastError());
    return false;
  }
  const AbiFn abi = loadSymbol<AbiFn>(handle, "bmts_native_module_abi");
  if (abi == nullptr) {
    return reject(error, handle, "missing symbol bmts_native_module_abi");
  }
  const std::uint32_t version = abi();
  if (version != kNativeModuleAbiVersion) {
    return reject(error, handle,
                  "module ABI " + std::to_string(version) + " does not match host ABI " +
                      std::to_string(kNativeModuleAbiVersion));
  }
  const DescriptorFn descriptorFn = loadSymbol<DescriptorFn>(handle, "bmts_native_module");
  if (descriptorFn == nullptr) {
    return reject(error, handle, "missing symbol bmts_native_module");
  }
  const NativeModuleDescriptor* descriptor = descriptorFn();
  if (descriptor == nullptr || descriptor->name == nullptr ||
      (descriptor->init == nullptr && descriptor->install == nullptr)) {
    return reject(error, handle, "invalid module descriptor");
  }
  std::string registrationError;
  if (!vm.registerModule(*descriptor, &registrationError)) {
    // install 可能已经定义了指向本模块代码的全局；此时不能卸载，否则
    // 进程里会留下悬空函数指针。启动失败后由宿主中止执行。
    loadedHandles().push_back(handle);
    error = std::move(registrationError);
    return false;
  }
  loadedHandles().push_back(handle);
  return true;
}

}  // namespace bmts

#else

#include <dlfcn.h>

namespace bmts {
namespace {

using AbiFn = std::uint32_t (*)();
using DescriptorFn = const NativeModuleDescriptor* (*)();

std::vector<void*>& loadedHandles() {
  static std::vector<void*> handles;
  return handles;
}

template <typename Fn>
Fn loadSymbol(void* handle, const char* name) {
  return reinterpret_cast<Fn>(dlsym(handle, name));
}

bool reject(std::string& error, void* handle, std::string message) {
  if (handle != nullptr) {
    dlclose(handle);
  }
  error = std::move(message);
  return false;
}

}  // namespace

bool loadNativeModule(Vm& vm, const std::string& path, std::string& error) {
  dlerror();  // 清掉之前遗留的错误状态
  void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (handle == nullptr) {
    const char* message = dlerror();
    error = message != nullptr ? message : "dlopen failed";
    return false;
  }
  const AbiFn abi = loadSymbol<AbiFn>(handle, "bmts_native_module_abi");
  if (abi == nullptr) {
    return reject(error, handle, "missing symbol bmts_native_module_abi");
  }
  const std::uint32_t version = abi();
  if (version != kNativeModuleAbiVersion) {
    return reject(error, handle,
                  "module ABI " + std::to_string(version) + " does not match host ABI " +
                      std::to_string(kNativeModuleAbiVersion));
  }
  const DescriptorFn descriptorFn = loadSymbol<DescriptorFn>(handle, "bmts_native_module");
  if (descriptorFn == nullptr) {
    return reject(error, handle, "missing symbol bmts_native_module");
  }
  const NativeModuleDescriptor* descriptor = descriptorFn();
  if (descriptor == nullptr || descriptor->name == nullptr ||
      (descriptor->init == nullptr && descriptor->install == nullptr)) {
    return reject(error, handle, "invalid module descriptor");
  }
  std::string registrationError;
  if (!vm.registerModule(*descriptor, &registrationError)) {
    // 与 Windows 分支同理：install 可能已经留下指向模块代码的全局引用。
    loadedHandles().push_back(handle);
    error = std::move(registrationError);
    return false;
  }
  loadedHandles().push_back(handle);
  return true;
}

}  // namespace bmts

#endif
