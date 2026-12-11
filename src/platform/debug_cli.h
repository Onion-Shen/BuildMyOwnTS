#pragma once

#include <string>
#include <vector>

namespace bmts {

// `bmts debug [--batch <commands>] <file>`：不依赖 Node 的最小 CLI 调试器。
int runDebugCli(const std::string& path, const std::vector<std::string>& modulePaths,
                const std::string& batchPath);

}  // namespace bmts
