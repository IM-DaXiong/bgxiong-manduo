#include "application/RuntimeRegistry.h"

#include "common/PathUtf8.h"
#include <cstdlib>
#include <fstream>
#include <nlohmann/json.hpp>

namespace manduo::application {
namespace {

std::string getEnvUtf8(const char* name) {
#ifdef _WIN32
    char* buf = nullptr;
    size_t len = 0;
    if (_dupenv_s(&buf, &len, name) == 0 && buf) {
        std::string out(buf);
        std::free(buf);
        return out;
    }
    return {};
#else
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string{};
#endif
}

bool isValidAbsFile(const std::string& p, std::filesystem::path& out) {
    if (p.empty()) return false;
    auto path = pathFromUtf8(p);
    std::error_code ec;
    if (path.is_absolute() && std::filesystem::is_regular_file(path, ec)) {
        out = std::move(path);
        return true;
    }
    return false;
}

bool isValidAbsDir(const std::string& p, std::filesystem::path& out) {
    if (p.empty()) return false;
    auto path = pathFromUtf8(p);
    std::error_code ec;
    if (path.is_absolute() && std::filesystem::is_directory(path, ec)) {
        out = std::move(path);
        return true;
    }
    return false;
}

}  // namespace

std::filesystem::path defaultRuntimeRegistryPath() {
    const std::string custom = getEnvUtf8("BGXIONG_RUNTIME_REGISTRY");
    if (!custom.empty()) return pathFromUtf8(custom);
#ifdef _WIN32
    const std::string localAppData = getEnvUtf8("LOCALAPPDATA");
    if (!localAppData.empty()) {
        return pathFromUtf8(localAppData) / "BGXiong" / "runtime-registry.json";
    }
#endif
    return {};
}

RuntimeDiscovery discoverRuntime() {
    RuntimeDiscovery res;
    bool fromEnv = false;
    bool fromReg = false;

    isValidAbsFile(getEnvUtf8("MANDUO_ANY2TEXT"), res.any2textExe);
    if (!res.any2textExe.empty()) fromEnv = true;
    isValidAbsFile(getEnvUtf8("BGXIONG_CREATOR_CLI"), res.creatorCli);
    isValidAbsDir(getEnvUtf8("BGXIONG_CREATOR_DATA_ROOT"), res.creatorDataRoot);
    if (!res.creatorCli.empty() || !res.creatorDataRoot.empty()) fromEnv = true;

    const std::string disabled = getEnvUtf8("BGXIONG_DISABLE_RUNTIME_REGISTRY");
    if (disabled == "1" || disabled == "true") {
        res.source = fromEnv ? "env" : "disabled";
        return res;
    }

    const auto regPath = defaultRuntimeRegistryPath();
    res.registryPath = pathToUtf8(regPath);
    std::error_code ec;
    if (!regPath.empty() && std::filesystem::is_regular_file(regPath, ec)) {
        std::ifstream in(regPath, std::ios::binary);
        if (in) {
            const auto j = nlohmann::json::parse(in, nullptr, false);
            if (j.is_object() && j.value("schema", "") == "bgxiong-runtime-registry/v1") {
                if (res.any2textExe.empty() && j.contains("any2text") && j["any2text"].is_object()) {
                    std::filesystem::path p;
                    if (isValidAbsFile(j["any2text"].value("exe", ""), p)) {
                        res.any2textExe = std::move(p);
                        fromReg = true;
                    }
                }
                if (res.creatorCli.empty() && res.creatorDataRoot.empty() &&
                    j.contains("creatorCli") && j["creatorCli"].is_object()) {
                    std::filesystem::path cli, root;
                    if (isValidAbsFile(j["creatorCli"].value("exe", ""), cli) &&
                        isValidAbsDir(j["creatorCli"].value("dataRoot", ""), root)) {
                        res.creatorCli = std::move(cli);
                        res.creatorDataRoot = std::move(root);
                        fromReg = true;
                    }
                }
                if (j.contains("manduo") && j["manduo"].is_object()) {
                    std::filesystem::path md;
                    if (isValidAbsDir(j["manduo"].value("dir", ""), md)) {
                        res.manduoDir = std::move(md);
                    }
                }
            }
        }
    }

    if (fromEnv && fromReg) res.source = "mixed";
    else if (fromEnv) res.source = "env";
    else if (fromReg) res.source = "registry";
    else res.source = "none";
    return res;
}

}  // namespace manduo::application
