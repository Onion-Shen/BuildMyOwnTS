#include "platform/module_loader.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

#include "common/source.h"
#include "platform/json_lite.h"
#include "runtime/object.h"
#include "runtime/utf16.h"
#include "syntax/lexer.h"
#include "syntax/parser.h"
#include "vm/vm.h"

namespace bmts {
namespace {

namespace fs = std::filesystem;

constexpr std::string_view kModuleExtensions[] = {".ts", ".js", ".mjs",
                                                   ".cjs", ".mts", ".cts"};

std::string lowercase(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return text;
}

std::string extensionOf(const fs::path& path) {
  return lowercase(path.extension().string());
}

std::optional<std::string> readText(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return std::nullopt;
  }
  return std::string(std::istreambuf_iterator<char>(input),
                     std::istreambuf_iterator<char>());
}

std::optional<jsonlite::Value> readPackageJson(const fs::path& directory) {
  const std::optional<std::string> text = readText(directory / "package.json");
  if (!text.has_value()) {
    return std::nullopt;
  }
  return jsonlite::Value::parse(*text);
}

std::string nearestPackageType(const fs::path& file) {
  fs::path directory = file.parent_path();
  for (;;) {
    if (const std::optional<jsonlite::Value> package = readPackageJson(directory);
        package.has_value()) {
      if (const jsonlite::Value* type = package->find("type");
          type != nullptr && type->isString()) {
        return type->text;
      }
      return {};
    }
    if (!directory.has_parent_path() || directory.parent_path() == directory) {
      return {};
    }
    directory = directory.parent_path();
  }
}

std::optional<std::string> canonicalString(const fs::path& path) {
  std::error_code error;
  const fs::path canonical = fs::weakly_canonical(path, error);
  return (error ? path : canonical).string();
}

bool isRegularFile(const fs::path& path) {
  std::error_code error;
  return fs::is_regular_file(path, error);
}

bool isDirectory(const fs::path& path) {
  std::error_code error;
  return fs::is_directory(path, error);
}

// exports 条件对象：按 import/require 语义挑一个字符串目标。
std::optional<std::string> selectConditions(const jsonlite::Value& value,
                                            ModuleLoadMode mode) {
  if (value.isString()) {
    return value.text;
  }
  if (value.isArray()) {
    for (const jsonlite::Value& item : value.items) {
      if (std::optional<std::string> target = selectConditions(item, mode)) {
        return target;
      }
    }
    return std::nullopt;
  }
  if (!value.isObject()) {
    return std::nullopt;
  }
  const std::array<std::string_view, 3> conditions =
      mode == ModuleLoadMode::Import
          ? std::array<std::string_view, 3>{"import", "node", "default"}
          : std::array<std::string_view, 3>{"require", "node", "default"};
  for (const std::string_view key : conditions) {
    const jsonlite::Value* member = value.find(key);
    if (member == nullptr) {
      continue;
    }
    if (std::optional<std::string> target = selectConditions(*member, mode)) {
      return target;
    }
  }
  return std::nullopt;
}

std::optional<std::string> findExportTarget(const jsonlite::Value& exports,
                                           std::string_view subpath,
                                           ModuleLoadMode mode) {
  if (exports.isString() || exports.isArray()) {
    return subpath == "." ? selectConditions(exports, mode) : std::nullopt;
  }
  if (!exports.isObject()) {
    return std::nullopt;
  }
  const bool hasSubpaths = std::any_of(
      exports.members.begin(), exports.members.end(),
      [](const auto& member) { return member.first.starts_with('.'); });
  if (!hasSubpaths) {
    return subpath == "." ? selectConditions(exports, mode) : std::nullopt;
  }
  if (const jsonlite::Value* exact = exports.find(std::string(subpath))) {
    if (std::optional<std::string> target = selectConditions(*exact, mode)) {
      return target;
    }
  }
  // 简单通配："./*" 这类子路径映射。目标里的 '*' 替换为实际匹配段。
  for (const auto& [key, value] : exports.members) {
    const std::size_t star = key.find('*');
    if (key.empty() || key[0] != '.' || star == std::string::npos) {
      continue;
    }
    const std::string_view prefix(key.data(), star);
    const std::string_view suffix(key.data() + star + 1, key.size() - star - 1);
    if (subpath.size() < prefix.size() + suffix.size() ||
        !subpath.starts_with(prefix) || !subpath.ends_with(suffix)) {
      continue;
    }
    const std::string match(
        subpath.substr(prefix.size(),
                       subpath.size() - prefix.size() - suffix.size()));
    std::optional<std::string> target = selectConditions(value, mode);
    if (!target.has_value()) {
      continue;
    }
    if (const std::size_t position = target->find('*');
        position != std::string::npos) {
      target->replace(position, 1, match);
    }
    return target;
  }
  return std::nullopt;
}

std::optional<std::string> resolvePath(const fs::path& candidate, ModuleLoadMode mode);

std::optional<std::string> resolveAsDirectory(const fs::path& directory,
                                              ModuleLoadMode mode) {
  if (const std::optional<jsonlite::Value> package =
          readPackageJson(directory);
      package.has_value()) {
    if (const jsonlite::Value* exports = package->find("exports");
        exports != nullptr) {
      if (std::optional<std::string> target =
              findExportTarget(*exports, ".", mode)) {
        if (std::optional<std::string> resolved =
                resolvePath(directory / *target, mode)) {
          return resolved;
        }
      }
    }
    if (mode == ModuleLoadMode::Import) {
      if (const jsonlite::Value* moduleEntry = package->find("module");
          moduleEntry != nullptr && moduleEntry->isString()) {
        if (std::optional<std::string> resolved =
                resolvePath(directory / moduleEntry->text, mode)) {
          return resolved;
        }
      }
    }
    if (const jsonlite::Value* main = package->find("main");
        main != nullptr && main->isString()) {
      if (std::optional<std::string> resolved =
              resolvePath(directory / main->text, mode)) {
        return resolved;
      }
    }
  }
  return resolvePath(directory / "index", mode);
}

std::optional<std::string> resolvePath(const fs::path& candidate,
                                       ModuleLoadMode mode) {
  if (isRegularFile(candidate)) {
    return canonicalString(candidate);
  }
  if (!candidate.has_extension()) {
    for (const std::string_view extension : kModuleExtensions) {
      fs::path withExtension = candidate;
      withExtension += extension;
      if (isRegularFile(withExtension)) {
        return canonicalString(withExtension);
      }
    }
  }
  if (isDirectory(candidate)) {
    return resolveAsDirectory(candidate, mode);
  }
  return std::nullopt;
}

std::optional<std::string> resolvePackage(const fs::path& directory,
                                          std::string_view subpath,
                                          ModuleLoadMode mode) {
  if (const std::optional<jsonlite::Value> package = readPackageJson(directory);
      package.has_value()) {
    if (const jsonlite::Value* exports = package->find("exports");
        exports != nullptr) {
      if (std::optional<std::string> target =
              findExportTarget(*exports, subpath, mode)) {
        if (std::optional<std::string> resolved =
                resolvePath(directory / *target, mode)) {
          return resolved;
        }
      }
    }
    if (subpath == ".") {
      return resolveAsDirectory(directory, mode);
    }
    return resolvePath(directory / std::string(subpath.substr(2)), mode);
  }
  if (subpath == ".") {
    return resolveAsDirectory(directory, mode);
  }
  return resolvePath(directory / std::string(subpath.substr(2)), mode);
}

void splitBareSpecifier(std::string_view specifier, std::string& package,
                        std::string& subpath) {
  subpath = ".";
  if (specifier.starts_with('@')) {
    const std::size_t first = specifier.find('/');
    const std::size_t second =
        first == std::string_view::npos
            ? std::string_view::npos
            : specifier.find('/', first + 1);
    package = std::string(second == std::string_view::npos
                              ? specifier
                              : specifier.substr(0, second));
    if (second != std::string_view::npos) {
      subpath = "." + std::string(specifier.substr(second));
    }
    return;
  }
  const std::size_t slash = specifier.find('/');
  package = std::string(slash == std::string_view::npos
                            ? specifier
                            : specifier.substr(0, slash));
  if (slash != std::string_view::npos) {
    subpath = "." + std::string(specifier.substr(slash));
  }
}

}  // namespace

