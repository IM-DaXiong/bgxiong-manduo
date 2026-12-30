#pragma once

#include <nlohmann/json.hpp>
#include <filesystem>
#include <string>
#include <vector>

namespace manduo::application {

struct EditingSkillInfo {
    std::string id;
    std::string version;
    std::string displayName;
    std::string description;
    std::filesystem::path dir;
    nlohmann::json profile;
    std::string skillMarkdown;
    bool hasSqlRules{false};
};

// Neutral guardrails-only profile used when no skillId is specified.
nlohmann::json neutralEditingProfile();

// Lists valid editing-skill/v1 packs discovered across configured roots
// (MANDUO_SKILLS_DIR, %LOCALAPPDATA%\BGXiong\skills, sibling bgxiong-content-skills/skills, package skills/).
std::vector<EditingSkillInfo> listEditingSkills(const std::filesystem::path& packageDir = {});

// Resolves a single editing skill by ID, returning nullopt if missing or invalid.
// When targetDurationSec > 0, includes a resolved durationPreset in the JSON helper.
nlohmann::json resolveEditingSkillJson(const std::string& skillId,
                                       double targetDurationSec = 0.0,
                                       const std::filesystem::path& packageDir = {});

// Validates an editing-skill/v1 profile.json object and rejects path traversal.
bool validateEditingSkillProfile(const nlohmann::json& profile,
                                 const std::filesystem::path& skillDir,
                                 std::string& outError);

}  // namespace manduo::application
