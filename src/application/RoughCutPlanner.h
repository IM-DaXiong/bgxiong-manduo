#pragma once
#include "domain/Rational.h"
#include <filesystem>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <unordered_map>
#include <vector>

namespace manduo::application {

struct PlanAssetMeta {
    int width{0};
    int height{0};
    double fps{0.0};
    bool logSuspected{false};
    std::string recommendedLut;
    std::filesystem::path filePath;
};

struct PlanDecisionsContext {
    int sequenceWidth{1920};
    int sequenceHeight{1080};
    std::filesystem::path packageDir;
    std::unordered_map<std::string, PlanAssetMeta> assets;
    // Optional callback to estimate horizontal saliency center (0..1) for 16:9 -> 9:16 portrait reframe.
    std::function<double(const PlanAssetMeta&, int64_t sourceInPts, Rational timeBase)> saliencyCenterFn;
};

/** Translate validated shot picks and decisions.schema.json into real EditBatch operations. */
class RoughCutPlanner {
public:
    /** Legacy v1 trailer helper (preserved for backward compatibility). */
    static nlohmann::json planInserts(const nlohmann::json& rankedRows,
                                      const std::string& sequenceId,
                                      const std::string& trackId,
                                      int fps = 24);

    /** T12 / H06: Translate contracts/roughcut/v1/decisions.schema.json into real nested-SourceTime
        EditBatch operations using exact rational frame conversion with NO 30s cutoff. */
    static nlohmann::json planDecisions(const nlohmann::json& decisionsDoc,
                                        const std::string& projectId,
                                        const std::string& sequenceId,
                                        int64_t expectedRevision,
                                        const std::string& requestId,
                                        const std::string& trackId = "V1",
                                        Rational sequenceFps = {24, 1},
                                        const std::vector<std::pair<int64_t, int64_t>>& forbiddenRanges = {},
                                        bool strict = false,
                                        const PlanDecisionsContext* ctx = nullptr);
};

}  // namespace manduo::application