ModuleMode moduleModeForEntry(const std::string& path, bool hasModuleSyntax) {
  const std::string extension = extensionOf(fs::path(path));
  if (extension == ".mjs" || extension == ".mts") {
    return ModuleMode::Esm;
  }
  if (extension == ".cjs" || extension == ".cts") {
    return ModuleMode::CommonJs;
  }
  const std::string type = nearestPackageType(fs::path(path));
  if (type == "module") {
    return ModuleMode::Esm;
  }
  if (type == "commonjs") {
    return ModuleMode::CommonJs;
  }
  return hasModuleSyntax ? ModuleMode::Esm : ModuleMode::Script;
}

bool programHasModuleSyntax(const Program& program) {
  return std::any_of(program.body.begin(), program.body.end(),
                     [](const StmtPtr& stmt) {
                       if (!stmt) {
                         return false;
                       }
                       return stmt->kind == StmtKind::Import ||
                              stmt->kind == StmtKind::ExportNamed ||
                              stmt->kind == StmtKind::ExportDefault ||
                              stmt->kind == StmtKind::ExportAll;
                     });
}

ModuleMode moduleModeForImport(const std::string& path) {
  const fs::path filePath(path);
  const std::string extension = extensionOf(filePath);
  if (extension == ".mjs" || extension == ".mts") {
    return ModuleMode::Esm;
  }
  if (extension == ".cjs" || extension == ".cts") {
    return ModuleMode::CommonJs;
  }
  const std::string type = nearestPackageType(filePath);
  if (type == "module") {
    return ModuleMode::Esm;
  }
  if (type == "commonjs") {
    return ModuleMode::CommonJs;
  }
  // .ts 默认 ESM：TypeScript 源文件通常直接写 import/export。
  if (extension == ".ts") {
    return ModuleMode::Esm;
  }
  return ModuleMode::CommonJs;
}

