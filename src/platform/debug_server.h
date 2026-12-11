#pragma once

#include <string>
#include <vector>

namespace bmts {

// `bmts --debug-serve <file>`：NDJSON 协议（每行一个 JSON 对象）。
// 供 tools/dap-adapter 使用；协议细节见 docs/11-debugger.md。
int runDebugServer(const std::string& path, const std::vector<std::string>& modulePaths);

}  // namespace bmts
