#include "application/CreatorProcess.h"
#include "application/MotionProjectClient.h"
#include "application/MotionMediaCatalog.h"
#include "application/MotionCards.h"
#include "application/MotionChangeLog.h"
#include "application/MotionAutoPlan.h"
#include <QUrl>
#include "application/MotionReferences.h"
#include "common/PathUtf8.h"
#include "project/ProjectStore.h"
#include "project/Sha256.h"

#include <QDateTime>
#include <QFileInfo>
#include <QLockFile>
#include <QProcess>
#include <QThread>
#include <QSaveFile>
#include <set>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace manduo {
namespace {
using Json = nlohmann::json;
using Store = project::ProjectStore;
using Client = MotionProjectClient;

Json failure(const std::string& code) {
    return {{"ok",false},{"code",code},{"timelineChanged",false}};
}

Json creator(QStringList cmd,const std::string& input={}) {
    return application::creatorProcess(cmd,input,false);
}

Json media(Store& store, const Sequence& seq) {
    project::SearchQuery query;
    query.limit = -1;
    std::vector<MotionMediaItem> items;
    for (const auto& item : store.binPage(query,Json::object())) {
        const auto& a = item.asset;
        MotionMediaItem m;
        m.assetId = a.assetVersionId;
        m.externalMediaId = a.mediaObjectId.value_or("");
        m.mediaKind = a.kindName();
        m.sourceKind = "manduoLibrary";
        m.displayName = a.alias;
        m.contentDigest = a.sha256.value_or("");
        m.width = a.width.value_or(0);
        m.height = a.height.value_or(0);
        m.durationUnits = a.frames(seq.frameRate);
        m.hasAudio = a.hasAudio;
        m.readability = "ready";
        std::error_code ec;
        if (!a.originalPath || !std::filesystem::is_regular_file(pathFromUtf8(*a.originalPath),ec)) {
            m.readability = "excluded";
            m.excludeReason = "media_offline";
        }
        if (m.contentDigest == "unknown") m.contentDigest.clear();
        items.push_back(std::move(m));
    }
    return {{"items",MotionMediaCatalog::toJsonArray(MotionMediaCatalog::filterAuthorized(items))},
            {"fps",{{"num",seq.frameRate.num},{"den",seq.frameRate.den}}}};
}

std::string externalProjectId(Store& store) {
    auto* db = store.raw();
    auto table = project::prepare(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='motion_instance'");
    int rc = sqlite3_step(table.get());
    project::check(rc,db,"read motion instance");
    if (rc == SQLITE_DONE) return store.projectId();
    auto id = project::prepare(db,"SELECT uid FROM motion_instance WHERE id=1");
    if (sqlite3_step(id.get()) != SQLITE_ROW) throw std::runtime_error("motion_missing_instance");
    return store.projectId() + "-" + project::columnText(id.get(),0);
}

Json inventory(Store& store, const Sequence& seq, const std::string& scope) {
    std::vector<MotionReferenceRecord> refs;
    std::set<Id> found;
    bool complete = true;
    // Keep bin, removed items and undo history protected independently from
    // their visible clips. A failed read must not become an empty inventory.
    project::SearchQuery query;
    query.limit = -1;
    for (bool removed : {false,true}) {
        for (const auto& item : store.binPage(query,{{"removed",removed}})) {
            const auto& a = item.asset;
            if (!a.assetVersionId.starts_with("motion-")) continue;
            const auto origin = Json::parse(a.intent.value_or(""),nullptr,false);
            if (!origin.is_object() || !origin.contains("bundleId") || !origin["bundleId"].is_string()
                || origin["bundleId"].empty() || "motion-" + project::sha256Bytes(origin.dump()) != a.assetVersionId) {
                complete = false;
                continue;
            }
            found.insert(a.assetVersionId);
            MotionReferenceRecord r;
            r.holderKind = "manduoProject";
            r.holderId = scope + ":asset:" + a.assetVersionId;
            r.objectId = r.bundleId = origin.at("bundleId").get<std::string>();
            refs.push_back(r);
            for (const auto& track : seq.videoTracks) {
                for (const auto& clip : track.clips) {
                    if (clip.assetVersionId != a.assetVersionId) continue;
                    r.holderId = scope + ":clip:" + clip.clipId;
                    r.startFrame = clip.timeline.begin;
                    r.endFrame = clip.timeline.end;
                    refs.push_back(r);
                }
            }
        }
    }
    for (const auto& track : seq.videoTracks)
        for (const auto& clip : track.clips)
            if (clip.assetVersionId.starts_with("motion-") && !found.contains(clip.assetVersionId)) complete = false;
    // Cards that undo can restore stay protected even while they are off the timeline.
    {
        auto hist = project::prepare(store.raw(), "SELECT snapshot_json FROM history_stack");
        while (sqlite3_step(hist.get()) == SQLITE_ROW) {
            const auto snap = Json::parse(project::columnText(hist.get(), 0), nullptr, false);
            if (!snap.is_object() || !snap.contains("videoTracks")) continue;
            for (const auto& track : snap.at("videoTracks")) {
                if (!track.contains("clips")) continue;
                for (const auto& clip : track.at("clips")) {
                    const auto assetId = clip.value("assetVersionId", "");
                    if (!assetId.starts_with("motion-") || found.contains(assetId)) continue;
                    const auto asset = store.getAsset(assetId);
                    if (!asset || !asset->intent) { complete = false; continue; }
                    const auto origin = Json::parse(*asset->intent, nullptr, false);
                    if (!origin.is_object() || !origin.contains("bundleId")) { complete = false; continue; }
                    found.insert(assetId);
                    MotionReferenceRecord r;
                    r.holderKind = "manduoProject";
                    r.holderId = scope + ":undo:" + assetId;
                    r.objectId = r.bundleId = origin.at("bundleId").get<std::string>();
                    refs.push_back(r);
                }
            }
        }
    }
    auto payload = MotionReferences::toJson(MotionReferences::buildInventory(
        seq.sequenceId,refs,complete,QDateTime::currentMSecsSinceEpoch(),"manduo_incomplete_origin"));
    payload["endpointScopeId"] = scope;
    return payload;
}

// Persist only acknowledgement identity. The underlying project is the durable
// source of receipts. Rebuild from it after reconnect instead of replaying JSON,
// commands or media from a potentially stale project copy.
Json sync(Store& store, const Sequence& seq, int64_t revision, bool send, bool online) {
    const auto scope = externalProjectId(store) + ":" + seq.sequenceId;
    const auto key = project::sha256Bytes(scope + "\n" + qEnvironmentVariable("BGXIONG_CREATOR_DATA_ROOT").toStdString());
    const auto ackPath = QString::fromStdString(pathToUtf8(store.root() / (".motion-" + key + ".ack")));
    QLockFile lock(ackPath + ".lock");
    if (send && !lock.tryLock(0)) return failure("motion_sync_busy");
    auto payload = inventory(store,seq,scope);
    auto stable = payload;
    stable.erase("capturedAtMs");
    const std::string id = project::sha256Bytes(key + stable.dump() + std::to_string(revision));
    QFile ack(ackPath);
    const bool confirmed = !QFileInfo(ackPath).isSymLink() && ack.open(QIODevice::ReadOnly)
                            && ack.read(65).toStdString() == id;
    ack.close();
    MotionProjectClient client;
    if (!confirmed && (!payload["references"].empty() || payload["state"] != "enumerated")) client.enqueueOfflineReceipt({id,"motion.referenceSync",payload,QDateTime::currentMSecsSinceEpoch()});
    const bool pending = !client.pendingReceipts().empty();
    Json out{{"ok",true},{"data",payload},{"receiptId",id},{"pending",pending},{"timelineChanged",false}};
    if (store.currentRevision() != revision) return failure("motion_revision_changed");
    if (!send) return out;
    if (!online) {
        out["ok"] = false;
        out["code"] = "motion_reconcile_unavailable";
        return out;
    }
    // Explicit reconciliation also checks for a host reset, even after a local ack.
    auto request = payload;
    // Keep the native receipt intact. Creator accepts only its declared envelope.
    request.erase("schemaVersion");
    request.erase("sequenceId");
    if (request.at("reason").is_null()) request.erase("reason");
    request["requestId"] = id;
    auto result = creator({"call","motion.storage.reconcile","--file","-"},request.dump());
    out["host"] = result;
    if (!result.value("ok",false) || !result.contains("data") || !result.at("data").contains("referenceRevision")
        || result["data"].value("released",0) != 0 || result["data"].value("markedUnknown",0) != 0
        || result["data"].value("addedOrRefreshed",size_t(0)) != payload["references"].size()
        || payload["state"] != "enumerated") {
        out["ok"] = false;
        out["code"] = "motion_reconcile_unconfirmed";
        return out;
    }
    if (store.currentRevision() != revision) return failure("motion_revision_changed");
    QSaveFile file(ackPath);
    if (QFileInfo(ackPath).isSymLink() || !file.open(QIODevice::WriteOnly) ||
        file.write(id.data(),qint64(id.size())) != qint64(id.size()) || !file.commit())
        return failure("motion_receipt_not_saved");
    out["pending"] = false;
    return out;
}
// Use the same local snapshot for planning, preview and placement. Captions
// are half-open project frames. Titles and hidden cues are not spoken text.
int64_t videoEnd(const Sequence& seq) {
    int64_t end=0;
    for (const auto& track:seq.videoTracks)
        for (const auto& clip:track.clips) end=std::max(end,clip.timeline.end);
    return end;
}

Json captureSelection(Store& store,const Sequence& seq,int64_t revision) {
    const auto end=videoEnd(seq);
    Json cues=Json::array();
    size_t index=0;
    for (const auto& cue:seq.captions) {
        ++index;
        if (cue.title || !cue.visible || QString::fromStdString(cue.text).trimmed().isEmpty()) continue;
        if (cue.begin<0 || cue.end<=cue.begin || cue.end>end) throw std::runtime_error("motion_caption_outside_video");
        cues.push_back({{"cueId","caption-"+std::to_string(index)},{"startFrame",cue.begin},
            {"endFrame",cue.end},{"text",cue.text}});
    }
    if (end<=0) throw std::runtime_error("motion_video_required");
    return {{"hostKind","manduo"},{"projectId",externalProjectId(store)},{"timelineId",seq.sequenceId},
        {"revision",revision},{"fpsNum",seq.frameRate.num},{"fpsDen",seq.frameRate.den},{"durationFrames",end},{"cues",cues}};
}

Json selectedVideoIds(Store& store,const Sequence& seq,const Json& ids) {
    if (!ids.is_array() || ids.empty()) throw std::runtime_error("motion_select_assets");
    std::set<std::string> ready;
    const auto catalog=media(store,seq);
    for (const auto& m:catalog.at("items")) {
        const auto id=m.at("assetId").get<std::string>();
        if (m.at("readability")=="ready" && m.at("mediaKind")=="video" && !id.starts_with("motion-"))
            ready.insert(id);
    }
    for (const auto& id:ids)
        if (!id.is_string() || !ready.erase(id.get<std::string>())) throw std::runtime_error("motion_asset_excluded");
    return ids;
}

Json automatic(Store& store,const Sequence& seq,const Json& args,const Json& params,bool apply) {
    static const std::set<std::string> fields{"assetIds","requestId","userBrief","density","director","visionEnabled","allowedCategories","templateSequence"};
    for (const auto& [k,_]:params.items()) if (!fields.contains(k)) return failure("motion_invalid_auto_params");
    if (!params.contains("requestId") || !params["requestId"].is_string() ||
        params["requestId"].get_ref<const std::string&>().empty()) return failure("motion_request_required");
    const auto rev=args.at("expectedRevision").get<int64_t>();
    auto shot=captureSelection(store,seq,rev);
    if (!params.contains("assetIds")) return failure("motion_select_assets");
    const auto ids=selectedVideoIds(store,seq,params.at("assetIds"));
    const auto track="motion-"+project::sha256Bytes(seq.sequenceId).substr(0,16);
    for (const auto& t:seq.videoTracks)
        if (t.trackId==track && !t.clips.empty()) return failure("motion_existing_placement");
    const auto digest=project::sha256Bytes(shot.dump());
    auto submit=[&](const char* action,Json input) -> Json {
        if (store.currentRevision()!=rev || captureSelection(store,store.loadSequence(seq.sequenceId),rev)!=shot)
            return failure("motion_revision_changed");
        auto next=args;
        next["action"]=action;
        next["params"]=std::move(input);
        return Client::request(store,next);
    };
    auto capabilities=submit("motion.packaging.capabilities",Json::object());
    if (!capabilities.value("ok",false)) return capabilities;
    const auto& catalog=capabilities.at("data");
    motion::checkOrder(params,catalog);
    auto opened=submit("motion.project.open",{{"createIfMissing",true},{"displayName",store.projectId()}});
    if (!opened.value("ok",false)) return opened;
    const auto& current=opened.at("data");
    const auto& projectRow=current.at("project");
    if (projectRow.at("hostKind")!="manduo" || projectRow.at("externalProjectUid")!=shot.at("projectId")
        || projectRow.at("timelineUid")!=seq.sequenceId) return failure("motion_project_changed");
    const auto& pid=projectRow.at("motionProjectId");
    const auto& sid=current.at("source").at("sourceId");
    Json indexInput{{"motionProjectId",pid},{"assetIds",ids}};
    // Automatic visual selection inspects real frames during planning, not OCR at index time.
    auto indexed=submit("motion.packaging.media.index",indexInput);
    if (!indexed.value("ok",false)) return indexed;
    std::set<std::string> approved;
    for (const auto& item:indexed.at("data").at("items"))
        if (item["readability"]=="ready" && item["sourceKind"]=="manduoLibrary" && item["mediaKind"]=="video")
            approved.insert(item.at("assetId").get<std::string>());
    for (const auto& id:ids) if (!approved.contains(id.get<std::string>())) return failure("motion_asset_excluded");
    auto specification=params;
    specification["motionProjectId"]=pid;
    specification["sourceId"]=sid;
    specification["expectedRevision"]=current.at("source").at("draftRevision");
    if (!specification.contains("density")) specification["density"]="standard";
    auto plan=submit("motion.packaging.plan.create",specification);
    if (!plan.value("ok",false)) return plan;
    const auto& data=plan.at("data");
    plan["timelineChanged"]=false;
    if (data.value("status","")=="zeroCandidates") return plan;
    if (data.at("sourceId")!=sid || data.at("plan").at("cards").empty()) return failure("motion_empty_plan");
    const auto checks=motion::checkedCards(data.at("plan"),params,indexed.at("data").at("items"),catalog);
    Json preview{{"expectedCards",checks},{"motionProjectId",pid},{"sourceId",sid},{"packagingPlanId",data.at("packagingPlanId")},
        {"draftRevision",data.at("draftRevision")},{"planRevision",data.at("planRevision")},
        {"localSnapshot",digest},{"requestId",params.at("requestId")}};
    if (catalog.value("previewFailureStatus",false)) preview["previewFailureStatus"]=true;
    plan["previewParams"]=preview;
    if (!apply) {
        auto active=submit("motion.project.get",{{"motionProjectId",pid},{"sourceId",sid}});
        if (!active.value("ok",false)) return active;
        const auto& opened=active.at("data");
        if (opened.at("source").at("activePlanId")!=data.at("packagingPlanId") ||
            opened.at("draft").at("latestValidRevision")!=data.at("draftRevision"))
            return failure("motion_revision_changed");
        plan["draft"]=opened.at("draft");
        return plan;
    }
    // A render may outlive inference by many minutes. Follow only this job
    // until its host reports a terminal state or the caller stops waiting.
    std::string renderJob;
    for (;;) {
        auto result=submit("motion.packaging.preview",preview);
        if (!result.value("ok",false)) {
            // The host may already have accepted work. Only our local timeline
            // is known untouched. Preserve its error and the exact frozen plan.
            result["timelineChanged"]=false;
            result["planning"]=data;
            result["previewParams"]=preview;
            return result;
        }
        const auto& state=result.at("data");
        const auto& status=state.at("status");
        const auto job=state.value("jobId","");
        if ((!renderJob.empty() && job!=renderJob) || (status=="rendering" && job.empty())
            || QThread::currentThread()->isInterruptionRequested() || (status!="ready" && status!="failed" && status!="rendering")) {
            auto pending=failure("motion_preview_pending");
            pending["previewParams"]=preview;
            pending["planning"]=data;
            pending["data"]=state;
            return pending;
        }
        renderJob=job;
        if (status=="failed") {
            result["ok"]=false;
            result["code"]="motion_render_failed";
            result["timelineChanged"]=false;
            result["planning"]=data;
            result["previewParams"]=preview;
            return result;
        }
        if (status=="ready") {
            preview["confirmedBundleId"]=result.at("data").at("bundleId");
            auto placed=submit("local.place",preview);
            placed["planning"]=data;
            placed["previewParams"]=preview;
            return placed;
        }
        QThread::msleep(1800);
    }
}


} // namespace

Json MotionProjectClient::request(Store& store, const Json& args) try {
    const auto requested = args.at("action").get<std::string>();
    const bool place = requested == "local.place";
    const bool autoPlan=requested=="local.autoPlan" || requested=="local.autoPlace";
    const std::string action = autoPlan ? "motion.packaging.plan.create" : place ? "motion.packaging.preview" : requested;
    const auto revision = store.currentRevision();
    const auto ids = store.sequenceIds();
    if (ids.empty()) return failure("motion_missing_sequence");
    auto seqId=args.value("sequenceId","");
    if (!args.contains("sequenceId")) {
        try {seqId=store.resolveSequence();}
        catch (const std::exception&) {return failure("motion_target_required");}
    }
    if (args.value("projectId",store.projectId()) != store.projectId()) return failure("motion_project_changed");
    if (args.value("expectedRevision",revision) != revision) return failure("motion_revision_changed");
    if (std::find(ids.begin(),ids.end(),seqId)==ids.end()) return failure("motion_sequence_changed");
    const auto seq = store.loadSequence(seqId);
    if (action == "local.media") return {{"ok",true},{"data",media(store,seq)}};
    if (action == "local.references") return sync(store,seq,revision,false,false);
    if (action == "local.changes") {
        auto page = application::readMotionChanges(store, args.value("params", Json::object()));
        page["timelineChanged"] = false;
        return page;
    }
    if (action == "local.changesAck") {
        const auto params = args.value("params", Json::object());
        if (!params.contains("cursor") || !params["cursor"].is_number_integer()) return failure("motion_cursor_invalid");
        auto acked = application::ackMotionChanges(store, params["cursor"].get<int64_t>(), "manduo");
        acked["timelineChanged"] = false;
        return acked;
    }
    if (action == "local.sync") {
        const bool online = !(qEnvironmentVariableIsSet("BGXIONG_CREATOR_READ_ONLY")
                              && qEnvironmentVariable("BGXIONG_CREATOR_READ_ONLY") != "0");
        auto flushed = application::flushMotionPending(store, online, &MotionProjectClient::request);
        flushed["timelineChanged"] = false;
        return flushed;
    }
    const bool readonly = qEnvironmentVariableIsSet("BGXIONG_CREATOR_READ_ONLY")
                          && qEnvironmentVariable("BGXIONG_CREATOR_READ_ONLY") != "0";
    if (action != "capabilities") {
        if (!isAllowedHostAction(action)) return failure("motion_action_denied");
        if (readonly && !readOnlyAction(action)) return failure("motion_read_only");
        if (!args.contains("projectId") || !args.contains("sequenceId") || !args.contains("expectedRevision")
            || !args.at("expectedRevision").is_number_integer()) return failure("motion_target_required");
    }
    auto catalog = creator({"tools","--domain","motion"});
    std::set<std::string> allowed;
    if (catalog.contains("tools") && catalog["tools"].is_array() && catalog.value("ok",true)) {
        for (const auto& tool : catalog["tools"]) {
            auto name = tool.at("toolId").get<std::string>();
            if (isAllowedHostAction(name) && (!readonly || (readOnlyAction(name) && !tool.value("mutates",true))))
                allowed.insert(name);
        }
    }
    if (allowed.contains("motion.packaging.media.index")) {
        bool freeze = false;
        for (const auto& tool : catalog["tools"])
            if (tool.at("toolId") == "motion.asset.freeze") freeze = true;
        if (!freeze) allowed.erase("motion.packaging.media.index");
    }
    const bool automaticAvailable=allowed.contains("motion.packaging.capabilities") && allowed.contains("motion.project.open") && allowed.contains("motion.project.get")
        && allowed.contains("motion.packaging.media.index") && allowed.contains("motion.packaging.plan.create")
        && allowed.contains("motion.packaging.preview") && allowed.contains("motion.packaging.preflight");
    if (action == "capabilities") {
        Json result{{"ok",true},{"projectId",store.projectId()},{"sequenceId",seqId},{"expectedRevision",revision},
                    {"readOnly",readonly},{"externalProjectUid",externalProjectId(store)},{"hostConnected",!allowed.empty()},{"actions",allowed}};
        if (automaticAvailable) {
            std::set<std::string> ids;
            for (const auto& track:seq.videoTracks)
                if (!track.hidden) for (const auto& clip:track.clips)
                    if (clip.enabled && !clip.assetVersionId.starts_with("motion-")) ids.insert(clip.assetVersionId);
            result["timelineVideoAssetIds"]=ids;
            result["automaticAvailable"]=true;
        }
        if (allowed.empty()) result["code"] = catalog.value("code","motion_no_permitted_tools");
        return result;
    }
    auto params = args.value("params",Json::object());
    if (!params.is_object()) return failure("motion_invalid_params");
    if (store.currentRevision() != revision) return failure("motion_revision_changed");
    if (action == "motion.storage.reconcile") {
        if (!params.empty()) return failure("motion_local_inventory_only");
        return sync(store,seq,revision,true,allowed.contains(action));
    }
    if (!allowed.contains(action)) return failure("motion_tool_unavailable");
    if (autoPlan) {
        if (!automaticAvailable) return failure("motion_tool_unavailable");
        return automatic(store,seq,args,params,requested=="local.autoPlace");
    }
    if (action == "motion.project.open") {
        if (params.contains("identity") || params.contains("source")) return failure("motion_local_identity_only");
        params["identity"] = {{"hostKind","manduo"},{"libraryStableId","manduo"},
                              {"externalProjectUid",externalProjectId(store)},{"timelineUid",seqId}};
        params["source"] = {{"sourceKind","subtitle"},{"trackKey","captions"},
                            {"trackUid",seqId+":captions"},{"displayName","字幕"}};
    }
    if (action=="motion.packaging.plan.create" || action=="motion.packaging.plan.reselect") {
        if (params.contains("selection") || params.contains("target") || params.contains("manduoSelection"))
            return failure("motion_local_target_only");
        if (params.value("manualPlan",Json{}).is_null()) {
            if (!params.contains("assetIds")) return failure("motion_select_assets");
            auto captured=captureSelection(store,seq,revision);
            captured["assetIds"]=selectedVideoIds(store,seq,params.at("assetIds"));
            if (params.contains("templateSequence")) {
                const auto& order=params.at("templateSequence");
                if (!order.is_array() || order.empty()) return failure("motion_invalid_template_sequence");
                for (const auto& id:order)
                    if (!id.is_string() || id.get_ref<const std::string&>().empty())
                        return failure("motion_invalid_template_sequence");
                captured["templateSequence"]=order;
                params.erase("templateSequence");
            }
            params.erase("assetIds");
            params["selection"]=std::move(captured);
        }
    }
    if (action == "motion.packaging.media.index") {
        if (params.contains("manduoCatalog") || !params.contains("assetIds") || !params["assetIds"].is_array() || params["assetIds"].empty())
            return failure("motion_select_assets");
        const auto pid = params.at("motionProjectId").get<std::string>();
        if (!allowed.contains("motion.project.get")) return failure("motion_tool_unavailable");
        const auto current=creator({"call","motion.project.get","--file","-"},Json{{"motionProjectId",pid}}.dump());
        if (!current.value("ok",false)) return current;
        const auto& projectInfo=current.at("data").at("project");
        if (projectInfo.at("hostKind")!="manduo" || projectInfo.at("externalProjectUid")!=externalProjectId(store)
            || projectInfo.at("timelineUid")!=seqId) return failure("motion_project_changed");
        const auto local = media(store,seq);
        auto selected=Json::array();
        for (const auto& input:params["assetIds"]) {
            const auto id=input.get<std::string>();
            const auto& items=local["items"];
            const auto it=std::find_if(items.begin(),items.end(),[&](const auto& item){return item["assetId"]==id;});
            if (it==items.end() || it->at("readability")!="ready" || id.starts_with("motion-")) return failure("motion_asset_excluded");
            const auto asset=store.getAsset(id);
            if (!asset || !asset->originalPath || !asset->sha256) return failure("motion_asset_unavailable");
            if (store.currentRevision()!=revision) return failure("motion_revision_changed");
            const auto frozen=creator({"call","motion.asset.freeze","--file","-"},
                Json{{"kind",asset->kindName()},{"path",*asset->originalPath}}.dump());
            if (!frozen.value("ok",false)) return frozen;
            const auto& binding=frozen.at("data");
            if (binding.at("sha256")!=*asset->sha256) return failure("motion_asset_changed");
            Json item=*it;
            item["mediaRef"]=binding.at("mediaRef");
            selected.push_back(std::move(item));
        }
        if (!params.contains("requestId")) {
            params["requestId"]="manduo-"+project::sha256Bytes(
                Json::array({pid,seqId,revision,selected}).dump());
        }
        params["manduoCatalog"]={{"projectId",externalProjectId(store)},{"timelineId",seqId},{"items",selected}};
    }
    std::string confirmed;
    Json expectedCards;
    Json replacement;
    if (place && params.contains("localReplacement")) {
        replacement=params.at("localReplacement");
        params.erase("localReplacement");
        if (!replacement.is_object() || replacement.at("revision")!=revision ||
            replacement.at("projectId")!=store.projectId() || replacement.at("sequenceId")!=seqId ||
            replacement.at("draftRevision")!=params.at("draftRevision") ||
            replacement.at("planRevision")!=params.at("planRevision"))
            return failure("motion_revision_changed");
    }
    if (action == "motion.packaging.preview" || action == "motion.packaging.preflight") {
        if (params.contains("selection") || params.contains("target")) return failure("motion_local_target_only");
        if (params.contains("retryFailedJobId") &&
            (place || action!="motion.packaging.preview" || !params.value("previewFailureStatus",false)
             || params.at("retryFailedJobId").get<std::string>().empty()))
            return failure("motion_invalid_render_retry");
        if (place || action=="motion.packaging.preflight") params.erase("previewFailureStatus");
        if (params.contains("expectedCards")) {
            if (!params.at("expectedCards").is_object() || params.at("expectedCards").empty())
                return failure("motion_template_sequence_changed");
            expectedCards=std::move(params["expectedCards"]);
            params.erase("expectedCards");
        }
        if (params.contains("localSnapshot")) {
            if (params.at("localSnapshot")!=project::sha256Bytes(captureSelection(store,seq,revision).dump()))
                return failure("motion_revision_changed");
            params.erase("localSnapshot");
        }
        const auto end=videoEnd(seq);
        params["target"]={{"width",seq.width},{"height",seq.height},{"timelineOriginFrame",0},{"durationFrames",end},
                          {"fps",{{"num",seq.frameRate.num},{"den",seq.frameRate.den}}},
                          {"snapshotRef",project::sha256Bytes(externalProjectId(store)+":"+seqId+":"+std::to_string(revision))}};
        if (params.contains("targetBindingId")) {
            params["target"]["externalProjectUid"]=externalProjectId(store);
            params["target"]["timelineUid"]=seqId;
        } else if (place) {
            if (!allowed.contains("motion.project.get")) return failure("motion_tool_unavailable");
            const auto current=creator({"call","motion.project.get","--file","-"},
                Json{{"motionProjectId",params.at("motionProjectId")}}.dump());
            if (!current.value("ok",false)) return current;
            const auto& project=current.at("data").at("project");
            if (project.at("hostKind")!="manduo" || project.at("externalProjectUid")!=externalProjectId(store)
                || project.at("timelineUid")!=seqId) return failure("motion_target_required");
        }
        if (place) {
            confirmed=params.at("confirmedBundleId").get<std::string>();
            if (confirmed.empty()) return failure("motion_confirmation_required");
            params.erase("confirmedBundleId");
        }
    }
    if (store.currentRevision()!=revision) return failure("motion_revision_changed");
    auto result = creator({"call",QString::fromStdString(action),"--file","-"},params.dump());
    if (!result.value("ok",false) || !result.contains("data"))
        return result.value("ok",false) ? failure("motion_host_invalid_reply") : result;
    if (store.currentRevision() != revision)
        return failure(readOnlyAction(action) ? "motion_revision_changed" : "motion_outcome_unknown");
    if (action=="motion.packaging.plan.update" && params.contains("changes") && !params.at("changes").empty()) {
        // The packaging renderer hashes (motionProjectId, cardId) for a stable
        // scene across text/style revisions. Never infer a clip from its time.
        const auto& changes=params.at("changes");
        const auto id=changes.front().value("cardId","");
        const auto sceneId=project::sha256Bytes(Json::array({params.at("motionProjectId"),id}).dump());
        if (!id.empty() && std::all_of(changes.begin(), changes.end(), [&](const Json& c) {
                return c.value("op","")=="setProp" && c.value("cardId","")==id;
            })) {
            for (const auto& track:seq.videoTracks) for (const auto& clip:track.clips) {
                if (!clip.assetVersionId.starts_with("motion-")) continue;
                const auto asset=store.getAsset(clip.assetVersionId);
                if (!asset || !asset->intent) continue;
                const auto origin=Json::parse(*asset->intent,nullptr,false);
                if (!origin.is_object() || origin.value("sceneId","")!=sceneId ||
                    "motion-"+project::sha256Bytes(origin.dump())!=clip.assetVersionId) continue;
                if (result.contains("localReplacement")) {
                    result.erase("localReplacement"); // duplicated clip, no unique target
                    return result;
                }
                result["localReplacement"]={{"projectId",store.projectId()},{"sequenceId",seqId},{"revision",revision},
                    {"draftRevision",result.at("data").at("draftRevision")},{"planRevision",result.at("data").at("planRevision")},
                    {"sceneId",sceneId},{"cardId",id},{"clipId",clip.clipId},{"assetVersionId",clip.assetVersionId}};
            }
        }
    }
    if (action == "motion.packaging.preview" && !place) result["timelineChanged"]=false;
    if (action == "motion.packaging.preview" && result["data"].value("status","")=="ready") {
        const auto& scenes=result["data"].at("scenes");
        if (!scenes.is_array() || scenes.empty()) return failure("motion_empty_preview");
        if (!expectedCards.is_null()) motion::checkScenes(expectedCards,scenes);
        if (!place) {
            const auto& scene=scenes.front();
            const auto frame=scene.at("durationFrames").get<int>()/2;
            const auto path = QString::fromStdString(scene.at("framesDir").get<std::string>())
                              + QString("/frame_%1.png").arg(frame,6,10,QChar('0'));
            result["data"]["thumbnail"]=QUrl::fromLocalFile(path).toString().toStdString();
            return result;
        }
        if (confirmed!=result["data"].at("bundleId").get<std::string>()) return failure("motion_preview_changed");
        if (!allowed.contains("motion.packaging.preflight")) return failure("motion_tool_unavailable");
        params["mode"]="renderOnly";
        const auto check=creator({"call","motion.packaging.preflight","--file","-"},params.dump());
        if (!check.value("ok",false)) return check;
        if (check.at("data").value("blocked",true) || check.at("data").at("bundleId")!=confirmed)
            return failure("motion_preview_changed");
        Json ops=Json::array();
        bool added=false;
        bool matched=false;
        for (const auto& scene:scenes) {
            if (!replacement.is_null()) {
                if (scene.at("cardId")!=replacement.at("cardId")) continue;
                if (matched || scene.at("sceneId")!=replacement.at("sceneId")) return failure("motion_replace_mismatch");
                for (const auto& track:seq.videoTracks) for (const auto& clip:track.clips)
                    if (clip.clipId==replacement.at("clipId").get<std::string>() &&
                        clip.assetVersionId==replacement.at("assetVersionId").get<std::string>())
                        matched=true;
                if (!matched) return failure("motion_replace_missing");
            }
            const auto* expected=expectedCards.is_null() ? nullptr :
                &expectedCards.at(scene.at("cardId").get<std::string>());
            Json request{{"projectId",store.projectId()},
                {"sequenceId",seqId},{"expectedRevision",revision},{"bundleDir",result["data"].at("bundlePath")},
                {"sceneId",scene.at("sceneId")}};
            if (matched) request["replaceClipId"]=replacement.at("clipId");
            const auto card=application::importMotionCard(store,request,expected);
            for (const auto& op:card.at("batch").at("operations")) {
                if (op.at("op")=="addTrack") {
                    if (added) continue;
                    added=true;
                }
                ops.push_back(op);
            }
        }
        if (!replacement.is_null() && !matched) return failure("motion_replace_missing");
        const auto batch=batchFromJson({{"projectId",store.projectId()},{"sequenceId",seqId},{"expectedRevision",revision},
            {"requestId","motion-"+project::sha256Bytes(ops.dump()+std::to_string(revision))},{"operations",ops}});
        if (store.currentRevision()!=revision) return failure("motion_revision_changed");
        if (!store.preview(batch).ok) return failure("motion_preview_rejected");
        const auto edit=store.commit(batch);
        if (!edit.ok) return failure("motion_commit_rejected");
        result["timelineChanged"]=true;
        result["revision"]=edit.newRevision;
        result["undoToken"]=edit.undoToken;
        result["receiptId"]=edit.receiptId;
    } else if (place) return failure("motion_preview_pending");
    return result;
} catch (const std::exception& error) {
    if (std::string(error.what()).starts_with("motion_")) return failure(error.what());
    return failure("motion_invalid_request_or_response");
}
} // namespace manduo
