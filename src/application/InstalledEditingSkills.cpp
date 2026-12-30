#include "application/InstalledEditingSkills.h"
#include "application/RuntimeRegistry.h"
#include "project/Sha256.h"

#include <fstream>
#include <nlohmann/json.hpp>

namespace manduo::application {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

bool declared(const Json& hosts) {
    return hosts.is_array() && std::find(hosts.begin(), hosts.end(), "manduo-roughcut") != hosts.end();
}

// Match bgx-agent-skill-digest-v1. Do not search packages/ directly: it also
// contains retained versions, snapshots and unregistered staging leftovers.
bool matches(const fs::path& dir, const std::string& hex, const std::string& name) {
    std::error_code ec;
    if (fs::canonical(dir, ec) != dir || ec || !fs::is_regular_file(dir / "profile.json", ec)) return false;
    std::map<std::string, std::string> hashes;
    fs::recursive_directory_iterator it(dir, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        const auto& path = it->path();
        if (fs::canonical(path, ec) != path || ec) return false;
        if (it->is_directory(ec)) continue;
        if (ec || !it->is_regular_file(ec) || ec) return false;
        const auto rel = path.lexically_relative(dir).generic_u8string();
        const auto hash = project::sha256File(path);
        if (hash.size() != 64) return false;
        hashes.emplace(std::string(rel.begin(), rel.end()), hash);
    }
    if (ec || !hashes.count("SKILL.md") || !hashes.count("profile.json")) return false;
    std::string body = "bgx-agent-skill-digest-v1\n";
    for (const auto& [file, hash] : hashes) body += hash + "  " + file + "\n";
    if (project::sha256Bytes(body) != hex) return false;
    std::ifstream file(dir / "profile.json", std::ios::binary);
    auto profile = Json::parse(file, nullptr, false);
    return profile.is_object() && profile.contains("id") && profile["id"] == name;
}
} // namespace

std::map<std::string, fs::path> installedEditingSkills() {
    std::map<std::string, fs::path> result;
    const auto data = discoverRuntime().creatorDataRoot;
    if (data.empty()) return result;
    std::error_code ec;
    const auto root = fs::canonical(data / "agent_skills", ec);
    if (ec) return result;
    std::ifstream file(root / "index.json", std::ios::binary);
    if (!file) return result;
    auto index = Json::parse(file, nullptr, false);
    if (!index.is_object() || index["schema_version"] != 2 || !index["entries"].is_array()) return result;
    for (auto& row : index["entries"]) {
        if (!row.is_object() || !row["name"].is_string() || !declared(row["declared_hosts"])) continue;
        const auto name = row["name"].get<std::string>();
        if (row["stable_id"] != "builtin:" + name) continue;
        if (row["enabled"] != true || (!row["host_override"].is_null() && !declared(row["host_override"]))) {
            result[name].clear();
            continue;
        }
        if (row["format_status"] != "valid" || !row["package_digest"].is_string()) continue;
        const auto digest = row["package_digest"].get<std::string>();
        if (digest.size() != 71 || digest.compare(0, 7, "sha256:") ||
            digest.find_first_not_of("0123456789abcdef", 7) != std::string::npos) continue;
        const auto dir = root / "packages" / digest.substr(7);
        if (matches(dir, digest.substr(7), name)) result[name] = dir;
    }
    auto& disabled = index["builtin_suppressions"];
    if (disabled.is_object()) {
        for (auto it = disabled.begin(); it != disabled.end(); ++it) {
            if (it.key().rfind("builtin:", 0) == 0) result[it.key().substr(8)].clear();
        }
    }
    return result;
}
} // namespace manduo::application
