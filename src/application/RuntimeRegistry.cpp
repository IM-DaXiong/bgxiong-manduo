#include "application/RuntimeRegistry.h"

#include "common/PathUtf8.h"
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <nlohmann/json.hpp>
#include <random>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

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

std::string nowIsoUtc() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buf[32]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

bool atomicWriteFile(const std::filesystem::path& target, const std::string& bytes) {
    std::error_code ec;
    const auto parent = target.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    if (ec) return false;
    std::random_device rd;
    const auto nonce = (static_cast<uint64_t>(rd()) << 32) ^ static_cast<uint64_t>(rd());
    const auto tmp = parent / (pathToUtf8(target.filename()) + "." + std::to_string(nonce) + ".tmp");
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.flush();
        if (!out.good()) {
            out.close();
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
#ifdef _WIN32
    if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
#else
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
#endif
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

bool recordInheritedBindingsFromEnv(const std::filesystem::path& appDir) noexcept {
    try {
        const std::string disabled = getEnvUtf8("BGXIONG_DISABLE_RUNTIME_REGISTRY");
        if (disabled == "1" || disabled == "true") return false;

        std::filesystem::path any2textExe;
        std::filesystem::path creatorCli;
        std::filesystem::path creatorDataRoot;
        const bool hasAny2Text = isValidAbsFile(getEnvUtf8("MANDUO_ANY2TEXT"), any2textExe);
        const bool hasCreator = isValidAbsFile(getEnvUtf8("BGXIONG_CREATOR_CLI"), creatorCli) &&
                                isValidAbsDir(getEnvUtf8("BGXIONG_CREATOR_DATA_ROOT"), creatorDataRoot);

        std::error_code ec;
        const bool hasManduo = !appDir.empty() &&
                               std::filesystem::is_regular_file(appDir / "manduo-mcp.exe", ec);
        if (!hasAny2Text && !hasCreator && !hasManduo) return false;

        const auto regPath = defaultRuntimeRegistryPath();
        if (regPath.empty()) return false;

        nlohmann::json obj = nlohmann::json::object();
        if (std::filesystem::is_regular_file(regPath, ec)) {
            std::ifstream in(regPath, std::ios::binary);
            if (in) {
                auto parsed = nlohmann::json::parse(in, nullptr, false);
                if (parsed.is_object()) obj = std::move(parsed);
            }
        }

        const std::string ts = nowIsoUtc();
        obj["schema"] = "bgxiong-runtime-registry/v1";
        obj["updatedAt"] = ts;

        if (hasManduo) {
            nlohmann::json md = obj.contains("manduo") && obj["manduo"].is_object()
                ? obj["manduo"] : nlohmann::json::object();
            md.erase("packageRoot");
            md["dir"] = pathToUtf8(appDir);
            md["mcpExe"] = pathToUtf8(appDir / "manduo-mcp.exe");
            if (std::filesystem::is_regular_file(appDir / "manduo-cli.exe", ec)) {
                md["cliExe"] = pathToUtf8(appDir / "manduo-cli.exe");
            }
            if (std::filesystem::is_regular_file(appDir / "manduo-app.exe", ec)) {
                md["appExe"] = pathToUtf8(appDir / "manduo-app.exe");
            }
            md["updatedAt"] = ts;
            obj["manduo"] = std::move(md);
        }
        if (hasAny2Text) {
            obj["any2text"] = {
                {"exe", pathToUtf8(any2textExe)},
                {"updatedAt", ts},
            };
        }
        if (hasCreator) {
            obj["creatorCli"] = {
                {"exe", pathToUtf8(creatorCli)},
                {"dataRoot", pathToUtf8(creatorDataRoot)},
                {"updatedAt", ts},
            };
        }
        return atomicWriteFile(regPath, obj.dump(2));
    } catch (...) {
        return false;
    }
}

}  // namespace manduo::application