std::optional<std::string> ModuleLoader::resolve(std::string_view specifier,
                                                 std::string_view referrer,
                                                 ModuleLoadMode mode) const {
  if (specifier.empty()) {
    return std::nullopt;
  }
  const fs::path specifierPath{std::string(specifier)};
  fs::path base;
  if (!referrer.empty()) {
    base = fs::path(std::string(referrer)).parent_path();
  } else if (!entryPath_.empty()) {
    base = fs::path(entryPath_).parent_path();
  } else {
    std::error_code error;
    base = fs::current_path(error);
  }
  if (specifierPath.is_absolute()) {
    return resolvePath(specifierPath, mode);
  }
  if (specifier.starts_with('.')) {
    return resolvePath(base / specifierPath, mode);
  }
  std::string package;
  std::string subpath;
  splitBareSpecifier(specifier, package, subpath);
  fs::path directory = base;
  for (;;) {
    const fs::path candidate = directory / "node_modules" / package;
    if (isDirectory(candidate)) {
      if (std::optional<std::string> resolved =
              resolvePackage(candidate, subpath, mode)) {
        return resolved;
      }
    }
    if (!directory.has_parent_path() || directory.parent_path() == directory) {
      return std::nullopt;
    }
    directory = directory.parent_path();
  }
}

BytecodeModule* ModuleLoader::compileFile(Vm& vm, const std::string& path,
                                          ModuleMode mode, std::string& error) {
  const std::optional<std::string> bytes = readText(path);
  if (!bytes.has_value()) {
    error = "cannot read '" + path + "'";
    return nullptr;
  }
  std::vector<std::uint32_t> invalidOffsets;
  const SourceFile source =
      SourceFile::fromUtf8(path, *bytes, &invalidOffsets);
  if (!invalidOffsets.empty()) {
    error = "invalid UTF-8 in '" + path + "'";
    return nullptr;
  }
  const auto render = [&source](const std::vector<Diagnostic>& diagnostics) {
    std::string text;
    const std::size_t limit = std::min<std::size_t>(diagnostics.size(), 5);
    for (std::size_t index = 0; index < limit; ++index) {
      if (!text.empty()) {
        text += '\n';
      }
      text += diagnostics[index].render(source);
    }
    return text;
  };
  TokenizeResult tokenized = tokenize(source);
  if (!tokenized.diagnostics.empty()) {
    error = render(tokenized.diagnostics);
    return nullptr;
  }
  ParseResult parsed = parseTokens(std::move(tokenized.tokens));
  if (!parsed.diagnostics.empty() || !parsed.program) {
    error = parsed.diagnostics.empty() ? "cannot parse '" + path + "'"
                                       : render(parsed.diagnostics);
    return nullptr;
  }
  CompileOptions options;
  options.moduleMode = mode;
  CompileResult compiled =
      compileProgram(*parsed.program, source, vm.heap(), options);
  if (!compiled.diagnostics.empty() || !compiled.module) {
    error = compiled.diagnostics.empty() ? "cannot compile '" + path + "'"
                                         : render(compiled.diagnostics);
    return nullptr;
  }
  modules_.push_back(std::move(compiled.module));
  return modules_.back().get();
}

bool ModuleLoader::throwModuleError(Vm& vm, std::u16string_view name,
                                    const std::string& message) {
  const Utf8DecodeResult decoded = decodeUtf8(message);
  return vm.throwError(name, decoded.text);
}

