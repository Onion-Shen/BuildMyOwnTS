#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "bytecode/compiler.h"
#include "vm/module.h"

namespace bmts {

// 入口文件（CLI 直接执行的文件）的模块模式：
//   .mjs/.mts → ESM；.cjs/.cts → CommonJS；
//   其余看最近的 package.json "type"，但默认保持 Script，
//   只有出现顶层 import/export 时才启用 ESM（hasModuleSyntax）。
ModuleMode moduleModeForEntry(const std::string& path, bool hasModuleSyntax);

// 被导入模块的模式：不会是 Script。
//   .mjs/.mts → ESM；.cjs/.cts → CommonJS；
//   .js → package.json "type":"module" 时 ESM，否则 CommonJS；
//   .ts → 同上，但缺少 package.json 时默认 ESM（TS 源文件通常使用模块语法）。
ModuleMode moduleModeForImport(const std::string& path);

// 程序体里是否出现顶层 import/export（入口文件用它在 Script 与 ESM 间选择）。
bool programHasModuleSyntax(const Program& program);

// 宿主侧源码模块加载器：相对/绝对路径、node_modules、scoped 包、
// package.json 的 exports/module/main，以及 ESM/CommonJS 互操作。
// 模块缓存按规范化绝对路径去重；循环依赖返回部分导出。
class ModuleLoader final : public ModuleHost {
 public:
  ModuleLoader() = default;

  bool loadModule(Vm& vm, std::u16string_view specifier, std::string_view referrer,
                  ModuleLoadMode mode, Value& result) override;

  // 解析裸说明符时入口文件所在目录作为查找起点（CLI 在编译入口前设置）。
  void setEntryPath(std::string path) { entryPath_ = std::move(path); }

 private:
  struct Entry {
    bool esm = false;
    bool loading = true;
    BytecodeModule* module = nullptr;
    Value namespaceValue = Value::undefined();  // ESM 命名空间（或 CJS 包装）
    Value moduleObject = Value::undefined();   // CommonJS module 对象
  };

  std::optional<std::string> resolve(std::string_view specifier,
                                     std::string_view referrer,
                                     ModuleLoadMode mode) const;
  BytecodeModule* compileFile(Vm& vm, const std::string& path, ModuleMode mode,
                              std::string& error);
  bool throwModuleError(Vm& vm, std::u16string_view name, const std::string& message);
  bool throwLoadError(Vm& vm, std::string_view specifier, std::string_view referrer,
                      const std::string& message);

  std::unordered_map<std::string, Entry> cache_;
  std::vector<std::unique_ptr<BytecodeModule>> modules_;
  std::string entryPath_;
};

}  // namespace bmts
