#include "CardReplacement.h"
#include "EditRevert.h"
#include "MotionChangeLog.h"
#include "common/PathUtf8.h"
#include "project/Sha256.h"
#include <algorithm>
#include <filesystem>
#include <unordered_set>

namespace manduo::application {
namespace {
using Json = nlohmann::json;
using Store = project::ProjectStore;

Json failure(const std::string& code, const std::string& message) {
    return {{"ok", false}, {"error", {{"code", code}, {"message", message}}}};
}

Json idSchema() { return {{"type","string"},{"minLength",1}}; }
Json frameSchema() { return {{"type","integer"},{"minimum",0},{"maximum",2147483647}}; }

Json objectSchema(Json properties, Json required) {
    return {{"type","object"},{"additionalProperties",false},
            {"properties",std::move(properties)},{"required",std::move(required)}};
}

// The guard is a compact expected result. The edit receipt independently ties it to
// the actual request. Hash all sequence data, including audio, track state and effects.
std::string sequenceDigest(const Sequence& seq) {
    return project::sha256Bytes(toJson(seq).dump());
}

bool online(const Store& store, const project::AssetVersionRecord& asset) {
    std::error_code ec;
    if (asset.originalPath && !asset.originalPath->empty()
            && std::filesystem::is_regular_file(pathFromUtf8(*asset.originalPath), ec))
        return true;
    return asset.relativePath && !asset.relativePath->empty()
        && std::filesystem::is_regular_file(store.root()/pathFromUtf8(*asset.relativePath), ec);
}

Json checkAsset(Store& store, const Id& id, const Rational& fps, int64_t frames) {
    auto rec = store.getAsset(id);
    if (!rec || !rec->kind || rec->kind == project::MediaKind::Audio)
        return failure("card_asset_invalid","Import a video or still image for " + id);
    if (!online(store,*rec))
        return failure("card_asset_offline","Restore missing media for " + id);
    if (rec->kind == project::MediaKind::Video && rec->frames(fps) < frames)
        return failure("card_asset_short","Card exceeds source duration: " + id);
    return nullptr;
}
} // namespace

Json cardPlanSchema() {
    const auto card = objectSchema({
        {"trackId",idSchema()}, {"clipId",idSchema()}, {"assetVersionId",idSchema()},
        {"begin",frameSchema()}, {"end",frameSchema()}
    }, {"trackId","clipId","assetVersionId","begin","end"});
    return objectSchema({
        {"projectId",idSchema()}, {"sequenceId",idSchema()}, {"workspaceId",idSchema()},
        {"expectedRevision",{{"type","integer"},{"minimum",0}}}, {"requestId",idSchema()},
        {"begin",frameSchema()}, {"end",frameSchema()},
        {"includeBatch",{{"type","boolean"},{"default",true},{"description","Set false to return a session planRef without the full batch."}}},
        {"removeClipIds",{{"type","array"},{"items",idSchema()}}},
        {"cards",{{"type","array"},{"items",card},{"minItems",1}}}
    }, {"projectId","sequenceId","expectedRevision","requestId","begin","end","removeClipIds","cards"});
}

Json cardVerifySchema() {
    const auto guard = objectSchema({
        {"projectId",idSchema()}, {"sequenceId",idSchema()}, {"workspaceId",idSchema()},
        {"expectedRevision",{{"type","integer"},{"minimum",0}}}, {"requestId",idSchema()},
        {"cardCount",{{"type","integer"},{"minimum",1}}}, {"sequenceDigest",idSchema()}
    }, {"projectId","sequenceId","expectedRevision","requestId","cardCount","sequenceDigest"});
    return objectSchema({{"sequenceId",idSchema()},{"guard",guard}}, {"sequenceId","guard"});
}

Json planCardReplacement(Store& store, const Sequence& seq, const Json& args) {
    if (args.at("projectId") != store.projectId() || args.at("sequenceId") != seq.sequenceId)
        return failure("project_mismatch","Reopen the intended project and sequence.");
    if (args.at("expectedRevision") != seq.revision)
        return failure("revision_conflict","Sequence changed. Read the latest timeline before planning.");
    if (lookupEditReceipt(store,args.at("requestId").get<Id>()).at("found").get<bool>())
        return failure("request_already_committed","Inspect the existing edit receipt. Do not resubmit.");
    const auto begin = args.at("begin").get<int64_t>();
    const auto end = args.at("end").get<int64_t>();
    if (begin < 0 || end <= begin || seq.frameRate.num <= 0 || seq.frameRate.den <= 0)
        return failure("invalid_card_range","Use an increasing half-open interval in sequence frames.");

    std::unordered_set<Id> remove, used;
    for (const auto& id : args.at("removeClipIds"))
        if (!remove.insert(id.get<Id>()).second)
            return failure("duplicate_removal","List each old clip only once.");
    // Deleting a referenced clip would also orphan its captions or markers.
    // The native edit engine drops such bindings on the last step.
    auto bound = [&](const auto& item) {
        return item.binding == "clip" && remove.contains(item.clipId);
    };
    if (std::any_of(seq.captions.begin(),seq.captions.end(),bound) ||
        std::any_of(seq.markers.begin(),seq.markers.end(),bound))
        return failure("card_annotation_bound","Rebind the selected cards' captions or markers before replacing them.");
    for (const auto& track : seq.videoTracks) {
        for (const auto& clip : track.clips) {
            const auto& fx = clip.transform.transition;
            if (!fx.id.empty() && !remove.contains(clip.clipId) && remove.contains(fx.incoming))
                return failure("card_transition_bound","Replacement would remove a transition on " + clip.clipId);
        }
    }
    Json operations = Json::array();
    for (const auto& track : seq.audioTracks)
        for (const auto& clip : track.clips) used.insert(clip.clipId);
    for (const auto& track : seq.videoTracks) {
        for (const auto& clip : track.clips) {
            used.insert(clip.clipId);
            if (!remove.erase(clip.clipId)) continue;
            if (track.locked || !clip.pictureOnly || clip.linkGroupId ||
                clip.timeline.begin < begin || clip.timeline.end > end)
                return failure("protected_clip","Remove only unlocked, unlinked pictures entirely inside the interval: " + clip.clipId);
            operations.push_back({{"op","deleteClip"},{"clipId",clip.clipId}});
        }
    }
    if (!remove.empty())
        return failure("unknown_video_clip","Not an existing video clip: " + *remove.begin());

    const Json timeBase = {{"num",seq.frameRate.den},{"den",seq.frameRate.num}};
    auto cursor = begin;
    for (const auto& card : args.at("cards")) {
        const auto a = card.at("begin").get<int64_t>();
        const auto b = card.at("end").get<int64_t>();
        if (a != cursor || b <= a || b > end)
            return failure("card_coverage","Expected the next card at frame " + std::to_string(cursor));
        const auto id = card.at("clipId").get<Id>();
        const auto tid = card.at("trackId").get<Id>();
        const auto asset = card.at("assetVersionId").get<Id>();
        if (id.empty() || !used.insert(id).second)
            return failure("duplicate_clip","Use a fresh clipId: " + id);
        const auto tr = std::find_if(seq.videoTracks.begin(),seq.videoTracks.end(),
                                    [&](const Track& t){ return t.trackId == tid; });
        if (tr == seq.videoTracks.end() || tr->locked || tr->hidden)
            return failure("unavailable_track","Use a visible, unlocked video track: " + tid);
        auto error = checkAsset(store, asset, seq.frameRate, b-a);
        if (!error.is_null()) return error;
        operations.push_back({{"op","insertClip"},{"pictureOnly",true},{"trackId",tid},
            {"clipId",id},{"assetVersionId",asset},{"timeline",{{"begin",a},{"end",b}}},
            {"sourceStart",{{"pts",0},{"timeBase",timeBase}}},
            {"sourceEnd",{{"pts",b-a},{"timeBase",timeBase}}}});
        cursor = b;
    }
    if (cursor != end)
        return failure("card_coverage","Missing card coverage after frame " + std::to_string(cursor));
    Json batch = {{"projectId",store.projectId()},{"sequenceId",seq.sequenceId},
                  {"expectedRevision",seq.revision},{"requestId",args.at("requestId")},
                  {"operations",std::move(operations)}};
    // Native non-ripple insert rejects collisions with every retained clip.
    auto predicted = applyForStore(store.raw(),seq,batchFromJson(batch));
    if (!predicted.ok) return failure(predicted.error.code,predicted.error.message);
    predicted.sequence.revision = seq.revision + 1;
    Json guard = {{"projectId",store.projectId()},{"sequenceId",seq.sequenceId},
                  {"expectedRevision",seq.revision},{"requestId",args.at("requestId")},
                  {"cardCount",args.at("cards").size()},
                  {"sequenceDigest",sequenceDigest(predicted.sequence)}};
    if (args.contains("workspaceId")) guard["workspaceId"] = args.at("workspaceId");
    return {{"ok",true},{"batch",std::move(batch)},{"guard",std::move(guard)}};
}

Json verifyCardReplacement(Store& store, const Sequence& seq, const Json& args) {
    const auto& guard = args.at("guard");
    if (guard.at("projectId") != store.projectId() || args.at("sequenceId") != seq.sequenceId
        || guard.at("sequenceId") != seq.sequenceId)
        return failure("project_mismatch","Verify the original project and sequence.");
    const Json receipt = lookupEditReceipt(store,guard.at("requestId").get<Id>());
    if (!receipt.at("found").get<bool>())
        return failure("edit_receipt_missing","Inspect the request status before retrying.");
    if (receipt.at("sequenceId") != seq.sequenceId || receipt.at("revision") != seq.revision
        || seq.revision < 1 || guard.at("expectedRevision") != seq.revision - 1)
        return failure("revision_conflict","Revision changed. Inspect edit history before retrying.");
    if (guard.at("sequenceDigest") != sequenceDigest(seq))
        return failure("card_result_mismatch","Clip, audio or sequence state differs from the planned edit.");
    const auto& inserted = receipt.at("newClipIds");
    if (guard.at("cardCount") != inserted.size())
        return failure("card_count_mismatch","Unexpected number of inserted cards in the edit receipt.");
    auto ids = inserted.get<std::unordered_set<Id>>();
    for (const auto& track : seq.videoTracks) {
        for (const auto& clip : track.clips) {
            if (!ids.erase(clip.clipId)) continue;
            auto error = checkAsset(store, clip.assetVersionId, seq.frameRate, clip.timeline.duration());
            if (!error.is_null()) return error;
        }
    }
    if (!ids.empty()) return failure("card_missing","Inserted clip not found on a video track.");
    return {{"ok",true},{"verified",true},{"revision",seq.revision},{"cardCount",inserted.size()}};
}
} // namespace manduo::application
