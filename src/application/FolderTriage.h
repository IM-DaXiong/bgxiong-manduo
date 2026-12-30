#pragma once

#include <nlohmann/json.hpp>
#include <filesystem>
#include <string>

namespace manduo::application {

struct FolderTriageRequest {
    std::filesystem::path folderPath;
    bool recursive{true};
    double targetDurationSec{30.0};
    bool includeDelivered{false};
    double longClipThresholdSec{300.0};
    double longClipThresholdGB{4.0};
    int limit{500};
    int offset{0};
    int maxProbeCount{64};
    std::string skillId;
    std::filesystem::path packageDir;
};

// Performs zero-full-SHA-256 header-only folder triage:
// classifies media roles, flags duplicates and camera clock drift,
// isolates long recordings & long audio & reference graphics,
// reads small context_note previews, and computes a skill-aware sampling budget.
nlohmann::json triageFolder(const FolderTriageRequest& req);

// Computes adaptive sampling budget parameters for a given target duration.
nlohmann::json computeBudgetPlan(double targetDurationSec);

}  // namespace manduo::application
