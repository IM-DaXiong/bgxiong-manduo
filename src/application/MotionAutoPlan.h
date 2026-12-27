#pragma once

#include <nlohmann/json.hpp>
#include <map>
#include <set>
#include <stdexcept>
#include <string>

namespace manduo::motion {
using Json = nlohmann::json;

// Keep the user's order and repetitions. Only IDs discovered on this host can
// be submitted, even when a cached panel belongs to an older host generation.
inline void checkOrder(const Json& request, const Json& catalog) {
    if (!request.contains("templateSequence")) return;
    if (catalog.value("templateSequence",false)!=true) throw std::runtime_error("motion_sequence_unsupported");
    const auto& order=request.at("templateSequence");
    if (!order.is_array() || order.empty()) throw std::runtime_error("motion_invalid_template_sequence");
    std::set<std::string> installed,withVideo;
    for (const auto& t:catalog.at("templates"))
        if (t.is_object() && t.value("sequenceEligible",false)) {
            const auto id=t.at("templateId").get<std::string>();
            installed.insert(id);
            if (!t.at("spec").at("slots").empty()) withVideo.insert(id);
        }
    for (const auto& id:order) {
        if (!id.is_string() || !installed.contains(id.get<std::string>()))
            throw std::runtime_error("motion_invalid_template_sequence");
        if (withVideo.contains(id.get<std::string>()) && !request.value("visionEnabled",false))
            throw std::runtime_error("motion_visual_model_required");
    }
}

// The host returns cards as a map keyed by opaque IDs. The sequence contract
// is in timeline order, never map iteration order or asynchronous render order.
inline Json checkedCards(const Json& plan, const Json& request, const Json& media, const Json& catalog) {
    const auto& cards=plan.at("cards");
    if (!cards.is_object() || cards.empty()) throw std::runtime_error("motion_empty_plan");
    const bool visual=request.value("visionEnabled",false);
    const bool defaultVision=visual && !request.contains("director") && !request.contains("templateSequence");
    std::map<std::string,std::string> digests;
    for (const auto& m:media)
        if (m.value("sourceKind","")=="manduoLibrary" && m.value("readability","")=="ready" &&
            m.value("mediaKind","")=="video")
            digests.emplace(m.at("assetId").get<std::string>(),m.at("contentDigest").get<std::string>());
    std::map<int64_t,std::string> order;
    // The same source can be registered with several asset IDs. For natural
    // language selection retain its half-open intervals across all cards.
    std::multimap<std::string,std::pair<int64_t,int64_t>> segments;
    Json expected=Json::object();
    for (const auto& [id,card]:cards.items()) {
        const auto name=card.at("templateId").get<std::string>();
        const auto start=card.at("timelineStartFrame").get<int64_t>();
        if (id.empty() || card.at("cardId")!=id || start<0 || !order.emplace(start,name).second)
            throw std::runtime_error("motion_template_sequence_changed");
        std::set<std::string> slots;
        std::set<std::string> shots;
        if (!defaultVision) segments.clear();
        if (card.contains("bindings") && !card.at("bindings").is_array())
            throw std::runtime_error("motion_invalid_binding");
        for (const auto& b:card.value("bindings",Json::array())) {
            const auto key=b.at("assetId").get<std::string>();
            if (!digests.contains(key) || digests.at(key).empty() || b.at("sourceDigest")!=digests.at(key) ||
                !b.value("muted",false) || !slots.insert(b.at("slot").get<std::string>()).second)
                throw std::runtime_error("motion_invalid_binding");
            if (visual) {
                const auto shot=b.value("shotId","");
                const auto begin=b.at("sourceIn").get<int64_t>();
                const auto end=b.at("sourceOut").get<int64_t>();
                if (b.value("evidenceKind","")!="visualShot" || shot.empty() ||
                    begin<0 || begin>=end) throw std::runtime_error("motion_visual_evidence_missing");
                if (!shots.insert(shot).second)
                    throw std::runtime_error(defaultVision ? "motion_duplicate_shot" : "motion_visual_evidence_missing");
                const auto& digest=digests.at(key);
                const auto [first,last]=segments.equal_range(digest);
                for (auto it=first;it!=last;++it)
                    if (it->second.first<end && begin<it->second.second)
                        throw std::runtime_error(defaultVision ? "motion_duplicate_shot" : "motion_invalid_binding");
                segments.emplace(digest,std::make_pair(begin,end));
            }
        }
        if (catalog.contains("templates")) {
            bool found=false;
            for (const auto& item:catalog.at("templates")) {
                if (!item.is_object() || item.value("templateId","")!=name ||
                    item.at("digest")!=card.at("templateDigest")) continue;
                found=true;
                if (item.at("spec").value("slots",std::set<std::string>{})!=slots)
                    throw std::runtime_error("motion_invalid_binding");
                break;
            }
            if (!found) throw std::runtime_error("motion_template_sequence_changed");
        }
        expected[id]={{"templateId",name},{"digest",card.at("templateDigest")},
                      {"startFrame",start},{"durationFrames",card.at("durationFrames")}};
    }
    Json actual=Json::array();
    for (const auto& [start,name]:order) actual.push_back(name);
    if (request.contains("templateSequence") && request.at("templateSequence")!=actual)
        throw std::runtime_error("motion_template_sequence_changed");
    return expected;
}

inline void checkScenes(const Json& expected,const Json& scenes) {
    if (!expected.is_object() || !scenes.is_array() || expected.empty() || scenes.size()!=expected.size())
        throw std::runtime_error("motion_template_sequence_changed");
    std::set<std::string> seen;
    for (const auto& scene:scenes) {
        const auto id=scene.at("cardId").get<std::string>();
        if (!seen.insert(id).second || !expected.contains(id) ||
            expected.at(id).at("startFrame")!=scene.at("startFrame") ||
            expected.at(id).at("durationFrames")!=scene.at("durationFrames"))
            throw std::runtime_error("motion_template_sequence_changed");
    }
}
} // namespace manduo::motion
