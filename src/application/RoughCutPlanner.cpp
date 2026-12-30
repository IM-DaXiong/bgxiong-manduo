#include "RoughCutPlanner.h"

#include "application/EditingSkills.h"
#include "domain/SpeedMap.h"
#include "media/BuiltinLuts.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <set>

namespace manduo::application {
namespace {

nlohmann::json makeCoverTransformJson(int seqW, int seqH, int srcW, int srcH, double centerX) {
    double scale = 1.0;
    double tx = 0.0;
    double ty = 0.0;
    if (seqW > 0 && seqH > 0 && srcW > 0 && srcH > 0) {
        const double seqAspect = static_cast<double>(seqW) / static_cast<double>(seqH);
        const double srcAspect = static_cast<double>(srcW) / static_cast<double>(srcH);
        if (srcAspect > seqAspect * 1.02) {
            // Landscape source inside portrait/narrower canvas -> scale up to cover full height.
            scale = srcAspect / seqAspect;
            const double maxShift = (scale - 1.0) * static_cast<double>(seqW) * 0.5;
            const double cx = std::clamp(centerX, 0.0, 1.0);
            tx = std::clamp((0.5 - cx) * scale * static_cast<double>(seqW), -maxShift, maxShift);
        } else if (seqAspect > srcAspect * 1.02) {
            // Portrait source inside landscape/wider canvas -> scale up to cover full width.
            scale = seqAspect / srcAspect;
            const double maxShift = (scale - 1.0) * static_cast<double>(seqH) * 0.5;
            ty = std::clamp(0.0, -maxShift, maxShift);
        }
    }
    return {
        {"scale", std::round(scale * 10000.0) / 10000.0},
        {"rotationDeg", 0.0},
        {"x", std::round(tx * 100.0) / 100.0},
        {"y", std::round(ty * 100.0) / 100.0},
        {"fill", false},
    };
}

}  // namespace

nlohmann::json RoughCutPlanner::planInserts(const nlohmann::json& rankedRows,
                                            const std::string& sequenceId,
                                            const std::string& trackId,
                                            int fps) {
    nlohmann::json ops = nlohmann::json::array();
    int timeline = 0;
    int index = 0;
    const auto rows = rankedRows.is_array() ? rankedRows : rankedRows.value("rows", nlohmann::json::array());
    for (const auto& row : rows) {
        const auto asset = row.value("assetVersionId", "");
        if (asset.empty()) continue;
        const double durSec = row.value("durationSec", 2.0);
        int frames = std::max(1, static_cast<int>(std::lround(durSec * fps)));
        if (row.contains("sourceIn") && row.contains("sourceOut")) {
            frames = std::max(1, row.value("sourceOut", 0) - row.value("sourceIn", 0));
        }
        const int begin = timeline;
        const int end = timeline + frames;
        ops.push_back({
            {"op", "insertClip"},
            {"clipId", "rc-" + std::to_string(++index)},
            {"trackId", trackId},
            {"assetVersionId", asset},
            {"timelineBegin", begin},
            {"timelineEnd", end},
            {"sourceStartPts", row.value("sourceIn", 0)},
            {"sequenceId", sequenceId},
        });
        timeline = end;
        if (timeline >= fps * 30) break;  // ~30s trailer budget (legacy v1)
    }
    return {{"ok", true}, {"operations", ops}, {"timelineEnd", timeline}, {"fps", fps}};
}

nlohmann::json RoughCutPlanner::planDecisions(const nlohmann::json& decisionsDoc,
                                              const std::string& projectId,
                                              const std::string& sequenceId,
                                              int64_t expectedRevision,
                                              const std::string& requestId,
                                              const std::string& trackId,
                                              Rational sequenceFps,
                                              const std::vector<std::pair<int64_t, int64_t>>& forbiddenRanges,
                                              bool strict,
                                              const PlanDecisionsContext* ctx) {
    if (!decisionsDoc.is_object() || !decisionsDoc.contains("decisions") || !decisionsDoc["decisions"].is_array()) {
        return {{"ok", false}, {"error", {{"code", "invalid_decisions"}, {"message", "decisions array is required"}}}};
    }
    if (sequenceFps.num <= 0 || sequenceFps.den <= 0) {
        return {{"ok", false}, {"error", {{"code", "invalid_fps"}, {"message", "sequenceFps must be positive"}}}};
    }

    // Resolve optional skillId defaults (Q03 Option A: auto Rec.709 LUT only when skill asks for it or caller passes lutPreset).
    const std::string skillId = decisionsDoc.contains("skillId") && decisionsDoc["skillId"].is_string()
        ? decisionsDoc["skillId"].get<std::string>() : std::string{};
    std::string skillSlowMo;
    std::string skillLogLut;
    std::string skillReframe;
    bool skillDissolve = false;
    double skillMaxDissolveRatio = 0.5;
    int skillDefaultDissolveFrames = 12;
    if (!skillId.empty()) {
        const auto skill = resolveEditingSkillJson(skillId, decisionsDoc.value("planTargetSeconds", 0.0),
                                                   ctx ? ctx->packageDir : std::filesystem::path{});
        if (!skill.value("ok", false)) return skill;
        {
            const auto& prof = skill.value("profile", nlohmann::json::object());
            if (prof.contains("camera") && prof["camera"].is_object()) {
                skillSlowMo = prof["camera"].value("highFpsSlowMo", std::string{});
                skillLogLut = prof["camera"].value("logPreviewLut", std::string{});
                skillReframe = prof["camera"].value("smartReframe", std::string{});
            }
            if (prof.contains("transitions") && prof["transitions"].is_object()) {
                const auto allowed = prof["transitions"].value("allowed", nlohmann::json::array());
                skillDissolve = !skill.value("isNeutralDefault", false) && allowed.is_array() &&
                    std::find(allowed.begin(), allowed.end(), "dissolve") != allowed.end();
                skillMaxDissolveRatio = prof["transitions"].value("maxDissolveRatio", 0.5);
                skillDefaultDissolveFrames = prof["transitions"].value("defaultDissolveFrames", 12);
            }
        }
    }

    const std::string topSlowMo = (decisionsDoc.contains("conformSlowMo") && decisionsDoc["conformSlowMo"].is_string())
        ? decisionsDoc["conformSlowMo"].get<std::string>()
        : (skillSlowMo == "auto" ? std::string("auto") : std::string("off"));

    const bool hasExplicitTopLut = decisionsDoc.contains("lutPreset") && decisionsDoc["lutPreset"].is_string();
    const std::string topLut = hasExplicitTopLut
        ? decisionsDoc["lutPreset"].get<std::string>()
        : (skillLogLut.empty() || skillLogLut == "suggest_only" ? std::string("none") : skillLogLut);

    if (!media::isNoopLutPreset(topLut) && !media::isAutoLutPreset(topLut) && !media::findBuiltinLut(topLut)) {
        return {{"ok", false}, {"error", {{"code", "invalid_arguments"}, {"message", "unknown lutPreset: " + topLut}}}};
    }

    const bool seqIsPortrait = ctx && ctx->sequenceHeight > ctx->sequenceWidth && ctx->sequenceWidth > 0;
    const std::string targetAspect = (decisionsDoc.contains("targetAspect") && decisionsDoc["targetAspect"].is_string())
        ? decisionsDoc["targetAspect"].get<std::string>() : std::string{};
    const std::string aspectFill = (decisionsDoc.contains("aspectFill") && decisionsDoc["aspectFill"].is_string())
        ? decisionsDoc["aspectFill"].get<std::string>()
        : ((seqIsPortrait && (targetAspect == "9:16" || skillReframe == "auto" || skillReframe == "saliency" || skillReframe == "center_saliency"))
               ? std::string("saliency")
               : std::string("off"));

    bool hasDefaultTx = skillDissolve && skillDefaultDissolveFrames >= 2;
    std::string defTxType = "dissolve";
    int64_t defTxFrames = skillDefaultDissolveFrames;
    double defTxMaxRatio = skillMaxDissolveRatio;
    if (decisionsDoc.contains("defaultTransition") && decisionsDoc["defaultTransition"].is_object()) {
        const auto& dt = decisionsDoc["defaultTransition"];
        hasDefaultTx = true;
        defTxType = dt.value("type", std::string{"dissolve"});
        defTxFrames = std::clamp<int64_t>(dt.value("durationFrames", defTxFrames), 2, 120);
        defTxMaxRatio = std::clamp(dt.value("maxRatio", skillMaxDissolveRatio), 0.0, 1.0);
    }

    struct Entry {
        int order{0};
        size_t idx{0};
        const nlohmann::json* obj{nullptr};
    };
    std::vector<Entry> sorted;
    const auto& arr = decisionsDoc["decisions"];
    sorted.reserve(arr.size());
    for (size_t i = 0; i < arr.size(); ++i) {
        if (!arr[i].is_object()) {
            if (strict) {
                return {{"ok", false}, {"error", {{"code", "invalid_decision_item"}, {"message", "decision item at index " + std::to_string(i) + " must be an object"}}}};
            }
            continue;
        }
        sorted.push_back({arr[i].value("order", int(i)), i, &arr[i]});
    }
    std::stable_sort(sorted.begin(), sorted.end(), [](const Entry& a, const Entry& b) {
        return a.order != b.order ? a.order < b.order : a.idx < b.idx;
    });

    struct PlannedClipInfo {
        std::string decisionId;
        std::string clipId;
        std::string assetVersionId;
        int64_t begin{0};
        int64_t end{0};
        int64_t srcInPts{0};
        Rational srcTb{1, 25};
        int64_t srcInSeqFrames{0};
        double speed{1.0};
        nlohmann::json transformJson;
        bool hasTransform{false};
        bool hasExplicitTx{false};
        std::string txType;
        int64_t txFrames{0};
        std::string lutApplied;
    };

    nlohmann::json ops = nlohmann::json::array();
    nlohmann::json bindings = nlohmann::json::array();
    nlohmann::json skipped = nlohmann::json::array();
    nlohmann::json skippedTransitions = nlohmann::json::array();
    std::set<std::string> ungradedLogClips;
    std::vector<PlannedClipInfo> plannedClips;
    std::vector<std::string> seenIds;
    int64_t timeline = 0;
    Rational accumSeconds{0, 1};
    int clipSeq = 0;

    for (const auto& e : sorted) {
        const auto& d = *e.obj;
        const auto decisionId = d.value("decisionId", "");
        const auto assetId = d.value("assetVersionId", "");
        const int64_t inPts = d.value("sourceInPts", int64_t{0});
        const int64_t outPts = d.value("sourceOutPts", int64_t{0});
        if (decisionId.empty() || assetId.empty() || inPts < 0 || outPts <= inPts ||
            !d.contains("timeBase") || !d["timeBase"].is_object()) {
            if (strict) {
                return {{"ok", false}, {"error", {{"code", "invalid_decision_fields"}, {"decisionId", decisionId}, {"message", "decisionId, assetVersionId, 0 <= sourceInPts < sourceOutPts, and timeBase object are required"}}}};
            }
            skipped.push_back({{"decisionId", decisionId}, {"reason", "missing_or_invalid_fields"}});
            continue;
        }
        if (std::find(seenIds.begin(), seenIds.end(), decisionId) != seenIds.end()) {
            if (strict) {
                return {{"ok", false}, {"error", {{"code", "duplicate_decision_id"}, {"decisionId", decisionId}, {"message", "duplicate decisionId"}}}};
            }
            skipped.push_back({{"decisionId", decisionId}, {"reason", "duplicate_decision_id"}});
            continue;
        }
        seenIds.push_back(decisionId);

        const int64_t tbNum = d["timeBase"].value("num", int64_t{0});
        const int64_t tbDen = d["timeBase"].value("den", int64_t{0});
        if (tbNum <= 0 || tbDen <= 0) {
            if (strict) {
                return {{"ok", false}, {"error", {{"code", "invalid_timeBase"}, {"decisionId", decisionId}, {"message", "timeBase num/den must be positive"}}}};
            }
            skipped.push_back({{"decisionId", decisionId}, {"reason", "invalid_timeBase"}});
            continue;
        }
        bool blocked = false;
        for (const auto& [fb, fe] : forbiddenRanges) {
            if (inPts < fe && outPts > fb) { blocked = true; break; }
        }
        if (blocked) {
            if (strict) {
                return {{"ok", false}, {"error", {{"code", "overlaps_forbidden_range"}, {"decisionId", decisionId}, {"message", "decision overlaps forbidden range"}}}};
            }
            skipped.push_back({{"decisionId", decisionId}, {"reason", "overlaps_forbidden_range"}});
            continue;
        }

        const PlanAssetMeta* meta = nullptr;
        if (ctx) {
            if (auto it = ctx->assets.find(assetId); it != ctx->assets.end()) meta = &it->second;
        }

        const bool pictureOnly = d.value("pictureOnly", false);
        double speed = 1.0;
        if (d.contains("speed") && d["speed"].is_number()) {
            speed = d["speed"].get<double>();
            if (!std::isfinite(speed) || speed < 0.2 || speed > kMaxAllowedSpeed) {
                return {{"ok", false}, {"error", {{"code", "invalid_speed"}, {"decisionId", decisionId}, {"message", "speed must be within [0.2, 2.0]"}}}};
            }
        } else if (topSlowMo == "auto" && pictureOnly && meta) {
            // Protect dialogue shots: only pictureOnly high-fps B-roll gets automatic slow motion.
            if (meta->fps >= 90.0) speed = 0.4;
            else if (meta->fps >= 47.0) speed = 0.5;
        }

        const int64_t deltaPts = outPts - inPts;
        int64_t nextBoundary = 0;
        Rational nextAccum = accumSeconds;
        try {
            const int64_t g = std::gcd(deltaPts, tbDen);
            const int64_t secNum = mulDivRound(deltaPts / g, tbNum, 1);
            const int64_t secDen = tbDen / g;
            if (std::abs(speed - 1.0) > 1e-4) {
                // Scale timeline duration by 1 / speed
                const int64_t speedScaledDen = static_cast<int64_t>(std::llround(speed * 1000.0));
                nextAccum = addRationals(accumSeconds, Rational{secNum * 1000, secDen * std::max<int64_t>(1, speedScaledDen)});
            } else {
                nextAccum = addRationals(accumSeconds, Rational{secNum, secDen});
            }
            nextBoundary = secondsToProjectFrameHalfUp(nextAccum, sequenceFps);
        } catch (const std::exception&) {
            return {{"ok", false}, {"error", {{"code", "duration_overflow"}, {"decisionId", decisionId}, {"message", "rational frame conversion overflow"}}}};
        }
        const int64_t frames = nextBoundary - timeline;
        if (frames <= 0) {
            return {{"ok", false}, {"error", {{"code", "zero_frame_duration"}, {"decisionId", decisionId}, {"message", "decision quantized to zero timeline frames"}}}};
        }
        const int64_t begin = timeline;
        const int64_t end = nextBoundary;
        accumSeconds = nextAccum;
        const std::string clipId = "dec-" + std::to_string(++clipSeq) + "-" + decisionId;

        nlohmann::json insOp = {
            {"op", "insertClip"},
            {"clipId", clipId},
            {"trackId", trackId},
            {"assetVersionId", assetId},
            {"sourceStart", {{"pts", inPts}, {"timeBase", {{"num", tbNum}, {"den", tbDen}}}}},
            {"sourceEnd", {{"pts", outPts}, {"timeBase", {{"num", tbNum}, {"den", tbDen}}}}},
            {"timeline", {{"begin", begin}, {"end", end}}}
        };
        if (pictureOnly) insOp["pictureOnly"] = true;
        if (std::abs(speed - 1.0) > 1e-4) {
            const double u0 = ticksToProjectFrameDouble(inPts, Rational{tbNum, tbDen}, sequenceFps);
            const double u1 = ticksToProjectFrameDouble(outPts, Rational{tbNum, tbDen}, sequenceFps);
            insOp["speed"] = {
                {"durationMode", "ripple"},
                {"preservePitch", true},
                {"keys", nlohmann::json::array({
                    {{"source", u0}, {"speed", speed}, {"preset", "linear"}},
                    {{"source", u1}, {"speed", speed}, {"preset", "linear"}}
                })}
            };
        }
        ops.push_back(std::move(insOp));

        // Optional per-clip audio params (gainDb / fades)
        const bool hasAudioOverrides = (d.contains("gainDb") && d["gainDb"].is_number()) ||
                                       (d.contains("fadeInFrames") && d["fadeInFrames"].is_number_integer()) ||
                                       (d.contains("fadeOutFrames") && d["fadeOutFrames"].is_number_integer());
        if (hasAudioOverrides) {
            ops.push_back({
                {"op", "setAudioParams"},
                {"clipId", clipId},
                {"audio", {
                    {"gainDb", d.value("gainDb", 0.0)},
                    {"fadeInFrames", std::max<int64_t>(0, d.value("fadeInFrames", int64_t{0}))},
                    {"fadeOutFrames", std::max<int64_t>(0, d.value("fadeOutFrames", int64_t{0}))},
                    {"muted", false},
                }}
            });
        }

        // Compute Transform: 9:16 portrait cover/saliency + built-in 17^3 .cube LUT
        PlannedClipInfo pc;
        pc.decisionId = decisionId;
        pc.clipId = clipId;
        pc.assetVersionId = assetId;
        pc.begin = begin;
        pc.end = end;
        pc.srcInPts = inPts;
        pc.srcTb = Rational{tbNum, tbDen};
        pc.srcInSeqFrames = ticksToProjectFrame(inPts, pc.srcTb, sequenceFps);
        pc.speed = speed;
        pc.transformJson = {{"scale", 1.0}, {"rotationDeg", 0.0}, {"x", 0.0}, {"y", 0.0}, {"fill", false}};

        // Aspect fill / reframe
        const bool hasExplicitCenter = d.contains("reframeCenterX") && d["reframeCenterX"].is_number();
        if (ctx && meta && (aspectFill != "off" || hasExplicitCenter)) {
            const double seqAsp = static_cast<double>(ctx->sequenceWidth) / std::max(1, ctx->sequenceHeight);
            const double srcAsp = (meta->width > 0 && meta->height > 0)
                ? (static_cast<double>(meta->width) / static_cast<double>(meta->height)) : seqAsp;
            if (std::abs(seqAsp - srcAsp) > 0.05 || hasExplicitCenter) {
                double cx = 0.5;
                if (hasExplicitCenter) {
                    cx = d["reframeCenterX"].get<double>();
                } else if (aspectFill == "saliency" && ctx->saliencyCenterFn) {
                    cx = ctx->saliencyCenterFn(*meta, inPts, pc.srcTb);
                }
                pc.transformJson = makeCoverTransformJson(ctx->sequenceWidth, ctx->sequenceHeight, meta->width, meta->height, cx);
                pc.hasTransform = true;
            }
        }

        // Built-in 17^3 Rec.709 .cube LUT (Q03 Option A)
        const std::string itemLut = (d.contains("lutPreset") && d["lutPreset"].is_string())
            ? d["lutPreset"].get<std::string>()
            : topLut;
        if (!media::isNoopLutPreset(itemLut)) {
            const media::BuiltinLutSpec* spec = nullptr;
            if (media::isAutoLutPreset(itemLut)) {
                if (meta && meta->logSuspected) {
                    const std::string rec = !meta->recommendedLut.empty() ? meta->recommendedLut : std::string("auto_rec709");
                    spec = media::findBuiltinLut(rec);
                }
            } else {
                spec = media::findBuiltinLut(itemLut);
                if (!spec) {
                    return {{"ok", false}, {"error", {{"code", "invalid_arguments"}, {"decisionId", decisionId}, {"message", "unknown lutPreset: " + itemLut}}}};
                }
            }
            if (spec) {
                pc.transformJson["effects"] = {
                    {"cube", spec->cubeText},
                    {"cubeSha", spec->cubeSha},
                    {"strength", 1.0},
                };
                pc.lutApplied = spec->id;
                pc.hasTransform = true;
            }
        } else if (meta && meta->logSuspected && !hasExplicitTopLut && skillId.empty()) {
            ungradedLogClips.insert(assetId);
        }

        if (d.contains("transitionOut") && d["transitionOut"].is_object()) {
            pc.hasExplicitTx = true;
            pc.txType = d["transitionOut"].value("type", std::string{"dissolve"});
            pc.txFrames = std::clamp<int64_t>(d["transitionOut"].value("durationFrames", defTxFrames), 2, 120);
        }

        plannedClips.push_back(std::move(pc));
        timeline = end;
    }

    // Wire transitions between consecutive clips (explicit transitionOut OR defaultTransition).
    const size_t maxDefaultTxCount = hasDefaultTx && plannedClips.size() > 1
        ? static_cast<size_t>(std::floor((plannedClips.size() - 1) * defTxMaxRatio))
        : 0;
    size_t appliedDefaultTxCount = 0;

    for (size_t i = 0; i < plannedClips.size(); ++i) {
        auto& pc = plannedClips[i];
        const bool hasNext = (i + 1 < plannedClips.size());
        bool wantTx = false;
        std::string txType;
        int64_t txFrames = 0;
        if (pc.hasExplicitTx) {
            if (!hasNext) {
                return {{"ok", false}, {"error", {{"code", "insufficient_transition_headroom"}, {"decisionId", pc.decisionId}, {"message", "transitionOut requires a following clip"}}}};
            }
            wantTx = true;
            txType = pc.txType;
            txFrames = pc.txFrames;
        } else if (hasDefaultTx && hasNext && appliedDefaultTxCount < maxDefaultTxCount) {
            // Space default transitions nicely across the edit (e.g., every cut up to maxRatio).
            wantTx = true;
            txType = defTxType;
            txFrames = defTxFrames;
        }

        if (wantTx) {
            const auto& next = plannedClips[i + 1];
            const int64_t outDur = pc.end - pc.begin;
            const int64_t nextHeadroom = next.srcInSeqFrames;
            if (txFrames > outDur || nextHeadroom < txFrames) {
                if (pc.hasExplicitTx) {
                    return {{"ok", false}, {"error", {{"code", "insufficient_transition_headroom"},
                                                      {"decisionId", pc.decisionId},
                                                      {"requiredFrames", txFrames},
                                                      {"outgoingDuration", outDur},
                                                      {"incomingHeadroom", nextHeadroom},
                                                      {"message", "transition headroom insufficient on outgoing/incoming clip"}}}};
                }
                skippedTransitions.push_back({{"fromClipId", pc.clipId}, {"toClipId", next.clipId}, {"reason", "insufficient_headroom"}});
            } else {
                pc.transformJson["transition"] = {
                    {"id", "tr-" + pc.clipId},
                    {"incoming", next.clipId},
                    {"type", txType},
                    {"frames", txFrames},
                    {"still", false},
                };
                pc.hasTransform = true;
                if (!pc.hasExplicitTx) ++appliedDefaultTxCount;
            }
        }

        if (pc.hasTransform) {
            ops.push_back({
                {"op", "setTransform"},
                {"clipId", pc.clipId},
                {"transform", pc.transformJson},
            });
        }

        nlohmann::json binding = {
            {"decisionId", pc.decisionId},
            {"clipId", pc.clipId},
            {"assetVersionId", pc.assetVersionId},
            {"timeline", {{"begin", pc.begin}, {"end", pc.end}}},
            {"speed", pc.speed},
        };
        if (!pc.lutApplied.empty()) binding["lutApplied"] = pc.lutApplied;
        // Carry original reason/evidence
        for (const auto& e : sorted) {
            if (e.obj->value("decisionId", "") == pc.decisionId) {
                binding["reason"] = e.obj->contains("reason") ? (*e.obj)["reason"] : nlohmann::json(nullptr);
                binding["evidence"] = e.obj->contains("evidence") ? (*e.obj)["evidence"] : nlohmann::json(nullptr);
                break;
            }
        }
        bindings.push_back(std::move(binding));
    }

    nlohmann::json out = {
        {"ok", true},
        {"batch", {
            {"requestId", requestId},
            {"projectId", projectId},
            {"sequenceId", sequenceId},
            {"expectedRevision", expectedRevision},
            {"summary", "planned from roughcut decisions (" + std::to_string(plannedClips.size()) + " clips)"},
            {"operations", ops}
        }},
        {"decisionBindings", bindings},
        {"skipped", skipped},
        {"skippedTransitions", skippedTransitions},
        {"timelineEnd", timeline},
        {"sequenceFps", {{"num", sequenceFps.num}, {"den", sequenceFps.den}}}
    };
    if (!skillId.empty()) out["skillId"] = skillId;
    if (!ungradedLogClips.empty()) {
        out["ungradedLogClips"] = std::vector<std::string>(ungradedLogClips.begin(), ungradedLogClips.end());
        out["colorHint"] = "10-bit Log clips detected with no skill/lutPreset; pass lutPreset='auto' or a style skill to restore Rec.709.";
    }
    return out;
}

}  // namespace manduo::application
