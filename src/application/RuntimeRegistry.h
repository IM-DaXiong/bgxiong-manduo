#pragma once

#include <filesystem>
#include <string>

namespace manduo::application {

struct RuntimeDiscovery {
    std::filesystem::path any2textExe;
    std::filesystem::path creatorCli;
    std::filesystem::path creatorDataRoot;
    std::filesystem::path manduoDir;
    std::string source;  // "env" | "registry" | "mixed" | "none" | "disabled"
    std::string registryPath;
};

// Discovers sibling BGXiong components cleanly for standalone CLI/MCP usage:
//   1. Explicit env vars (MANDUO_ANY2TEXT, BGXIONG_CREATOR_CLI, BGXIONG_CREATOR_DATA_ROOT) always win.
//   2. Current-user read-only %LOCALAPPDATA%\BGXiong\runtime-registry.json (zero credentials, no PATH scan).
//   3. Disabled when BGXIONG_DISABLE_RUNTIME_REGISTRY=1 (for isolated negative tests).
// Never downloads models or starts external processes.
RuntimeDiscovery discoverRuntime();

std::filesystem::path defaultRuntimeRegistryPath();

// Atomically records verified inherited host bindings (MANDUO_ANY2TEXT, BGXIONG_CREATOR_CLI,
// BGXIONG_CREATOR_DATA_ROOT) and the manduo runtime directory into runtime-registry.json.
// Preserves unrelated keys, writes zero credentials, spawns no processes, respects
// BGXIONG_DISABLE_RUNTIME_REGISTRY=1 and BGXIONG_RUNTIME_REGISTRY.
bool recordInheritedBindingsFromEnv(const std::filesystem::path& appDir) noexcept;

}  // namespace manduo::application