bool ModuleLoader::throwLoadError(Vm& vm, std::string_view specifier,
                                  std::string_view referrer,
                                  const std::string& message) {
  std::string text(message);
  text += " '";
  text += specifier;
  text += "'";
  if (!referrer.empty()) {
    text += " imported from '";
    text += referrer;
    text += "'";
  }
  return throwModuleError(vm, u"Error", text);
}

bool ModuleLoader::loadModule(Vm& vm, std::u16string_view specifierView,
                              std::string_view referrer, ModuleLoadMode mode,
                              Value& result) {
  const std::string specifier = encodeUtf8(specifierView);
  const std::optional<std::string> resolved =
      resolve(specifier, referrer, mode);
  if (!resolved.has_value()) {
    return throwLoadError(vm, specifier, referrer, "cannot find module");
  }
  const std::string& path = *resolved;

  const auto deliver = [&](Entry& entry) -> bool {
    if (mode == ModuleLoadMode::Require) {
      if (entry.esm) {
        result = entry.namespaceValue;
        return true;
      }
      return vm.getProperty(entry.moduleObject, u"exports", result);
    }
    if (entry.esm) {
      result = entry.namespaceValue;
      return true;
    }
    if (entry.namespaceValue.isUndefined()) {
      Value exports;
      if (!vm.getProperty(entry.moduleObject, u"exports", exports)) {
        return false;
      }
      Value wrapped;
      if (!vm.makeModuleNamespace(exports, wrapped)) {
        return false;
      }
      entry.namespaceValue = wrapped;
      vm.addValueRoot(wrapped);
    }
    result = entry.namespaceValue;
    return true;
  };

  if (auto found = cache_.find(path); found != cache_.end()) {
    // 循环依赖：加载中的模块返回已有（部分）导出。
    return deliver(found->second);
  }

  const ModuleMode compileMode = moduleModeForImport(path);
  std::string error;
  BytecodeModule* module = compileFile(vm, path, compileMode, error);
  if (module == nullptr) {
    return throwModuleError(vm, u"SyntaxError", error);
  }

  const fs::path filePath(path);
  const Value filename = vm.makeString(decodeUtf8(path).text);
  const Value dirname =
      vm.makeString(decodeUtf8(filePath.parent_path().string()).text);

  Entry entry;
  entry.esm = compileMode == ModuleMode::Esm;
  entry.module = module;
  Value exports = Value::undefined();
  if (entry.esm) {
    auto* namespaceObject = vm.heap().make<GcRecord>(nullptr);
    entry.namespaceValue = Value::object(namespaceObject);
  } else {
    auto* exportsObject = vm.makeObject();
    exports = Value::object(exportsObject);
    auto* moduleObject = vm.makeObject();
    Property exportsProperty;
    exportsProperty.value = exports;
    exportsProperty.enumerable = true;
    exportsProperty.writable = true;
    exportsProperty.configurable = false;
    moduleObject->defineOwnProperty(u"exports", std::move(exportsProperty));
    Property filenameProperty;
    filenameProperty.value = filename;
    filenameProperty.enumerable = false;
    filenameProperty.writable = true;
    filenameProperty.configurable = true;
    moduleObject->defineOwnProperty(u"filename", std::move(filenameProperty));
    Property dirnameProperty;
    dirnameProperty.value = dirname;
    dirnameProperty.enumerable = false;
    dirnameProperty.writable = true;
    dirnameProperty.configurable = true;
    moduleObject->defineOwnProperty(u"dirname", std::move(dirnameProperty));
    entry.moduleObject = Value::object(moduleObject);
  }

  cache_.insert_or_assign(path, std::move(entry));
  vm.addModuleRoot(*module);
  {
    Entry& inserted = cache_[path];
    vm.addValueRoot(inserted.esm ? inserted.namespaceValue : inserted.moduleObject);
  }

  Value ignored;
  bool ok = false;
  if (compileMode == ModuleMode::Esm) {
    ok = vm.executeModuleMain(*module, cache_[path].namespaceValue,
                              Value::undefined(), filename, dirname, ignored);
  } else {
    ok = vm.executeModuleMain(*module, exports, cache_[path].moduleObject, filename,
                              dirname, ignored);
  }

  auto loaded = cache_.find(path);
  if (loaded == cache_.end()) {
    return false;
  }
  loaded->second.loading = false;
  if (!ok) {
    // 失败（含被外层处理器接住的求值异常）：删除缓存以便下次重新加载。
    // 模块所有权留在 modules_，VM 的常量根不会悬空。
    cache_.erase(loaded);
    return false;
  }
  return deliver(cache_[path]);
}

}  // namespace bmts
