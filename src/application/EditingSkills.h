#pragma once

#include <nlohmann/json.hpp>
#include <filesystem>
#include <string>
#include <vector>
#include <map>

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
    bool programCompatible{true};
};

struct SkillCandidate {
    std::string candidateId;
    std::string assetVersionId;
    std::string sourceNodeId;
    double durationSec{0};
    bool isCurrent{true};
    bool available{true};
    std::string description;
    std::string tagsJson{"[]"};
};

bool officialProgramSkill(const std::string& id);

// Neutral guardrails-only profile used when no skillId is specified.
nlohmann::json neutralEditingProfile();

// Lists valid editing-skill/v1 packs discovered across configured roots
// (MANDUO_SKILLS_DIR, %LOCALAPPDATA%\BGXiong\skills, package skills/, sibling bgxiong-content-skills/skills).
struct EditingProfileCache {
    // Exact file bytes only. Unlike a hash lookup this can reject unequal
    // profiles after a short prefix and needs no filesystem identity cache.
    std::map<std::string,nlohmann::json> parsed;
    size_t bytes=0;
};
enum class EditingSkillView { Full, RuleSources };
std::vector<EditingSkillInfo> listEditingSkills(const std::filesystem::path& packageDir = {},
                                                EditingProfileCache* cache = nullptr,
                                                EditingSkillView view = EditingSkillView::Full);

// Resolves a single editing skill by ID, returning nullopt if missing or invalid.
// When targetDurationSec > 0, includes a resolved durationPreset in the JSON helper.
nlohmann::json resolveEditingSkillJson(const std::string& skillId,
                                       double targetDurationSec = 0.0,
                                       const std::filesystem::path& packageDir = {});

// Validates an editing-skill/v1 profile.json object and rejects path traversal.
bool validateEditingSkillProfile(const nlohmann::json& profile,
                                 const std::filesystem::path& skillDir,
                                 std::string& outError);

// Validates and optionally runs a read-only SQLite candidate ranking query (SELECT only via sqlite3_authorizer).
bool validateSkillCandidateSql(const std::string& sqlText, std::string& outError);
nlohmann::json rankCandidatesWithSkillSql(const std::string& skillId,
                                          const std::string& sqlText,
                                          const std::vector<SkillCandidate>& candidates,
                                          double targetDurationSec = 30.0,
                                          double toleranceSec = 3.0,
                                          int limit = 64);

}  // namespace manduo::application
