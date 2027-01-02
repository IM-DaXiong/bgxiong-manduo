#include "application/TimelineMap.h"
#include "application/CardReplacement.h"
#include "application/ProgramRunner.h"
#include "application/PythonSession.h"
#include "application/ProgramJournal.h"
#include "domain/RateMap.h"
#include "application/RoughCutPlanner.h"
#include "application/EditRevert.h"
#include "application/ToolCatalog.h"
#include "project/Sqlite.h"
#include "application/Session.h"
#include "application/ReceiptView.h"
#include "application/RoughCutRun.h"
#include "application/MusicAttach.h"
#include "application/SfxAttach.h"
#include "application/ProgramUpdate.h"
#include "application/EditingSkills.h"
#include <future>
#include <deque>
#include "application/RuntimeRegistry.h"
#include "guide.h"
#include "contracts.h"
#include "project/JsonCodec.h"
#include "domain/SpeedMap.h"
#include "project/Sha256.h"
#include "application/MotionChangeLog.h"
#ifdef MANDUO_HAS_MEDIA
#include "media/CutWriteback.h"
#include "application/MotionCards.h"
#include "application/MotionProjectClient.h"
#include "media/MediaRead.h"
#include "media/BuiltinLuts.h"
#include "media/ContactBoard.h"
#include "media/FrameConvert.h"
#include "media/QualityCheck.h"
#include "application/FolderTriage.h"
#include "application/DeliveryCheck.h"
#include "application/ExportJob.h"
#include "application/SpeechAnalysis.h"
#include "application/SpeechAttach.h"
#include "application/MusicCreator.h"
#include "application/EventSearch.h"
#include "application/ShotAnalysis.h"
#include "application/PrecisionEdit.h"
#include "application/ClipProcess.h"
#include "application/MusicBudget.h"
#include "application/Multicam.h"
#include "application/TimelineExchange.h"
#ifdef MANDUO_CAPTIONS
#include "agent/WorkspaceClient.h"
#include <QDir>
#include "agent/OffscreenGuiApp.h"
#include <QGuiApplication>
#include <QFontDatabase>
#include <QLockFile>
#include <QProcess>
#include <QScopedValueRollback>
#include <cstdlib>
#endif
#include "media/MediaProbe.h"
#include "project/SourceIdentity.h"
#endif
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <ctime>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <atomic>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using Json = nlohmann::json;
using manduo::application::Session;
using manduo::application::SessionRegistry;

namespace {
#ifdef MANDUO_CAPTIONS
constexpr bool asyncShotAnalysis = true;
struct AsyncShotTask {
    std::atomic<bool> stop{false}, finished{false};
    std::thread worker;
    ~AsyncShotTask() {
        stop.store(true);
        if (worker.joinable()) worker.join();
    }
};
#else
constexpr bool asyncShotAnalysis = false;
#endif
constexpr auto serverId = "bgxiong-manduo";
constexpr auto statusTool = "manduo_connection_status";
constexpr auto motionInstructions =
#ifdef MANDUO_CAPTIONS
    "用户委托在剪辑台剪片时，握手和发现后用 manduo_run 执行 manduo_begin_editing，在读素材、整理提示词和分析前通知目标窗口。仅查状态、咨询或无窗任务不要调用。"
#endif
    "剪片时可选用比格熊动态模板库展示重点、数据或步骤，也可以不加。"
    "模板由单独连接的比格熊 Creator 提供；先在其可用工具中查 motion.library.list，"
    "按模板字段改图卡，用 motion.scene.save 保存，预览、渲染并用 motion.bundle.export 导出。"
#ifdef MANDUO_MOTION_CARDS
    "打开工程后，先用 manduo_motion_project 的 capabilities 查可用权限和操作。"
    "local.media 查本地素材，local.references 查已有卡，混搭和视频截取可选。"
    "先查 motion.project.get 或已有方案，再预演，不默认收费或重复选片。"
    "使用本机 manduo_import_motion_card 导入图卡，预演后再提交，motion.storage.reconcile 核对保护。"
#endif
    "按颜色找片段或查看 M 标记、范围便签（notes）用 manduo_find_marked_clips。"
    "剪后重排用 manduo_map_timeline 定位，manduo_plan_card_replacement 规划，提交后 manduo_verify_card_replacement 验收。"
    "未连接 Creator 时可以继续独立剪辑。";

Json motionCapabilities() {
    Json info{{"optional", true}, {"provider", "BGXiong Creator"}, {"providerConnection", "check_in_client"},
              {"instructions", motionInstructions}, {"guide", "manduo://docs/connect"}};
#ifdef MANDUO_MOTION_CARDS
    info["projectTool"] = "manduo_motion_project";
    info["importTool"] = "manduo_import_motion_card";
    info["inputProfile"] = "transparent-png-sequence";
    info["editTools"] = {"manduo_find_marked_clips", "manduo_map_timeline", "manduo_plan_card_replacement", "manduo_verify_card_replacement",
                         "manduo_preview_edit", "manduo_commit_edit", "manduo_dump_sequence", "manduo_undo"};
#endif
    return info;
}
constexpr auto guideUri = "manduo://docs/connect";
constexpr auto editBatchUri = "manduo://contracts/roughcut/v1/edit-batch.schema.json";
constexpr auto eventUri = "manduo://contracts/roughcut/v1/event.schema.json";
constexpr auto runUri = "manduo://contracts/roughcut/v1/run.schema.json";
constexpr auto observationUri = "manduo://contracts/roughcut/v1/observation.schema.json";
constexpr auto canvasUri = "manduo://contracts/roughcut/v1/canvas-snapshot.schema.json";
constexpr auto mediaReadUri = "manduo://contracts/roughcut/v1/media-read.schema.json";
constexpr auto jobUri = "manduo://contracts/roughcut/v1/job.schema.json";
constexpr auto decisionsUri = "manduo://contracts/roughcut/v1/decisions.schema.json";
constexpr auto receiptViewUri = "manduo://contracts/roughcut/v1/receipt-view.schema.json";
constexpr auto episodeReviewUri = "manduo://contracts/roughcut/v1/episode-review.schema.json";
constexpr auto editingSkillUri = "manduo://contracts/roughcut/v1/editing-skill.schema.json";

bool isPathWithinAllowedDirs(const std::filesystem::path& target, const std::vector<std::string>& allowedDirs) {
    if (allowedDirs.empty()) return true;
    std::error_code ec;
    const auto canonTarget = std::filesystem::weakly_canonical(target, ec);
    if (ec) return false;
    std::string ts = manduo::pathToUtf8(canonTarget);
#ifdef _WIN32
    std::transform(ts.begin(), ts.end(), ts.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
    for (const auto& dir : allowedDirs) {
        if(dir.empty()) continue;
        const auto canonRoot = std::filesystem::weakly_canonical(manduo::pathFromUtf8(dir), ec);
        if (ec) continue;
        std::string rs = manduo::pathToUtf8(canonRoot);
#ifdef _WIN32
        std::transform(rs.begin(), rs.end(), rs.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
        if (!rs.empty() && rs.back() != '/' && rs.back() != '\\') rs.push_back('/');
        std::replace(ts.begin(), ts.end(), '\\', '/');
        std::replace(rs.begin(), rs.end(), '\\', '/');
        if (ts == rs.substr(0, rs.size() - 1) || ts.rfind(rs, 0) == 0) return true;
    }
    return false;
}

bool pathsAuthorized(const Json& value, const std::vector<std::string>& roots, std::string_view field = {}) {
    if (value.is_object()) {
        for (const auto& [key, child] : value.items())
            if (!pathsAuthorized(child, roots, key)) return false;
    } else if (value.is_array()) {
        for (const auto& child : value)
            if (!pathsAuthorized(child, roots, field)) return false;
    } else if (value.is_string() && (field == "path" || field == "paths" || field == "directory" ||
               field.ends_with("Path") || field.ends_with("Dir") || field.ends_with("Directory"))) {
        const auto& text = value.get_ref<const std::string&>();
        if (!text.empty() && !isPathWithinAllowedDirs(manduo::pathFromUtf8(text), roots)) return false;
    }
    return true;
}

bool toolVisibleInProfile(const std::string& name, manduo::application::ToolProfile profile) {
    using manduo::application::ToolProfile;
    if (profile == ToolProfile::Full) return true;
    static const std::unordered_set<std::string> kLite = {
        "manduo_connection_status", "manduo_capabilities",
        "manduo_triage_folder", "manduo_read_source_frames",
        "manduo_analyze_source_audio", "manduo_asr_models", "manduo_transcribe_source",
        "manduo_list_skills", "manduo_get_skill",
        "manduo_create_project", "manduo_open_project", "manduo_import_assets",
        "manduo_find_marked_clips", "manduo_map_timeline", "manduo_plan_card_replacement", "manduo_verify_card_replacement",
        "manduo_plan_decisions", "manduo_preview_edit", "manduo_commit_edit",
        "manduo_attach_music", "manduo_patch_captions",
        "manduo_review_program_frames", "manduo_export_job",
        "manduo_job_status", "manduo_job_cancel",
        "manduo_verify_delivery", "manduo_quality_check",
        "manduo_open_in_editor"
    };
    if (profile == ToolProfile::Lite) return kLite.count(name) > 0;
    // Standard adds core editing, inspection, transitions, speed, captions, multicam, QC.
    static const std::unordered_set<std::string> kStandardExtra = {
        "manduo_project_status", "manduo_dump_sequence", "manduo_list_assets", "manduo_asset_detail",
        "manduo_list_folder", "manduo_undo", "manduo_redo", "manduo_sequence",
        "manduo_precision_edit", "manduo_add_transition", "manduo_set_speed_curve",
        "manduo_process_clip", "manduo_duck_audio", "manduo_patch_captions",
        "manduo_export_captions", "manduo_quality_check", "manduo_suggest_reframe",
        "manduo_read_source_audio", "manduo_index_events", "manduo_search_events",
        "manduo_list_workspaces", "manduo_import_directory", "manduo_music", "manduo_speech",
        "manduo_attach_music", "manduo_attach_sfx", "manduo_update_status"
    };
    return kLite.count(name) > 0 || kStandardExtra.count(name) > 0;
}

std::string base64Encode(const std::vector<uint8_t>& data) {
    static const char* kTbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 2 < data.size()) {
        const uint32_t v = (uint32_t(data[i]) << 16) | (uint32_t(data[i + 1]) << 8) | uint32_t(data[i + 2]);
        out.push_back(kTbl[(v >> 18) & 63]);
        out.push_back(kTbl[(v >> 12) & 63]);
        out.push_back(kTbl[(v >> 6) & 63]);
        out.push_back(kTbl[v & 63]);
        i += 3;
    }
    if (i < data.size()) {
        uint32_t v = uint32_t(data[i]) << 16;
        if (i + 1 < data.size()) v |= uint32_t(data[i + 1]) << 8;
        out.push_back(kTbl[(v >> 18) & 63]);
        out.push_back(kTbl[(v >> 12) & 63]);
        out.push_back(i + 1 < data.size() ? kTbl[(v >> 6) & 63] : '=');
        out.push_back('=');
    }
    return out;
}

struct AsyncExportTask {
    std::string jobId;
    std::string outputPath;
    int64_t frozenRevision{0};
    int64_t startFrame{0};
    int64_t endFrame{0};
    std::atomic<bool> cancelFlag{false};
    std::atomic<int64_t> currentFrame{0};
    std::atomic<int64_t> totalFrames{0};
    std::atomic<double> progressPct{0.0};
    std::atomic<bool> done{false};

    std::mutex mu;
    std::string state{"running"};
    Json outcome;
    std::thread worker;
};

struct ServerState {
    bool shortLived=false;
    std::string commandProject;
    std::unique_ptr<manduo::program::Catalog> idleCatalog;
    manduo::program::HostIndex hostIndex;
    manduo::application::EditingProfileCache profileCache;
#ifdef MANDUO_CAPTIONS
    std::unordered_map<std::string, std::unique_ptr<AsyncShotTask>> asyncShots;
    bool attaching=false;
    std::unique_ptr<QLocalSocket> preparation;
#endif
    std::string workspaceId, importId, automaticRun;
    void closeAutomatic(bool committed=false) {
        if (!session || automaticRun.empty()) return;
        manduo::application::RoughCutRun runs(session->store());
        if (runs.isWritable(automaticRun)) {
            if (committed) runs.finish(automaticRun);
            else runs.stop(automaticRun);
        }
        if (session->boundRunId()==automaticRun) session->clearRunBinding();
        automaticRun.clear();
    }
    void leaveWorkspace() {
        closeAutomatic();
        workspaceId.clear();
        importId.clear();
    }
    bool initialized{false};
    bool pythonTools=false;
    // HTTP clients share the operation catalog, not their negotiated tool schema.
    std::deque<std::string> pythonSessions;
    std::string principal="local";
    std::function<bool()> disconnected;
    std::atomic<bool> cancelled{false};
    manduo::application::ToolProfile profile{manduo::application::ToolProfile::Full};
    std::string transport{"stdio"};
    std::vector<std::string> allowedDirs;
    std::function<void()> exportStatusPump;
    std::shared_ptr<Session> session;
#ifdef MANDUO_HAS_MEDIA
    struct CachedProgramEngine {
        std::string projectRoot;
        std::string sequenceId;
        int64_t revision{-1};
        std::string inputsDigest;
        std::unique_ptr<manduo::media::Engine> engine;
    } programCache;
    void clearProgramCache() {
        programCache.engine.reset();
        programCache.projectRoot.clear();
        programCache.sequenceId.clear();
        programCache.revision = -1;
        programCache.inputsDigest.clear();
    }
#else
    void clearProgramCache() {}
#endif
    std::unordered_map<std::string, std::shared_ptr<AsyncExportTask>> asyncExports;
    struct ScopedPlanRef {
        std::string instanceKey;
        std::string sequenceId;
        int64_t expectedRevision{0};
        Json batch;
    };
    struct ScopedPreviewRef {
        std::string instanceKey;
        std::string sequenceId;
        int64_t expectedRevision{0};
        std::string batchDigest;
        Json batch;
    };
    struct ScopedReceiptRef {
        std::string instanceKey;
        std::string kind;
        Json full;
        int64_t revision{};
    };
    std::unordered_map<std::string, ScopedPlanRef> plans;
    std::unordered_map<std::string, ScopedPreviewRef> previews;
    std::unordered_map<std::string, ScopedReceiptRef> receipts;
    ~ServerState() {
#ifdef MANDUO_CAPTIONS
        for (auto& [id,task] : asyncShots) task->stop.store(true);
        asyncShots.clear();
#endif
        try { closeAutomatic(); } catch (...) {}
        for (auto& [id, task] : asyncExports) {
            if (task) {
                task->cancelFlag.store(true);
                if (task->worker.joinable()) task->worker.join();
            }
        }
        asyncExports.clear();
        clearProgramCache();
    }
};

Json failure(const Json& id, int code, const std::string& message) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

Json encodeToolResult(const Json& body) {
    return {{"content", Json::array({{{"type", "text"}, {"text", body.dump()}}})}};
}

bool compactDefault(const std::string& name) {
    return name=="manduo_export_job" || name=="manduo_verify_delivery" ||
           name=="manduo_job_status" || name=="manduo_quality_check";
}
bool supportsView(const std::string& name) {
    return compactDefault(name) || name=="manduo_plan_decisions" ||
           name=="manduo_preview_edit" || name=="manduo_commit_edit";
}

Json deliveryView(ServerState& state,const std::string& name,const Json& full) {
    if (name=="manduo_job_status" && full.value("kind","")=="shot_analysis") return full;
    if(!full.value("ok",false) || !state.session || (full.value("async",false) && !full.value("done",false)))
        return full;
    auto& store=state.session->store();
    const auto rev=store.currentRevision();
    const auto instance=manduo::pathToUtf8(store.root())+"|"+store.projectId();
    const auto ref="rcp_"+manduo::project::sha256Bytes(Json::array({instance,rev,name,full}).dump()).substr(0,24);
    const auto kind=name.substr(7);
    if(state.receipts.size()>=256) state.receipts.erase(state.receipts.begin());
    state.receipts[ref]={instance,kind,full,rev};
    auto summary=manduo::application::projectReceiptSummary(full,ref,kind);
    summary["revision"]=full.value("revision",rev);
    for(auto k:{"runId","workspaceId","presentation","traceAnalysisId","startFrame","endFrame","done","async","progress","currentFrame","hwAccelRequested",
                "usedHardwareDecode","usedHardwareEncode","videoCodecUsed","sha256","audioDecoded","audioPeakDb",
                "audioRmsDb","activeAudioRatio","channels","sampleRate","durationSec","unverifiedItems","firstFrameDecoded","lastFrameDecoded",
                "midFrameDecoded","path","newClipIds","timelineIssues","mediaIssues","videoCodec","audioCodec"})
        if(full.contains(k) && (!full.at(k).is_array() || full.at(k).empty() || std::string_view(k)=="unverifiedItems"))
            summary[k]=full.at(k);
    for(auto k:{"changes","newClipIds"}) if(full.contains(k)) summary[std::string(k)+"Count"]=full.at(k).size();
    if(full.contains("tempCheck")) for(auto k:{"ok","sha256"})
        if(full.at("tempCheck").contains(k)) summary["tempCheck"][k]=full.at("tempCheck").at(k);
    if(full.contains("finalCheck")) for(auto k:{"ok","sha256","fps","width","height","audioDecoded","audioPeakDb","audioRmsDb","activeAudioRatio",
            "videoCodec","audioCodec","channels","sampleRate","frames","unverifiedItems"})
        if(full.at("finalCheck").contains(k)) summary["finalCheck"][k]=full.at("finalCheck").at(k);
    if(full.contains("result")) {
        auto& result=full.at("result");
        if(!result.value("ok",false)) return full;
        summary["result"]=manduo::application::projectReceiptSummary(result,"","export");
    }
    return summary;
}

Json emptyObjectSchema() {
    return {{"type", "object"}, {"properties", Json::object()}, {"additionalProperties", false}};
}

const Json& parsedSchema(const char* text) {
    static Json edit = Json::parse(editBatchSchemaText);
    static Json observation = Json::parse(observationSchemaText);
    static Json canvas = Json::parse(canvasSnapshotSchemaText);
    if (text == editBatchSchemaText) return edit;
    if (text == observationSchemaText) return observation;
    return canvas;
}

Json withNext(Json error) {
    const auto code = error.value("code", "");
    if (!error.contains("nextAction")) {
        if (code == "revision_conflict")
            error["nextAction"] = "Re-read project status and retry with expectedRevision set to actual.";
        else if (code == "request_payload_conflict")
            error["nextAction"] = "Use a new requestId. Do not reuse this requestId with different content.";
        else if (code == "run_not_writable" || code == "unknown_run" || code == "run_terminal")
            error["nextAction"] = "Read manduo_run_status. A stopped run continues only by starting a new run.";
        else if (code == "managed_write_refused")
            error["nextAction"] = "Commit through the bound runId, or stop the run before an unbound write.";
        else if (code == "partial_snapshot_cannot_refresh")
            error["nextAction"] = "Import the partial page with refreshCurrent false. Refresh only a complete snapshot.";
        else if (code == "occupied_gap")
            error["nextAction"] = "An audio or other track (such as BGM) occupies this gap range. Pass explicit tracks (e.g. [\"V1\"]) in closeGap to close the gap only on specific tracks.";
    }
    return error;
}

// Agent inserts and overwrites request automatic source audio. UI gestures, explicit pairs
// and internal compositing commands retain their own track routing.
manduo::EditBatch agentEditBatch(manduo::project::ProjectStore& store, const Json& input) {
    using namespace manduo;
    auto batch = batchFromJson(input);
    for (const auto& op : batch.operations) {
        if (std::holds_alternative<AddNote>(op) || std::holds_alternative<SetNoteRange>(op) ||
            std::holds_alternative<DeleteNote>(op))
            throw std::invalid_argument("note_operation_not_allowed: only setNoteText is allowed externally");
    }
    if (std::none_of(batch.operations.begin(), batch.operations.end(),
            [](const Command& op){ return std::holds_alternative<InsertClip>(op) || std::holds_alternative<OverwriteClip>(op); })) return batch;
    const auto seq = store.loadSequence(batch.sequenceId);
    std::unordered_set<Id> audioTracks;
    for (const auto& track : seq.audioTracks) audioTracks.insert(track.trackId);
    std::unordered_multimap<Id, HalfOpenRange> explicitAudio;
    std::unordered_set<Id> manual;
    for (const auto& op : batch.operations) {
        if (const auto* add = std::get_if<AddTrack>(&op); add && add->kind == TrackKind::Audio)
            audioTracks.insert(add->trackId);
        if (const auto* insert = std::get_if<InsertClip>(&op); insert && audioTracks.contains(insert->trackId))
            explicitAudio.emplace(insert->assetVersionId, insert->timeline);
        if (const auto* over=std::get_if<OverwriteClip>(&op); over && audioTracks.contains(over->trackId))
            explicitAudio.emplace(over->assetVersionId,over->timeline);
        if (const auto* membership = std::get_if<SetClipMembership>(&op);
            membership && (membership->pictureOnly || membership->linkGroupId || !membership->enabled))
            manual.insert(membership->clipId);
    }
    std::unordered_map<Id, bool> hasAudio;
    auto resolve=[&](auto* cmd) {
        if (!cmd || cmd->pictureOnly || cmd->linkGroupId || manual.contains(cmd->clipId)
                 || audioTracks.contains(cmd->trackId)) return;
        // Explicit source audio, including an independent J/L cut, owns the
        // mix. Suppress embedded audio as well, otherwise it would play twice.
        const auto [first, last] = explicitAudio.equal_range(cmd->assetVersionId);
        if (std::any_of(first, last, [&](const auto& item){ return item.second.overlaps(cmd->timeline); })) {
            cmd->pictureOnly = true;
            return;
        }
        auto [it, fresh] = hasAudio.try_emplace(cmd->assetVersionId, false);
        if (fresh) {
            const auto asset = store.getAsset(cmd->assetVersionId);
            it->second = asset && asset->kind == project::MediaKind::Video && asset->hasAudio;
        }
        cmd->linkSourceAudio = it->second;
    };
    for (auto& op:batch.operations) {
        resolve(std::get_if<InsertClip>(&op));
        resolve(std::get_if<OverwriteClip>(&op));
    }
    return batch;
}

Json commitOut(const manduo::CommitResult& result) {
    Json out = {{"ok", result.ok},
                {"revision", result.newRevision},
                {"receiptId", result.receiptId},
                {"undoToken", result.undoToken},
                {"newClipIds", result.newClipIds}};
    if (result.error) {
        Json error = {{"index", result.error->index}, {"code", result.error->code}, {"message", result.error->message}};
        if (result.error->expected) error["expected"] = *result.error->expected;
        if (result.error->actual) error["actual"] = *result.error->actual;
        out["error"] = withNext(std::move(error));
    }
    if (result.conflictCode) out["conflictCode"] = *result.conflictCode;
    out["changes"] = Json::array();
    for (const auto& change : result.changes) out["changes"].push_back(manduo::changeToJson(change));
    return out;
}

std::shared_ptr<Session>& requireSession(ServerState& state) {
    if (!state.session) throw manduo::program::Error("PROJECT_REQUIRED");
    return state.session;
}

std::filesystem::path executableDirectory() {
#ifdef _WIN32
    wchar_t buffer[MAX_PATH];
    const auto n = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::filesystem::path(buffer).parent_path();
#endif
    return std::filesystem::current_path();
}

Json managedBlock(Session& session, const std::string& runId, const std::string& sequenceId, bool allowMatchingCommit) {
    if (!session.boundRunId()) return nullptr;
    const bool sameRun = runId == *session.boundRunId();
    const bool sameSequence = !session.boundSequenceId() || sequenceId.empty() || sequenceId == *session.boundSequenceId();
    if (allowMatchingCommit && sameRun && sameSequence) return nullptr;
    return withNext({{"ok", false},
                            {"code", "managed_write_refused"},
                            {"message", "this session is bound to rough-cut run " + *session.boundRunId()}});
}

void bindIfRequested(Session& session, const Json& arguments) {
    if (!arguments.contains("runId") || !arguments["runId"].is_string()) return;
    manduo::application::RoughCutRun runs(session.store());
    auto snap = runs.load(arguments["runId"].get<std::string>());
    if (!snap || snap->projectId != session.projectId()) return;
    session.bindRun(snap->sequenceId, snap->runId);
}


std::string nowIsoUtc() {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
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

#ifdef MANDUO_CAPTIONS
void ensureGui() {
    if (QCoreApplication::instance()) return;
    manduo::agent::configureOffscreenPlatformIfUnset();
    static int s_argc = 1;
    static char s_arg0[] = "manduo-mcp";
    static char* s_argv[] = {s_arg0, nullptr};
    static QGuiApplication s_gui(s_argc, s_argv);
    (void)s_gui;
}
void ensureGuiForCaptions(const manduo::Sequence& seq) {
    if (!seq.captions.empty()) ensureGui();
}
#else
inline void ensureGuiForCaptions(const manduo::Sequence&) {}
#endif

#include "VisualSession.inc"

std::string recordJob(manduo::project::ProjectStore& store, const std::string& kind,
                      const std::string& status, int64_t frozenRev,
                      const Json& req, const Json& res, std::string jobId = {}) {
    using namespace manduo::project;
    const auto ts=nowIsoUtc();
    if(jobId.empty()) {
        unsigned char random[16];
        sqlite3_randomness(sizeof(random),random);
        jobId="job-"+sha256Bytes(std::string(reinterpret_cast<const char*>(random),sizeof(random))).substr(0,24);
    }
    auto db=store.raw();
    const bool finish=kind=="export" && status!="running";
    auto stmt=prepare(db,finish ?
        "UPDATE job SET status=?3,result=?6,updated_at=?7 WHERE job_id=?1 AND kind=?2 AND frozen_revision=?4 AND status='running'" :
        "INSERT INTO job(job_id,kind,status,frozen_revision,request,result,created_at,updated_at) VALUES(?1,?2,?3,?4,?5,?6,?7,?7)");
    bindText(stmt.get(),1,jobId); bindText(stmt.get(),2,kind); bindText(stmt.get(),3,status);
    bindInt64(stmt.get(),4,frozenRev);
    if(!finish) bindText(stmt.get(),5,req.dump());
    bindText(stmt.get(),6,res.dump()); bindText(stmt.get(),7,ts);
    check(sqlite3_step(stmt.get()),db,"record job");
    if(sqlite3_changes(db)!=1) throw std::runtime_error("job no longer writable");
    return jobId;
}

std::string jobKey(const manduo::project::ProjectStore& store,const std::string& id) {
    return Json::array({manduo::pathToUtf8(store.root()),store.projectId(),id}).dump();
}

#ifdef MANDUO_CAPTIONS
// Share the project job table with exports. The worker owns a separate connection.
// A process lease makes a crashed worker restartable without stealing a live job.
void updateShotJob(manduo::project::ProjectStore& store, const Json& status) {
    using namespace manduo::project;
    auto stmt=prepare(store.raw(),
        "UPDATE job SET status=?,result=?,updated_at=? WHERE job_id=? AND kind='shot_analysis'");
    bindText(stmt.get(),1,status.at("status").get<std::string>());
    bindText(stmt.get(),2,status.dump());
    bindText(stmt.get(),3,nowIsoUtc());
    bindText(stmt.get(),4,status.at("jobId").get<std::string>());
    check(sqlite3_step(stmt.get()),store.raw(),"update shot job");
    if (sqlite3_changes(store.raw())!=1) throw std::runtime_error("shot job no longer writable");
}

Json shotJobStatus(manduo::project::ProjectStore& store, const std::string& jobId, Json status,bool readOnly=false) {
    using namespace manduo::project;
    if (status.value("done",false) || jobId.size()!=23 || !jobId.starts_with("job-sa-") ||
        jobId.find_first_not_of("0123456789abcdef",7)!=std::string::npos) return status;
    QLockFile lease(QString::fromStdString(manduo::pathToUtf8(store.root() / (jobId+".lock"))));
    lease.setStaleLockTime(0);
    if (!lease.tryLock(0)) return status;
    // Recheck under the lease in case the worker finished just before acquisition.
    auto stmt=prepare(store.raw(),"SELECT result FROM job WHERE job_id=? AND kind='shot_analysis'");
    bindText(stmt.get(),1,jobId);
    if (sqlite3_step(stmt.get())!=SQLITE_ROW) return status;
    status=Json::parse(columnText(stmt.get(),0));
    stmt.reset();
    if (!status.value("done",false)) {
        status["done"]=true;
        status["status"]="cancelled";
        status["result"]={{"ok",false},{"code","worker_interrupted"}};
        if(!readOnly) updateShotJob(store,status);
    }
    return status;
}

Json startShotJob(ServerState& state, manduo::project::ProjectStore& store,
                  manduo::application::ShotAnalysisStartRequest req, bool asynchronous) {
    using namespace manduo::project;
    const auto identity=manduo::application::shotAnalysisIdentity(req);
    if (!identity.value("ok",false)) return identity;
    const auto jobId=identity.at("jobId").get<std::string>();
    const auto ref=identity.at("analysisRef").get<std::string>();
    const auto key=jobKey(store,jobId);
    const Json request={{"requestId",req.requestId},{"parametersDigest",identity.at("parametersDigest")}};
    std::erase_if(state.asyncShots,[](const auto& e){return e.second->finished.load();});
    auto lease=std::make_unique<QLockFile>(QString::fromStdString(
        manduo::pathToUtf8(store.root() / (jobId+".lock"))));
    lease->setStaleLockTime(0);
    const bool owned=lease->tryLock(0);
    bool existing=false;
    {
        auto stmt=prepare(store.raw(),"SELECT kind,request,result FROM job WHERE job_id=?");
        bindText(stmt.get(),1,jobId);
        if (sqlite3_step(stmt.get())==SQLITE_ROW) {
            existing=true;
            if (columnText(stmt.get(),0)!="shot_analysis" || Json::parse(columnText(stmt.get(),1))!=request)
                return {{"ok",false},{"code","request_conflict"}};
            if (!owned && asynchronous) return Json::parse(columnText(stmt.get(),2));
        }
    }
    if (!owned) return {{"ok",false},{"code","job_owned_elsewhere"},{"jobId",jobId}};
    if (!asynchronous) return manduo::application::startShotAnalysis(store,req);
    Json status={{"ok",true},{"kind","shot_analysis"},{"async",true},{"jobId",jobId},{"analysisRef",ref},
                 {"status","running"},{"progress",0},{"done",false},{"currentFrame",0},{"totalFrames",0},
                 {"completedRanges",Json::array()},{"decodedFrames",0},{"reusedFrames",0},
                 {"sampleDecodedFrames",0},{"reusedSampleShots",0}};
    // A successful synchronous run may already have produced this manifest.
    if (store.getAnalysis(ref)) {
        req.onProgress={};
        auto result=manduo::application::startShotAnalysis(store,req);
        if (!result.value("ok",false)) return result;
        result["status"]="succeeded";
        for (const auto& item : result.at("items")) {
            if (item.value("status","")!="ok") continue;
            const auto lo=item.at("sourceInFrame").get<int64_t>(), hi=item.at("sourceOutFrame").get<int64_t>();
            status["completedRanges"].push_back({{"itemId",item.at("itemId")},{"sourceInFrame",lo},{"sourceOutFrame",hi}});
            status["reusedFrames"]=status["reusedFrames"].get<int64_t>()+hi-lo;
            status["currentFrame"]=status["totalFrames"]=hi-lo;
        }
        status["done"]=true;
        status["status"]="succeeded";
        status["progress"]=100;
        status["reusedSampleShots"]=result.at("shotCount");
        status["result"]=std::move(result);
    }
    if (existing) updateShotJob(store,status);
    else recordJob(store,"shot_analysis",status.at("status").get<std::string>(),store.currentRevision(),request,status,jobId);
    if (status.value("done",false)) return status;
    auto task=std::make_unique<AsyncShotTask>();
    auto* control=task.get();
    req.onProgress={}; // The synchronous request's activity scope ends on return.
    req.cancelled=[control]{return control->stop.load();};
    const auto root=store.root();
    state.asyncShots.insert_or_assign(key,std::move(task));
    try {
        control->worker=std::thread([control,root,status,req=std::move(req),lease=std::move(lease)]() mutable {
            try {
                auto owner=ProjectStore::open(root);
                req.onScan=[&](const Json& fields) {
                    status.update(fields);
                    if (control->stop.load()) status["status"]="cancelling";
                    updateShotJob(owner,status);
                };
                Json result;
                try {
                    result=manduo::application::startShotAnalysis(owner,req);
                } catch (const std::exception& e) {
                    result={{"ok",false},{"code","analysis_failed"},{"message",e.what()}};
                }
                if (result.value("ok",false)) {
                    status["status"]="succeeded";
                    status["progress"]=100;
                } else status["status"]=result.value("code","")=="cancelled" ? "cancelled" : "failed";
                status["done"]=true;
                status["result"]=std::move(result);
                updateShotJob(owner,status);
            } catch (const std::exception& e) {
                std::cerr << "[shot_analysis] " << e.what() << std::endl;
            }
            lease.reset();
            control->finished.store(true);
        });
    } catch (...) {
        state.asyncShots.erase(key);
        status["status"]="failed";
        status["done"]=true;
        updateShotJob(store,status);
        throw;
    }
    return status;
}
#endif

std::filesystem::path resolveAssetPath(const manduo::project::ProjectStore& store,
                                       const manduo::project::AssetVersionRecord& rec) {
    if (rec.relativePath && !rec.relativePath->empty()) {
        auto p = store.root() / std::filesystem::u8path(*rec.relativePath);
        if (std::filesystem::is_regular_file(p)) return p;
    }
    if (rec.originalPath && !rec.originalPath->empty()) {
        return std::filesystem::u8path(*rec.originalPath);
    }
    return {};
}

#ifdef MANDUO_HAS_MEDIA
manduo::media::MediaInputs collectMediaInputs(const manduo::project::ProjectStore& store) {
    manduo::media::MediaInputs inputs;
    manduo::project::SearchQuery q;
    q.limit = 10000;
    for (const auto& item : store.binPage(q, Json::object())) {
        const auto p = resolveAssetPath(store, item.asset);
        if (!p.empty()) {
            inputs[item.asset.assetVersionId] = manduo::media::MediaInput{p, item.asset.kindName(), item.asset.hasAudio || !item.asset.kind};
        }
    }
    return inputs;
}
#endif

std::string computeAssetSnapshotDigest(const manduo::project::ProjectStore& store) {
    sqlite3_stmt* stmt = nullptr;
    std::string acc;
    const char* sql =
        "SELECT a.asset_version_id, a.alias, a.is_current, COALESCE(a.duration_ticks,0), "
        "COALESCE(m.original_path,''), COALESCE(m.relative_path,''), COALESCE(m.available,1) "
        "FROM asset_version a LEFT JOIN media_object m ON a.media_object_id=m.media_object_id "
        "ORDER BY a.alias, a.asset_version_id";
    if (sqlite3_prepare_v2(store.raw(), sql, -1, &stmt, nullptr) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            for (int c = 0; c < 7; ++c) {
                const auto* txt = sqlite3_column_text(stmt, c);
                if (txt) acc.append(reinterpret_cast<const char*>(txt));
                acc.push_back('|');
            }
            acc.push_back('\n');
        }
        sqlite3_finalize(stmt);
    }
    return manduo::project::sha256Bytes(acc).substr(0, 16);
}

#ifdef MANDUO_HAS_MEDIA
Json exportSnapshot(const Json& snapshot,const std::string& outputPath) {
    const auto fail=[](const std::string& code,const std::string& message){
        return Json{{"ok",false},{"code",code},{"message",message}};
    };
    auto sequence = manduo::sequenceFromJson(snapshot.at("sequence"));
    const auto options=snapshot.value("output",Json::object());
    if (!options.value("captions",true)) sequence.captions.clear();
    ensureGuiForCaptions(sequence);
    manduo::media::MediaInputs media;
    for (const auto& [id, file] : snapshot.at("media").items())
        if (file.is_string()) media[id]={manduo::pathFromUtf8(file.get<std::string>())};
        else media[id]={manduo::pathFromUtf8(file.at("path").get<std::string>()),
                        file.at("kind").get<std::string>(),file.at("hasAudio").get<bool>()};
    for (const auto& [id,file]:snapshot.at("media").items()) {
        if (!file.is_object()) continue;
        auto sha=file.value("sha256",std::string{});
        if (!sha.empty() && manduo::project::sha256File(media.at(id).path)!=sha)
            return fail("media_changed","The source changed after queueing. Relink the asset.");
    }
    int64_t frames = 0;
    const auto count = [&](const auto& tracks) {
        for (const auto& track : tracks)
            for (const auto& clip : track.clips)
                if (clip.enabled) frames = std::max(frames, clip.timeline.end);
    };
    count(sequence.videoTracks);
    count(sequence.audioTracks);
    if (frames <= 0) return fail("empty_timeline", "The timeline is empty");
    auto begin=snapshot.value("beginFrame",int64_t{0});
    auto end=snapshot.value("endFrame",int64_t{frames});
    if (begin<0 || end<=begin || end>frames) return fail("invalid_range","expected [beginFrame,endFrame) in project frames");
    if (!sequence.nested.empty()) return fail("nested_snapshot","Freeze nested sequences before export");
    try { manduo::application::configureDelivery(sequence,begin,end,options.value("width",0),
              options.value("height",0),options.value("fps",0),options.value("fpsDen",1)); }
    catch (const manduo::RateError& e) { return fail(e.code,e.what()); }
    manduo::media::EncodeSettings settings;
    settings.rate=options.value("rate",sequence.audioSampleRate);
    settings.channels=options.value("channels",sequence.audioChannels);
    settings.codec=options.value("codec","h264");
    settings.hwAccel=options.value("hwAccel","auto");
    settings.kbps=manduo::application::deliveryBitrate(sequence,media,begin,end,
        manduo::pathFromUtf8(outputPath),options.value("kbps",0));
    if (options.value("progress",false))
        settings.progress=[](int p){std::cerr<<"MD_PROGRESS "<<p<<std::endl;};
    manduo::media::Engine engine;
    engine.setMediaInputs(std::move(media));
    if (!engine.ok() || !engine.buildGraph(sequence)) return fail("media_graph", engine.error());
    const auto destination = std::filesystem::absolute(manduo::pathFromUtf8(outputPath));
    const auto report = engine.exportRange(destination,begin,end,static_cast<int>(sequence.frameRate.toDouble()),settings);
    if (report.frameCount <= 0) return fail("export", report.notes);
    return {{"ok",true},{"frames",report.frameCount},{"revision",sequence.revision}};
}
#endif

// Keep every validation constraint inline. Only documentation moves to the
// profile-scoped resource. Do not erase a property actually named description.
constexpr auto toolReferenceUri = "manduo://docs/tools.json";
manduo::program::Catalog buildCatalog(ServerState& state);
#include "application/NativeActions.inc"

// Window identity is checked both before planning and after a successful native
// readback. A late UI acknowledgement must never cause a second edit.
Json cardWindow(const Session& session, const std::string& wid, const std::string& sid,
                int64_t revision) {
    Json result{{"workspaceId",wid},{"projectId",session.projectId()},{"sequenceId",sid}};
#ifdef MANDUO_CAPTIONS
    ensureGui();
    const auto view=manduo::workspace::call(QString::fromStdString(wid), {{"action","status"}}, 1500);
    if (!view.value("ok",false)) result["state"]="unavailable";
    else if (view.value("projectId","")!=session.projectId() || view.value("sequenceId","")!=sid ||
             QDir(QString::fromStdString(view.value("path","")))!=
                 QDir(QString::fromStdString(manduo::pathToUtf8(session.root()))))
        result["state"]="targetChanged";
    else {
        const auto shown=view.value("displayedRevision",int64_t{-1});
        result["displayedRevision"]=shown;
        result["state"]=view.value("revision",int64_t{-1})!=revision || shown>revision ?
            "revisionChanged" : (shown==revision ? "displayed" : "pending");
    }
#else
    result["state"]="unavailable";
#endif
    return result;
}

std::string catalogScope(const ServerState& state) {
    Json scope=Json::array({manduo::application::toolProfileName(state.profile),state.allowedDirs,state.workspaceId});
    if(!state.commandProject.empty()) {
        scope.push_back(state.commandProject);
    } else if(state.session) {
        scope.push_back(manduo::pathToUtf8(state.session->root()));
        scope.push_back(state.session->projectId());
        scope.push_back(state.session->boundRunId().value_or(""));
    }
    scope.push_back(manduo::pathToUtf8(manduo::application::defaultRuntimeRegistryPath().parent_path()));
    return scope.dump();
}

Json nextVersion(const manduo::program::Catalog& catalog) {
    return {{"programVersion",1},{"nextCatalogRev",catalog.revision},{"rulesRev",catalog.rulesRevision}};
}

manduo::program::Catalog buildCatalog(ServerState& state) {
    using namespace manduo::program;
    Catalog catalog;
    auto bind=[&](const std::string& name, const char* description, Json schema, Effect effect,
                 auto native) {
        if(!toolVisibleInProfile(name,state.profile)) return;
        if(supportsView(name)) {
            auto& view=schema["properties"]["view"];
            view=Json::parse(receiptViewSchemaText);
            view["default"]=compactDefault(name)?"summary":"full";
        }
        auto callback=[&state,name,native=std::move(native)](const Json& args) {
            require(toolVisibleInProfile(name,state.profile),"OPERATION_UNAVAILABLE");
            const auto& selection=name=="manduo_plan_decisions" && args.contains("decisionsDoc") ?
                args.at("decisionsDoc") : args;
            if(selection.contains("skillId") && selection.at("skillId").is_string() &&
                manduo::application::officialProgramSkill(selection.at("skillId").get_ref<const std::string&>())) {
                auto skill=manduo::application::resolveEditingSkillJson(selection.at("skillId"),0,executableDirectory());
                if(!skill.value("ok",false))return skill;
                if(name=="manduo_run_start" && args.at("skillVersion")!=skill.at("version"))
                    return Json{{"ok",false},{"code","skill_version_mismatch"},{"message","请重新选择当前安装的创作技能。"}};
            }
            try {
#ifdef MANDUO_CAPTIONS
                auto target=state.workspaceId;
                if(name!="manduo_open_project" && target.empty() && state.session && state.session->boundRunId())
                    target=Runs(state.session->store()).workspaceId(*state.session->boundRunId());
                const bool ownImport=name!="manduo_import_status" ||
                    (!state.importId.empty() && args.value("importId","")==state.importId && args.value("workspaceId","")==state.workspaceId);
                manduo::workspace::Activity activity(state.session.get(),name,args,ensureGui,target,
                    (state.attaching || !ownImport)?nullptr:(state.shortLived?"CLI":"MCP"));
                auto value=native(args,activity,target);
                activity.readResult(value);
#else
                auto value=native(args);
#endif
                if(supportsView(name) && args.value("view",compactDefault(name)?"summary":"full")=="summary") return deliveryView(state,name,value);
                return value;
            } catch(const std::exception&) {
                if(name=="manduo_preview_edit" || name=="manduo_commit_edit") state.closeAutomatic();
                throw;
            }
        };
        require(catalog.operations.emplace(name,Operation{name,description,std::move(schema),effect,std::move(callback)}).second,
                "DUPLICATE_OPERATION");
    };
    static const auto edits=[] {
        auto batch=Json::parse(editBatchSchemaText);
        // Both executable operations require a nonempty batch. The shared
        // document schema also describes intermediate plans, which can be empty.
        batch.at("properties").at("operations")["minItems"]=1;
        return batch;
    }();
    bind("manduo_open_project", "Open an existing project. Pass runId to bind an existing rough-cut run.",
            {{"type", "object"},
             {"properties", {{"path", {{"type", "string"}}}, {"runId", {{"type", "string"}}}}},
             {"required", Json::array({"path"})},
             {"additionalProperties", false}}, Effect::Open,
        [&state](const Json& arguments
#ifdef MANDUO_CAPTIONS
                 ,manduo::workspace::Activity& activity,const std::string& target
#endif
        ) -> Json {
            Json result;
            state.previews.clear();
            state.plans.clear();
            state.receipts.clear();
            state.clearProgramCache();
            state.leaveWorkspace();
            state.session = SessionRegistry::instance().openExisting(manduo::pathFromUtf8(arguments.at("path").get<std::string>()));
            state.session->clearRunBinding();
            bindIfRequested(*state.session, arguments);
            if(arguments.contains("runId") && !state.session->boundRunId()) {
                state.session.reset();
                throw std::runtime_error("managed_write_refused");
            }
            result = {{"ok", true},
                             {"projectId", state.session->projectId()},
                             {"path", manduo::pathToUtf8(state.session->root())},
                             {"revision", state.session->store().currentRevision()},
                             {"runId", state.session->boundRunId() ? Json(*state.session->boundRunId()) : Json(nullptr)}};
            return result;
        });
    bind("manduo_project_status", "Read the open project's path, revision and sequences.", emptyObjectSchema(), Effect::Read,
        [&state](const Json& arguments
#ifdef MANDUO_CAPTIONS
                 ,manduo::workspace::Activity& activity,const std::string& target
#endif
        ) -> Json {
            Json result;
            auto& session = requireSession(state);
            result = {{"ok", true},
                             {"projectId", session->projectId()},
                             {"path", manduo::pathToUtf8(session->root())},
                             {"revision", session->store().currentRevision()},
                             {"sequences", session->store().sequenceIds()},
                             {"runId", session->boundRunId() ? Json(*session->boundRunId()) : Json(nullptr)}};
            return result;
        });
    bind("manduo_preview_edit", "Validate a non-empty edit batch (or planRef) without changing the timeline. See manduo://contracts/roughcut/v1/edit-batch.schema.json. Pass exactly one of batch or planRef.",
            {{"type", "object"},
             {"properties", {{"batch", edits}, {"planRef", {{"type", "string"}}}}},
             {"oneOf",Json::parse(R"([{"required":["batch"]},{"required":["planRef"]}])")}, {"additionalProperties", false}}, Effect::Preview,
        [&state](const Json& arguments
#ifdef MANDUO_CAPTIONS
                 ,manduo::workspace::Activity& activity,const std::string& target
#endif
        ) -> Json {
            Json result;
            auto& session = requireSession(state);
            auto& store = session->store();
            const std::string instanceKey = manduo::pathToUtf8(store.root()) + "|" + session->projectId();
            const bool hasBatch = arguments.contains("batch") && !arguments["batch"].is_null();
            const bool hasPlanRef = arguments.contains("planRef") && !arguments["planRef"].is_null();
            if (hasBatch == hasPlanRef) {
                result = {{"ok", false}, {"code", "invalid_arguments"},
                                 {"message", "Pass exactly one of batch or planRef (not both and not neither)."}};
            } else {
                Json b;
                bool resolvedOk = true;
                if (hasPlanRef) {
                    const auto ref = arguments.value("planRef", std::string{});
                    auto pit = state.plans.find(ref);
                    if (pit == state.plans.end() || pit->second.instanceKey != instanceKey) {
                        result = {{"ok", false}, {"code", "plan_ref_invalid_or_expired"},
                                         {"message", "planRef not found for current project instance"}};
                        resolvedOk = false;
                    } else {
                        b = pit->second.batch;
                    }
                } else if (!arguments["batch"].is_object()) {
                    result = {{"ok", false}, {"code", "invalid_arguments"},
                                     {"message", "batch object is required"}};
                    resolvedOk = false;
                } else {
                    b = arguments["batch"];
                }
                if (resolvedOk) {
                    std::string missing;
                    if (!b.contains("projectId") || !b["projectId"].is_string() || b["projectId"].get<std::string>().empty()) missing = "batch.projectId";
                    else if (!b.contains("sequenceId") || !b["sequenceId"].is_string()) missing = "batch.sequenceId";
                    else if (!b.contains("requestId") || !b["requestId"].is_string()) missing = "batch.requestId";
                    else if (!b.contains("expectedRevision") || !b["expectedRevision"].is_number_integer()) missing = "batch.expectedRevision";
                    else if (!b.contains("operations") || !b["operations"].is_array()) missing = "batch.operations";
                    if (!missing.empty()) {
                        result = {{"ok", false}, {"code", "invalid_arguments"},
                                         {"message", "missing or invalid required field: " + missing},
                                         {"activeProjectId", session->projectId()},
                                         {"nextAction", "Include " + missing + " in batch (active projectId is '" + session->projectId() + "')."}};
                    } else if (b["operations"].empty()) {
                        result = {{"ok", false}, {"code", "invalid_arguments"},
                                         {"message", "batch.operations must contain at least one edit."}};
                    } else {
                        prepareVisualEdit(state,b,false);
#ifdef MANDUO_CAPTIONS
                        // A window-bound run already publishes ordered preview and commit events.
                        if (target.empty() && (!b.contains("runId") || Runs(store).workspaceId(b.at("runId")).empty()))
                            activity.timeline(*session,b,ensureGui);
#endif
                        Json changes = Json::array();
                        const auto preview = store.preview(agentEditBatch(store,b),nullptr,nullptr,&changes);
                        Json out = {{"ok", preview.ok}, {"revision", preview.unchangedRevision}, {"changes", Json::array()}};
                        for (const auto& change : preview.changes) out["changes"].push_back(manduo::changeToJson(change));
                        if (b.contains("runId")) {
                            const auto rid=b.at("runId").get<std::string>();
                            Runs runs(store);
                            if (!runs.workspaceId(rid).empty()) {
                                auto event=runs.preview(rid,b.at("requestId").get<std::string>(),preview.unchangedRevision,changes,preview.ok);
                                if (!event.value("ok",false)) throw std::runtime_error(event.value("code","preview_refused"));
                                out["runId"]=rid;
                                if (!preview.ok) state.closeAutomatic();
                            }
                        }
                        if (preview.ok) {
                            const std::string batchDigest = manduo::project::sha256Bytes(b.dump());
                            const std::string previewRef = "prv_" + manduo::project::sha256Bytes(instanceKey + "|" + batchDigest + "|" + std::to_string(preview.unchangedRevision)).substr(0, 16);
                            state.previews[previewRef] = {instanceKey, b.value("sequenceId", std::string{}), b.value("expectedRevision", int64_t{0}), batchDigest, b};
                            out["previewRef"] = previewRef;
                        }
                        if (preview.error) {
                            Json error = {{"code", preview.error->code}, {"message", preview.error->message}};
                            if (preview.error->expected) error["expected"] = *preview.error->expected;
                            if (preview.error->actual) error["actual"] = *preview.error->actual;
                            out["error"] = withNext(std::move(error));
                        }
                        result = out;
                    }
                }
            }
            return result;
        });
    bind("manduo_commit_edit", "Commit an edit batch (or previewRef) through the same ProjectStore as the CLI. See manduo://contracts/roughcut/v1/edit-batch.schema.json. Pass exactly one of batch or previewRef.",
            {{"type", "object"},
             {"properties", {{"workspace",Json::parse(R"({"type":"object","properties":{"workspaceId":{"type":"string","minLength":1},"projectId":{"type":"string","minLength":1},"sequenceId":{"type":"string","minLength":1}},"additionalProperties":false,"required":["workspaceId","projectId","sequenceId"]})")}, {"batch", edits}, {"previewRef", {{"type", "string"}}}, {"runId", {{"type", "string"}}}}},
             {"oneOf",Json::parse(R"([{"required":["batch"]},{"required":["previewRef"]}])")}, {"additionalProperties", false}}, Effect::Commit,
        [&state](const Json& arguments
#ifdef MANDUO_CAPTIONS
                 ,manduo::workspace::Activity& activity,const std::string& target
#endif
        ) -> Json {
            Json result;
            auto& session = requireSession(state);
            const std::string instanceKey = manduo::pathToUtf8(session->store().root()) + "|" + session->projectId();
            const bool hasBatch = arguments.contains("batch") && !arguments["batch"].is_null();
            const bool hasPreviewRef = arguments.contains("previewRef") && !arguments["previewRef"].is_null();
            if (hasBatch == hasPreviewRef) {
                result = {{"ok", false}, {"code", "invalid_arguments"},
                                 {"message", "Pass exactly one of batch or previewRef (not both and not neither)."}};
            } else {
                Json batchJson;
                bool resolvedOk = true;
                if (hasPreviewRef) {
                    const auto ref = arguments.value("previewRef", std::string{});
                    auto pit = state.previews.find(ref);
                    if (pit == state.previews.end() || pit->second.instanceKey != instanceKey) {
                        result = {{"ok", false}, {"code", "preview_ref_invalid_or_expired"},
                                         {"message", "previewRef not found for current project instance"}};
                        resolvedOk = false;
                    } else {
                        batchJson = pit->second.batch;
                    }
                } else {
                    batchJson = arguments.at("batch");
                }
                if (resolvedOk) {
                    if (arguments.contains("runId")) {
                        if (batchJson.contains("runId") && batchJson.at("runId")!=arguments.at("runId"))
                            throw std::runtime_error("managed_write_refused");
                        batchJson["runId"] = arguments.at("runId");
                    }
                    if (!arguments.contains("workspace")) prepareVisualEdit(state,batchJson,true);
                    const auto runId = batchJson.value("runId", "");
                    const auto sequenceId = batchJson.value("sequenceId", "");
                    Json guardFailure;
#ifdef MANDUO_CAPTIONS
                    // A guarded commit binds to one visible window and never starts a managed run.
                    if (arguments.contains("workspace") && !replayRequest(*session, batchJson)) {
                        const auto& guard = arguments.at("workspace");
                        const auto wid = guard.is_object() ? guard.value("workspaceId", "") : std::string{};
                        const auto pid = guard.is_object() ? guard.value("projectId", "") : std::string{};
                        const auto sid = guard.is_object() ? guard.value("sequenceId", "") : std::string{};
                        if (wid.empty() || pid.empty() || sid.empty()) guardFailure = {{"ok",false},{"code","workspace_guard_invalid"}};
                        else if (session->boundRunId()) guardFailure = {{"ok",false},{"code","workspace_managed_run"}};
                        else {
                            ensureGui();
                            const auto snap = manduo::workspace::call(QString::fromStdString(wid), {{"action","status"}}, 1500);
                            if (!snap.value("ok", false)) guardFailure = {{"ok",false},{"code","workspace_closed"}};
                            else if (snap.value("projectId","") != pid || pid != session->projectId() ||
                                     QDir(QString::fromStdString(snap.value("path",""))) != QDir(QString::fromStdString(manduo::pathToUtf8(session->root()))))
                                guardFailure = {{"ok",false},{"code","workspace_project_changed"}};
                            else if (snap.value("sequenceId","") != sid || sid != sequenceId) guardFailure = {{"ok",false},{"code","workspace_sequence_changed"}};
                            else if (!snap.value("runId","").empty()) guardFailure = {{"ok",false},{"code","workspace_managed_run"}};
                            else if (snap.value("busy", false) || snap.value("analyzing", false)) guardFailure = {{"ok",false},{"code","workspace_busy"}};
                        }
                    }
#else
                    if (arguments.contains("workspace")) guardFailure = {{"ok",false},{"code","workspace_closed"}};
#endif
                    if (guardFailure.is_object()) {
                        result = guardFailure;
                    } else if (Json blocked = managedBlock(*session, runId, sequenceId, true); blocked.is_object()) {
                        result = std::move(blocked);
                    } else {
                        auto& store = session->store();
#ifdef MANDUO_CAPTIONS
                        if (target.empty() && (runId.empty() || Runs(store).workspaceId(runId).empty()))
                            activity.timeline(*session,batchJson,ensureGui);
#endif
                        Json fullOut = commitOut(store.commit(agentEditBatch(store, batchJson)));
#ifdef MANDUO_CAPTIONS
                        // Only fresh commits have changes. The editor reads its own durable receipt.
                        if (fullOut.value("ok",false) && !fullOut.at("changes").empty())
                            activity.report({{"requestId",batchJson.at("requestId")}});
                        if (fullOut.value("ok",false) && arguments.contains("workspace") && arguments.at("workspace").is_object()) {
                            const auto wid = QString::fromStdString(arguments.at("workspace").value("workspaceId", ""));
                            QDeadlineTimer shown(5000);
                            Json view;
                            do {
                                view = manduo::workspace::call(wid, {{"action","status"}}, 750);
                                if (view.value("displayedRevision", int64_t{-1}) >= fullOut.value("revision", int64_t{0})) break;
                                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                            } while (!shown.hasExpired());
                            fullOut["workspace"] = {{"workspaceId", wid.toStdString()}, {"displayedRevision", view.value("displayedRevision", int64_t{-1})}};
                        }
#endif
                        if (!runId.empty()) fullOut["runId"]=runId;
                        if (!runId.empty() && state.automaticRun==runId) {
                            if (fullOut.value("ok",false)) {
                                try { confirmRun(state,runId,true); fullOut["presentation"]="synchronized"; }
                                catch (const std::exception& ex) { fullOut["presentation"]=ex.what(); }
                            }
                            state.closeAutomatic(fullOut.value("ok",false));
                        }
                        result = fullOut;
                    }
                }
            }
            return result;
        });
    bind("manduo_edit_receipt", "Look up a committed edit receipt by requestId without writing. Use after a lost commit reply before any retry.",
            {{"type","object"},{"properties",{{"requestId",{{"type","string"},{"minLength",1}}}}},{"required",Json::array({"requestId"})},{"additionalProperties",false}}, Effect::Read,
        [&state](const Json& arguments
#ifdef MANDUO_CAPTIONS
                 ,manduo::workspace::Activity& activity,const std::string& target
#endif
        ) -> Json {
            Json result;
            auto& store = requireSession(state)->store();
            if (!arguments.contains("requestId") || !arguments.at("requestId").is_string())
                throw manduo::program::Error("INVALID_ARGUMENTS");
            result = manduo::application::lookupEditReceipt(store, arguments.at("requestId").get<std::string>());
            return result;
        });
    auto timelineRead=[&state](const Json& args, auto fn) {
        auto session=requireSession(state);
        auto& store=session->store();
        const auto requested=args.value("sequenceId",session->boundSequenceId().value_or(""));
        if (session->boundSequenceId() && requested!=*session->boundSequenceId())
            throw std::runtime_error("managed_write_refused");
        return fn(*session, store.loadSequence(store.resolveSequence(requested)));
    };
    bind("manduo_find_marked_clips",
         "List colored clips/markers or timeline notes (便签/修改意见) with view='notes'.",
         Json::parse(R"({"type":"object","properties":{"sequenceId":{"type":"string"},"trackId":{"type":"string","minLength":1},"labelColor":{"type":"string","enum":["red","orange","yellow","green","teal","blue","purple","pink"]},"includeMarkers":{"type":"boolean"},"view":{"type":"string","enum":["clips","notes"]},"includeHits":{"type":"boolean"},"emptyOnly":{"type":"boolean"},"noteId":{"type":"string","minLength":1},"cursor":{"type":"string","minLength":1},"limit":{"type":"integer","minimum":1,"maximum":200},"textOffset":{"type":"integer","minimum":0},"hitsOffset":{"type":"integer","minimum":0}},"additionalProperties":false})"),
         Effect::Read, [&state](const Json& args, auto&&...) -> Json {
             auto session=requireSession(state);
             auto& store=session->store();
             const auto view=args.value("view","clips");
             const bool hasNoteArg=args.contains("includeHits") || args.contains("emptyOnly") ||
                 args.contains("noteId") || args.contains("cursor") || args.contains("limit") ||
                 args.contains("textOffset") || args.contains("hitsOffset");
             const bool hasClipArg=args.contains("labelColor") || args.contains("includeMarkers");
             if ((view=="notes" && hasClipArg) || (view!="notes" && hasNoteArg))
                 return {{"ok",false},{"code","CONFLICTING_ARGUMENTS"}};
             const auto requested=args.value("sequenceId",session->boundSequenceId().value_or(""));
             if (session->boundSequenceId() && requested!=*session->boundSequenceId())
                 throw std::runtime_error("managed_write_refused");
             if (view=="notes") {
                 if (requested.empty()) {
                     const auto ids=store.sequenceIds();
                     if (ids.size()>1) {
                         Json candidates=Json::array();
                         for (const auto& id:ids) {
                             const auto s=store.loadSequence(id);
                             candidates.push_back({{"sequenceId",id},{"name",s.name}});
                         }
                         return {{"ok",false},{"code","SEQUENCE_REQUIRED"},{"sequences",std::move(candidates)}};
                     }
                 }
                 const auto seq=store.loadSequence(store.resolveSequence(requested));
                 const auto trackFilter=args.value("trackId","");
                 if (!trackFilter.empty() && !manduo::findTrack(seq,trackFilter))
                     return {{"ok",false},{"code","TRACK_NOT_FOUND"}};
                 const bool includeHits=args.value("includeHits",false);
                 const bool emptyOnly=args.value("emptyOnly",false);
                 const auto noteIdFilter=args.value("noteId","");
                 const int limit=args.value("limit",100);
                 const size_t reqTextOffset=static_cast<size_t>(std::max<int64_t>(0,args.value("textOffset",int64_t{0})));
                 const size_t reqHitsOffset=static_cast<size_t>(std::max<int64_t>(0,args.value("hitsOffset",int64_t{0})));
                 const auto cursor=args.value("cursor","");
                 if (noteIdFilter.empty() && (reqTextOffset>0 || reqHitsOffset>0))
                     return {{"ok",false},{"code","INVALID_ARGUMENTS"}};
                 if (!noteIdFilter.empty() && !cursor.empty())
                     return {{"ok",false},{"code","CONFLICTING_ARGUMENTS"}};
                 auto isBlankUtf8=[](const std::string& text) {
                     for (size_t i=0;i<text.size();) {
                         const unsigned char c=static_cast<unsigned char>(text[i]);
                         if (c==' ' || c=='\t' || c=='\n' || c=='\r' || c=='\v' || c=='\f') { ++i; continue; }
                         if (c==0xC2 && i+1<text.size() && static_cast<unsigned char>(text[i+1])==0xA0) { i+=2; continue; }
                         if (c==0xE3 && i+2<text.size() && static_cast<unsigned char>(text[i+1])==0x80 &&
                             static_cast<unsigned char>(text[i+2])==0x80) { i+=3; continue; }
                         return false;
                     }
                     return true;
                 };
                 auto utf8Slice=[](const std::string& s, size_t offset, size_t maxBytes, bool& complete, size_t& nextOffset) {
                     if (offset>=s.size()) { complete=true; nextOffset=s.size(); return std::string{}; }
                     size_t start=offset;
                     while (start<s.size() && (static_cast<unsigned char>(s[start])&0xC0)==0x80) ++start;
                     if (start+maxBytes>=s.size()) { complete=true; nextOffset=s.size(); return s.substr(start); }
                     size_t end=start+maxBytes;
                     while (end>start && (static_cast<unsigned char>(s[end])&0xC0)==0x80) --end;
                     if (end==start) {
                         end=start+1;
                         while (end<s.size() && (static_cast<unsigned char>(s[end])&0xC0)==0x80) ++end;
                     }
                     complete=(end>=s.size());
                     nextOffset=end;
                     return s.substr(start, end-start);
                 };
                 auto sortedNotes=seq.notes;
                 manduo::sortNotes(sortedNotes);
                 struct IndexedNote { int64_t index; const manduo::TimelineNote* note; };
                 std::vector<IndexedNote> filtered;
                 filtered.reserve(sortedNotes.size());
                 for (size_t i=0;i<sortedNotes.size();++i) {
                     const auto& n=sortedNotes[i];
                     if (emptyOnly && !isBlankUtf8(n.text)) continue;
                     if (!noteIdFilter.empty() && n.id!=noteIdFilter) continue;
                     filtered.push_back({static_cast<int64_t>(i+1), &n});
                 }
                 const std::string queryDigest=manduo::project::sha256Bytes(
                     Json::array({session->projectId(), seq.sequenceId, seq.revision, trackFilter, includeHits, emptyOnly}).dump());
                 auto cursorToken=[&](const std::string& nextId) {
                     return manduo::project::sha256Bytes(queryDigest+"|"+nextId).substr(0,24);
                 };
                 size_t startIdx=0;
                 if (!cursor.empty()) {
                     bool found=false;
                     for (size_t i=0;i<filtered.size();++i) {
                         if (cursorToken(filtered[i].note->id)==cursor) { startIdx=i; found=true; break; }
                     }
                     if (!found) return {{"ok",false},{"code","INVALID_CURSOR"}};
                 }
                 auto collectHits=[&](const manduo::TimelineNote& n) {
                     Json hits=Json::array();
                     for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks}) {
                         for (const auto& track:*tracks) {
                             if (!trackFilter.empty() && track.trackId!=trackFilter) continue;
                             auto it=std::lower_bound(track.clips.begin(),track.clips.end(),n.begin,
                                 [](const manduo::Clip& c,int64_t b){ return c.timeline.end<=b; });
                             for (; it!=track.clips.end() && it->timeline.begin<n.end; ++it) {
                                 const int64_t b=std::max(n.begin,it->timeline.begin);
                                 const int64_t e=std::min(n.end,it->timeline.end);
                                 if (e>b) {
                                     hits.push_back({{"type","clip"},{"trackId",track.trackId},{"clipId",it->clipId},
                                         {"kind",track.kind==manduo::TrackKind::Audio?"audio":"video"},
                                         {"begin",b},{"end",e},{"enabled",it->enabled},
                                         {"locked",track.locked},{"hidden",track.hidden},{"muted",track.muted}});
                                 }
                             }
                         }
                     }
                     if (trackFilter.empty()) {
                         for (const auto& cue:seq.captions) {
                             const int64_t b=std::max(n.begin,cue.begin);
                             const int64_t e=std::min(n.end,cue.end);
                             if (e>b) hits.push_back({{"type","caption"},{"id",cue.id},{"role",cue.role},{"begin",b},{"end",e},{"visible",cue.visible}});
                         }
                     }
                     for (const auto& adj:seq.adjustments) {
                         if (!trackFilter.empty() && adj.trackId!=trackFilter) continue;
                         const int64_t b=std::max(n.begin,adj.begin);
                         const int64_t e=std::min(n.end,adj.end);
                         if (e>b) hits.push_back({{"type","adjustment"},{"id",adj.id},{"trackId",adj.trackId},{"begin",b},{"end",e},{"enabled",adj.enabled}});
                     }
                     if (trackFilter.empty()) {
                         for (const auto& ref:seq.nested) {
                             const int64_t b=std::max(n.begin,ref.begin);
                             const int64_t e=std::min(n.end,ref.end);
                             if (e>b) hits.push_back({{"type","nested"},{"id",ref.id},{"childId",ref.childId},{"begin",b},{"end",e}});
                         }
                     }
                     return hits;
                 };
                 constexpr size_t kPageBudget=48*1024;
                 constexpr size_t kSingleTextCap=16*1024;
                 constexpr size_t kSingleHitsCap=100;
                 size_t usedBytes=0;
                 Json rows=Json::array();
                 Json nextCursor=nullptr;
                 for (size_t i=startIdx;i<filtered.size();++i) {
                     if (static_cast<int>(rows.size())>=limit) {
                         nextCursor=cursorToken(filtered[i].note->id);
                         break;
                     }
                     const auto& n=*filtered[i].note;
                     bool textComplete=true;
                     size_t nextTextOffset=n.text.size();
                     const size_t tOff=!noteIdFilter.empty()?reqTextOffset:0;
                     const auto textPart=utf8Slice(n.text,tOff,kSingleTextCap,textComplete,nextTextOffset);
                     Json entry={{"index",filtered[i].index},{"id",n.id},{"begin",n.begin},{"end",n.end},
                                 {"text",textPart},{"textComplete",textComplete}};
                     if (!textComplete) entry["nextTextOffset"]=nextTextOffset;
                     if (includeHits) {
                         const auto allHits=collectHits(n);
                         const size_t hOff=!noteIdFilter.empty()?reqHitsOffset:0;
                         const size_t hStart=std::min(hOff,allHits.size());
                         const size_t hEnd=std::min(allHits.size(),hStart+kSingleHitsCap);
                         Json pageHits=Json::array();
                         for (size_t h=hStart;h<hEnd;++h) pageHits.push_back(allHits[h]);
                         const bool hitsComplete=(hEnd>=allHits.size());
                         entry["hits"]=std::move(pageHits);
                         entry["hitsComplete"]=hitsComplete;
                         entry["hitsTotal"]=allHits.size();
                         if (!hitsComplete) entry["nextHitsOffset"]=hEnd;
                     }
                     const size_t rowBytes=entry.dump().size();
                     if (!rows.empty() && usedBytes+rowBytes>kPageBudget) {
                         nextCursor=cursorToken(n.id);
                         break;
                     }
                     usedBytes+=rowBytes;
                     rows.push_back(std::move(entry));
                 }
                 return {{"ok",true},{"projectId",session->projectId()},{"sequenceId",seq.sequenceId},
                         {"revision",seq.revision},{"frameRate",{{"num",seq.frameRate.num},{"den",seq.frameRate.den}}},
                         {"total",filtered.size()},{"nextCursor",nextCursor},{"notes",std::move(rows)}};
             }
             const auto seq=store.loadSequence(store.resolveSequence(requested));
             const auto trackId=args.value("trackId","");
             const auto color=args.value("labelColor","");
             if (!trackId.empty() && !manduo::findTrack(seq,trackId))
                 return {{"ok",false},{"code","TRACK_NOT_FOUND"}};
             Json hits=Json::array();
             for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks}) {
                 for (const auto& track:*tracks) {
                     if (!trackId.empty() && track.trackId!=trackId) continue;
                     for (const auto& c:track.clips) {
                         if (c.labelColor.empty() || (!color.empty() && c.labelColor!=color)) continue;
                         hits.push_back({{"trackId",track.trackId},{"clipId",c.clipId},
                             {"kind",track.kind==manduo::TrackKind::Audio?"audio":"video"},
                             {"labelColor",c.labelColor},{"assetVersionId",c.assetVersionId},
                             {"begin",c.timeline.begin},{"end",c.timeline.end},{"enabled",c.enabled},
                             {"locked",track.locked},{"hidden",track.hidden},{"muted",track.muted}});
                     }
                 }
             }
             std::stable_sort(hits.begin(),hits.end(),[](const Json& a,const Json& b) {
                 return a.at("begin")<b.at("begin");
             });
             Json result{{"ok",true},{"sequenceId",seq.sequenceId},{"revision",seq.revision},
                         {"frameRate",{{"num",seq.frameRate.num},{"den",seq.frameRate.den}}},
                         {"clipCount",hits.size()},{"clips",std::move(hits)}};
             if (args.value("includeMarkers",true)) result["markers"]=seq.markers;
             return result;
         });
    bind("manduo_map_timeline",
         "Map source seconds through manual edits to all surviving timeline frames. Groups never bridge removed time for interpolation. Use includeGroups=false for compact word lookup.",
         manduo::application::timelineMapSchema(), Effect::Read,
         [timelineRead](const Json& args, auto&&...) {
             return timelineRead(args,[&](auto&,const auto& seq) {
                 return manduo::application::mapTimeline(seq,args);
             });
         });
    bind("manduo_plan_card_replacement",
         "Plan an atomic picture-only replacement. Provide explicit old clip IDs and ordered gap-free cards using imported media. Pass planRef to preview_edit within the session; keep guard for verify_card_replacement.",
         manduo::application::cardPlanSchema(), Effect::Read,
         [timelineRead,&state](const Json& args, auto&&...) {
             return timelineRead(args,[&](auto& session,const auto& seq) -> Json {
                 auto result=manduo::application::planCardReplacement(session.store(),seq,args);
                 const auto wid=args.value("workspaceId","");
                 if (result.value("ok",false) && !wid.empty()) {
                     auto window=cardWindow(session,wid,args.at("sequenceId"),seq.revision);
                     if (window.at("state")!="displayed")
                         return {{"ok",false},{"code","workspace_not_ready"},{"workspace",window}};
                     result["workspace"]={{"workspaceId",wid},{"projectId",session.projectId()},
                                          {"sequenceId",args.at("sequenceId")}};
                 }
                 if (result.value("ok",false)) {
                     const auto instance=manduo::pathToUtf8(session.root())+"|"+session.projectId();
                     const auto& batch=result.at("batch");
                     const auto ref="card_"+manduo::project::sha256Bytes(instance+"|"+batch.dump()).substr(0,32);
                     state.plans[ref]={instance,seq.sequenceId,seq.revision,batch};
                     result["planRef"]=ref;
                     if (!args.value("includeBatch",true)) result.erase("batch");
                 }
                 return result;
             });
         });
    bind("manduo_verify_card_replacement",
         "Verify a planned edit against saved timeline and optional original window. If saved=true and display pending, repeat verification only; never repeat the commit.",
         manduo::application::cardVerifySchema(), Effect::Read,
         [timelineRead](const Json& args, auto&&...) {
             return timelineRead(args,[&](auto& session,const auto& seq) {
                 auto result=manduo::application::verifyCardReplacement(session.store(),seq,args);
                 if (!result.value("ok",false)) return result;
                 result["saved"]=true;
                 const auto wid=args.at("guard").value("workspaceId","");
                 if (!wid.empty()) {
                     auto window=cardWindow(session,wid,args.at("sequenceId"),seq.revision);
                     result["verified"]=window.at("state")=="displayed";
                     result["workspace"]=window;
                 }
                 return result;
             });
         });
    bind("manduo_dump_sequence", "Dump a sequence as JSON. Use range for one half-open frame interval, then pass clipId and revision to manduo_transcribe_source. summaryOnly or trackIds give a compact inspection.",
            {{"type", "object"},
             {"properties",
              {{"sequenceId", {{"type", "string"}}},
               {"summaryOnly", {{"type", "boolean"}}},
               {"range", Json::parse(R"({"type":"object","properties":{"beginFrame":{"type":"integer"},"endFrame":{"type":"integer"}},"required":["beginFrame","endFrame"],"additionalProperties":false})")},
               {"sfxAlignment", Json::parse(R"({"type":"object","description":"Suggest non-ripple preview_edit operations for a heard impact on an existing SFX clip.","properties":{"clipId":{"type":"string"},"cueFrame":{"type":"integer"},"sourceAnchorSample":{"type":"integer"}},"required":["clipId","cueFrame","sourceAnchorSample"],"additionalProperties":false})")},
               {"trackIds", {{"type", "array"}, {"items", {{"type", "string"}}}}}}},
             {"additionalProperties", false}}, Effect::Read,
        [&state](const Json& arguments
#ifdef MANDUO_CAPTIONS
                 ,manduo::workspace::Activity& activity,const std::string& target
#endif
        ) -> Json {
            Json result;
            auto targetId=[&] {
                auto session=requireSession(state);
                const auto requested=arguments.value("sequenceId",session->boundSequenceId().value_or(""));
                if (session->boundSequenceId() && requested!=*session->boundSequenceId())
                    throw std::runtime_error("managed_write_refused");
                return session->store().resolveSequence(requested);
            };
            auto& store = requireSession(state)->store();
            auto seq = store.loadSequence(targetId());
            const auto review = manduo::application::pendingSfxReviews(store,seq);
            const bool summaryOnly = arguments.value("summaryOnly", false);
            std::unordered_set<std::string> filterTracks;
            if (arguments.contains("trackIds") && arguments["trackIds"].is_array()) {
                for (const auto& t : arguments["trackIds"]) {
                    if (t.is_string()) filterTracks.insert(t.get<std::string>());
                }
            }
            if (!filterTracks.empty()) {
                auto keep = [&](std::vector<manduo::Track>& tracks) {
                    tracks.erase(std::remove_if(tracks.begin(), tracks.end(),
                        [&](const manduo::Track& tr) { return filterTracks.count(tr.trackId) == 0; }), tracks.end());
                };
                keep(seq.videoTracks);
                keep(seq.audioTracks);
            }
            if (arguments.contains("range") && (summaryOnly || arguments.contains("sfxAlignment"))) {
                result = {{"ok", false}, {"error", {{"code", "invalid_arguments"},
                    {"message", "range cannot be combined with summaryOnly or sfxAlignment"}}}};
            } else if (arguments.contains("range")) {
                const auto begin=arguments.at("range").at("beginFrame").get<int64_t>();
                const auto end=arguments.at("range").at("endFrame").get<int64_t>();
                if (begin<0 || end<=begin) {
                    result = {{"ok", false}, {"error", {{"code", "invalid_range"},
                        {"message", "range requires beginFrame>=0 and endFrame>beginFrame"}}}};
                } else {
                    const auto fps=seq.frameRate.toDouble();
                    auto rangeTracks=[&](const std::vector<manduo::Track>& tracks) {
                        Json arr=Json::array();
                        for (const auto& tr:tracks) {
                            Json clips=Json::array();
                            for (const auto& c:tr.clips) {
                                const auto visBegin=std::max(begin,c.timeline.begin);
                                const auto visEnd=std::min(end,c.timeline.end);
                                if (visEnd<=visBegin) continue;
                                const auto [srcA,srcB]=manduo::application::sourceFramesInRange(c,visBegin,visEnd,seq.frameRate);
                                Json cj={{"clipId",c.clipId},{"assetVersionId",c.assetVersionId},
                                         {"timeline",{{"begin",c.timeline.begin},{"end",c.timeline.end}}},
                                         {"visible",{{"begin",visBegin},{"end",visEnd}}},
                                         {"sourceSeconds",Json::array({srcA/fps,srcB/fps})}};
                                if (!c.labelColor.empty()) cj["labelColor"]=c.labelColor;
                                if (!c.enabled) cj["enabled"]=false;
                                if (c.speed.has_value()) cj["hasSpeedCurve"]=true;
                                clips.push_back(std::move(cj));
                            }
                            arr.push_back({{"trackId",tr.trackId},{"locked",tr.locked},{"muted",tr.muted},
                                           {"clips",std::move(clips)}});
                        }
                        return arr;
                    };
                    Json captions=Json::array(), markers=Json::array(), notes=Json::array();
                    for (const auto& cue:seq.captions) if (cue.end>begin && cue.begin<end)
                        captions.push_back({{"begin",cue.begin},{"end",cue.end},{"text",cue.text},{"clipId",cue.clipId}});
                    for (const auto& marker:seq.markers) if (marker.frame>=begin && marker.frame<end)
                        markers.push_back({{"frame",marker.frame},{"id",marker.id},{"name",marker.name}});
                    for (const auto& note:seq.notes) if (note.end>begin && note.begin<end)
                        notes.push_back({{"id",note.id},{"begin",note.begin},{"end",note.end},{"text",note.text}});
                    Json sequence={{"sequenceId",seq.sequenceId},{"revision",seq.revision},
                                   {"frameRate",{{"num",seq.frameRate.num},{"den",seq.frameRate.den}}},
                                   {"range",{{"beginFrame",begin},{"endFrame",end}}},
                                   {"videoTracks",rangeTracks(seq.videoTracks)},
                                   {"audioTracks",rangeTracks(seq.audioTracks)},
                                   {"captions",std::move(captions)},{"markers",std::move(markers)},{"notes",std::move(notes)}};
                    result={{"ok",true},{"sequence",std::move(sequence)},{"sfxReviewRequired",review}};
                }
            } else if (arguments.contains("sfxAlignment")) {
                result = manduo::application::sfxAlignment(store,seq,arguments.at("sfxAlignment"));
            } else if (!summaryOnly) {
                auto seqJson = manduo::toJson(seq);
                seqJson["noteCount"] = seq.notes.size();
                seqJson.erase("notes");
                result = {{"ok", true}, {"sequence", std::move(seqJson)}, {"sfxReviewRequired",review}};
            } else {
                int64_t endFrame = 0;
                auto summarizeTracks = [&](const std::vector<manduo::Track>& tracks) {
                    Json arr = Json::array();
                    for (const auto& tr : tracks) {
                        Json clips = Json::array();
                        for (const auto& c : tr.clips) {
                            if (c.enabled) endFrame = std::max(endFrame, c.timeline.end);
                            Json cj = {{"clipId", c.clipId},
                                       {"assetVersionId", c.assetVersionId},
                                       {"timeline", {{"begin", c.timeline.begin}, {"end", c.timeline.end}}}};
                            if (!c.labelColor.empty()) cj["labelColor"]=c.labelColor;
                        if (!c.enabled) cj["enabled"] = false;
                            if (c.speed.has_value()) cj["hasSpeedCurve"] = true;
                            clips.push_back(std::move(cj));
                        }
                        arr.push_back({{"trackId", tr.trackId},
                                       {"locked", tr.locked},
                                       {"muted", tr.muted},
                                       {"clipCount", tr.clips.size()},
                                       {"clips", std::move(clips)}});
                    }
                    return arr;
                };
                Json vTracks = summarizeTracks(seq.videoTracks);
                Json aTracks = summarizeTracks(seq.audioTracks);
                Json summary = {{"sequenceId", seq.sequenceId},
                                {"revision", seq.revision},
                                {"width", seq.width},
                                {"height", seq.height},
                                {"frameRate", {{"num", seq.frameRate.num}, {"den", seq.frameRate.den}}},
                                {"endFrame", endFrame},
                                {"captionCount", seq.captions.size()},
                                {"markerCount", seq.markers.size()},
                                {"noteCount", seq.notes.size()},
                                {"videoTracks", std::move(vTracks)},
                                {"audioTracks", std::move(aTracks)}};
                result = {{"ok", true}, {"summaryOnly", true}, {"sequence", std::move(summary)}, {"sfxReviewRequired",review}};
            }
            return result;
        });

    auto add=[&](Json (NativeActions::*method)(),const char* n,const char* description, Json input,bool readOnly) {
        std::string name(n);
        auto effect=classify(name,readOnly);
        bind(name,description,std::move(input),effect,[&state,name,method,readOnly,media=catalog.media](Json arguments
#ifdef MANDUO_CAPTIONS
                ,manduo::workspace::Activity& activity,const std::string&
#endif
            ) -> Json {
            if (arguments.contains("skillId") && (name == "manduo_attach_music" || name == "manduo_patch_captions" ||
                name == "manduo_read_source_frames")) {
                const auto skill = manduo::application::resolveEditingSkillJson(arguments.at("skillId").get<std::string>(), 0, executableDirectory());
                if (!skill.value("ok",false)) return skill;
                const auto& profile = skill.at("profile");
                if (name == "manduo_attach_music" && !arguments.contains("duckGainDb") && profile.contains("audio"))
                    arguments["duckGainDb"] = profile["audio"].value("duckingDb",-12.0);
                if (name == "manduo_patch_captions" && profile.contains("captions")) {
                    for (auto& patch : arguments.at("patches")) {
                        if (patch.value("action","update") != "insert") continue;
                        for (const auto key : {"role","size","y","background"})
                            if (!patch.contains(key) && profile["captions"].contains(key)) patch[key] = profile["captions"][key];
                    }
                }
                if (name == "manduo_read_source_frames" && profile.contains("sampling") && !arguments.contains("samplingStrategy"))
                    arguments["samplingStrategy"] = profile["sampling"].value("preferredStrategy","stratified_chronological");
            }
            NativeActions native{state,name,arguments,*media,readOnly
#ifdef MANDUO_CAPTIONS
                ,activity
#endif
            };
            return (native.*method)();
        });
    };
    const auto& editSchema = parsedSchema(editBatchSchemaText);
    const auto& observationSchema = parsedSchema(observationSchemaText);
    add(&NativeActions::apply_connection_status, statusTool, "Read service identity, connection scope and optional BGXiong dynamic template workflow (via Creator).", emptyObjectSchema(), true);
#ifdef MANDUO_CAPTIONS
    add(&NativeActions::apply_list_workspaces, "manduo_list_workspaces","List running Manduo editors for the local user. Select the intended workspaceId before directory import.",emptyObjectSchema(),true);
    add(&NativeActions::apply_begin_editing, "manduo_begin_editing","First call on accepting a visual edit, before reading media or planning. Omit workspaceId only for a single editor. Pass the returned workspaceId and importId to import_directory, or both with cancel:true to dismiss preparation. No project writes.",
        {{"type","object"},{"properties",{{"workspaceId",{{"type","string"},{"minLength",1}}},
         {"importId",{{"type","string"},{"minLength",1}}},{"cancel",{{"type","boolean"}}}}},{"additionalProperties",false}},false);
    add(&NativeActions::apply_import_status, "manduo_import_status","Recover a directory import by its original workspaceId and importId without creating a new project.",
        {{"type","object"},{"properties",{{"workspaceId",{{"type","string"}}},{"importId",{{"type","string"}}}}},
         {"required",Json::array({"workspaceId","importId"})},{"additionalProperties",false}},true);
    add(&NativeActions::apply_import_directory, "manduo_import_directory","Import a local media folder recursively as a new managed project version in the named open editor. On success this MCP session follows that project. Use returned run_start arguments, observe real source ranges, preview and commit each independent shot separately, then dump and finish.",
        {{"type","object"},{"properties",{{"workspaceId",{{"type","string"}}},{"importId",{{"type","string"},{"minLength",1},{"maxLength",128}}},{"directory",{{"type","string"},{"description","Absolute local directory"}}}}},
         {"required",Json::array({"workspaceId","directory"})},{"additionalProperties",false}},false);
#endif
    add(&NativeActions::apply_create_project, "manduo_create_project", "Create a project and attach this MCP session to it.",
        {{"type", "object"},
         {"properties", {{"path", {{"type", "string"}}},
                         {"projectId", {{"type", "string"}}},
                         {"name", {{"type", "string"}}},
                         {"fps", {{"type", "number"}}},
                         {"fpsNum", {{"type", "integer"}}},
                         {"fpsDen", {{"type", "integer"}}},
                         {"frameRate", {{"type", "object"}, {"properties", {{"num", {{"type", "integer"}}}, {"den", {{"type", "integer"}}}}}}},
                         {"width", {{"type", "integer"}}},
                         {"height", {{"type", "integer"}}}}},
         {"required", Json::array({"path", "projectId"})},
         {"additionalProperties", false}},
        false);


    add(&NativeActions::apply_undo, "manduo_undo", "Undo the last committed edit in this process.",
        {{"type", "object"},
         {"properties", {{"undoToken", {{"type", "string"}}}, {"requestId", {{"type", "string"}}}}},
         {"required", Json::array({"undoToken", "requestId"})},
         {"additionalProperties", false}},
        false);
    add(&NativeActions::apply_undo, "manduo_redo", "Redo the last undone edit in this process.",
        {{"type", "object"},
         {"properties", {{"undoToken", {{"type", "string"}}}, {"requestId", {{"type", "string"}}}}},
         {"required", Json::array({"undoToken", "requestId"})},
         {"additionalProperties", false}},
        false);
    add(&NativeActions::apply_sequence, "manduo_sequence","Manage project sequences. Select sequenceId explicitly. Writes need requestId and expectedRevision.",
        Json::parse(R"({"type":"object","properties":{"action":{"enum":["list","new","copy","rename","configure","delete","compound","insert","dissolve","remove","move"]},"sequenceId":{"type":"string"},"name":{"type":"string"},"childId":{"type":"string"},"refId":{"type":"string"},"width":{"type":"integer"},"height":{"type":"integer"},"fpsNum":{"type":"integer"},"fpsDen":{"type":"integer"},"begin":{"type":"integer"},"clipIds":{"type":"array","items":{"type":"string"}},"requestId":{"type":"string"},"expectedRevision":{"type":"integer"}},"required":["action"],"additionalProperties":false})"),false);
    add(&NativeActions::apply_motion_changes, "manduo_motion_changes", "Read the durable motion-card change log after a cursor. Entries cover place, move, trim, delete, restore and replace, including undo and redo.",
        {{"type","object"},{"properties",{{"afterCursor",{{"type","integer"},{"minimum",0}}},{"limit",{{"type","integer"},{"minimum",1},{"maximum",500}}},{"sequenceId",{{"type","string"}}}}},{"additionalProperties",false}},true);
    add(&NativeActions::apply_motion_changes_ack, "manduo_motion_changes_ack", "Acknowledge motion-card change entries up to cursor so acknowledged history can be bounded.",
        {{"type","object"},{"properties",{{"cursor",{{"type","integer"},{"minimum",0}}},{"consumer",{{"type","string"},{"minLength",1},{"maxLength",32}}}}},{"required",Json::array({"cursor"})},{"additionalProperties",false}},false);


    add(&NativeActions::apply_search, "manduo_search", "Search the project media index.",
        {{"type", "object"},
         {"properties", {{"text", {{"type", "string"}}}, {"scope", {{"type", "string"}}}, {"limit", {{"type", "integer"}}}, {"includeSnippets", {{"type", "boolean"}}}}},
         {"required", Json::array({"text"})},
         {"additionalProperties", false}},
        true);
    add(&NativeActions::apply_import_asset, "manduo_import_asset", "Register a media asset in the open project.",
        {{"type", "object"},
         {"properties",
          {{"assetVersionId", {{"type", "string"}}},
           {"alias", {{"type", "string"}}},
           {"mediaPath", {{"type", "string"}}},
           {"mood",{{"type","string"}}},{"characters",{{"type","string"}}},
           {"intent",{{"type","string"}}},{"prompt",{{"type","string"}}},
           {"sourceNodeId",{{"type","string"}}},{"isCurrent",{{"type","boolean"}}},
           {"keywords", {{"type", "string"}}}}},
         {"required", Json::array({"assetVersionId", "alias", "mediaPath"})},
         {"additionalProperties", true}},
        false);
    add(&NativeActions::apply_import_assets, "manduo_import_assets", "Batch register multiple media assets in parallel with a single SQLite transaction and per-item error isolation.",
        {{"type", "object"},
         {"properties",
          {{"items",
            {{"type", "array"},
             {"items",
              {{"type", "object"},
               {"properties",
                {{"assetVersionId", {{"type", "string"}}},
                 {"alias", {{"type", "string"}}},
                 {"mediaPath", {{"type", "string"}}},
                 {"keywords", {{"type", "string"}}},
                 {"intent", {{"type", "string"}}}}},
               {"required", Json::array({"assetVersionId", "alias", "mediaPath"})}}}}},
           {"maxConcurrency", {{"type", "integer"}, {"minimum", 1}, {"maximum", 8}}}}},
         {"required", Json::array({"items"})},
         {"additionalProperties", true}},
        false);
    add(&NativeActions::apply_import_canvas, "manduo_import_canvas", "Import a canvas snapshot. Partial pages cannot refresh the current set. Set bindProjectMedia=true when files are already frozen inside <project>/media/. Supports contextSchemaVersion=1.",
        {{"type", "object"},
         {"properties", {{"snapshot", {{"type", "object"}, {"description", "Canvas snapshot object (see resource manduo://contracts/roughcut/v1/canvas-snapshot.schema.json)."}}}, {"refreshCurrent", {{"type", "boolean"}}}, {"bindProjectMedia", {{"type", "boolean"}}}, {"contextSchemaVersion", {{"type", "integer"}, {"const", 1}}}}},
         {"required", Json::array({"snapshot"})},
         {"additionalProperties", true}},
        false);
    add(&NativeActions::apply_save_as, "manduo_save_as", "Copy the consistent project to a new directory without writing in place.",
        {{"type", "object"},
         {"properties", {{"path", {{"type", "string"}}}}},
         {"required", Json::array({"path"})},
         {"additionalProperties", false}},
        false);
    add(&NativeActions::apply_capabilities, "manduo_capabilities", "List compile-time and runtime capabilities and the optional BGXiong motion template workflow.", emptyObjectSchema(), true);
#ifdef MANDUO_MOTION_CARDS
    add(&NativeActions::apply_speech, "manduo_music","Local music generation. In a run omit params.selection for automatic installed local music. Read rules, discover models, describe and preflight, then generate with a stable requestKey. Bound ACE-Step generation defaults to local planning, preferring installed 0.6B. Omit plannerModel. A missing describe default alone is not a blocker. Check preflight readiness and plannerModel. Never install automatically. For a bound run use sequenceId, runId, cueId, attemptId. Read status, inspect, review each WAV, mix, select, preview and commit in this session before run_finish.",
        manduo::application::musicSchema(),false);
    add(&NativeActions::apply_speech, "manduo_speech","BGXiong TTS. In a run omit selectionRef and speechModelId to select a compatible installed local model. Design the voice in input.voiceDesign.controlPrompt, mode=voice_design. No automatic download or paid fallback. Read rules, discover models and voices, preflight and quote before submitting an artifact. Use taskId and sha256 to audition. In a run use cueId and attemptId, review, mix and select before preview. Commit with the same session and previewRef before run_finish.",
        manduo::application::speechSchema(),false);
    add(&NativeActions::apply_motion_project, "manduo_motion_project",
        "Inspect capabilities or local.media/local.references in the open project. "
        "For a discovered motion.* action pass its Creator input as params, plus the current "
        "Manduo projectId, sequenceId and expectedRevision outside params. motion.project.open "
        "binds the current sequence. motion.storage.reconcile derives references locally. "
        "Select existing Manduo assetIds for motion.packaging.media.index. For motion.packaging.preview "
        "supply motionProjectId/sourceId/packagingPlanId/planRevision/draftRevision. Target comes from "
        "the open sequence. Only after confirmation, call local.place with the same params and confirmedBundleId. "
        "When automaticAvailable and explicitly asked for automatic motion, local.autoPlan selects cards from "
        "the current sequence (params: requestId, assetIds of selected local videos, optional userBrief). "
        "For requested order use params.templateSequence (ordered templateId list from motion.packaging.capabilities). "
        "Set visionEnabled=true for visual shot evidence. Never supply shot IDs or handcrafted selections. "
        "Use local.autoPlace only when automatic placement is authorized. It plans, previews and commits once. "
        "A failed render never places cards. Only after explicit approval of status=failed, retryScope=render "
        "and jobId, preview the same previewParams once with previewFailureStatus=true and retryFailedJobId=jobId. "
        "Poll the original previewParams and confirm before local.place. Never resubmit planning or replay a delivery.",
        {{"type","object"},{"properties",{
            {"action",{{"type","string"},{"minLength",1}}},
            {"projectId",{{"type","string"}}},{"sequenceId",{{"type","string"}}},
            {"expectedRevision",{{"type","integer"},{"minimum",0}}},{"params",{{"type","object"}}}}},
         {"required",Json::array({"action"})},{"additionalProperties",false}},false);
    add(&NativeActions::apply_import_motion_card, "manduo_import_motion_card",
        "Optional BGXiong motion template. In the connected Creator service, discover motion.library.list, "
        "edit a scene, render a silent transparent PNG sequence at matching dimensions and frame rate, "
        "then export a local bundle. Import registers project media only. Preview the returned batch with "
        "manduo_preview_edit, then commit it. startFrame is relative to this sequence, defaults to the "
        "scene start relative to its timeline origin. replaceClipId updates only a matching card on the same interval.",
        {{"type", "object"},
         {"properties", {{"projectId", {{"type","string"},{"minLength",1}}},
                         {"sequenceId", {{"type","string"},{"minLength",1}}},
                         {"expectedRevision", {{"type","integer"},{"minimum",0}}},
                         {"bundleDir", {{"type","string"},{"minLength",1},{"description","Absolute local directory containing bundle.json."}}},
                         {"sceneId", {{"type","string"},{"minLength",1},{"maxLength",64}}},
                         {"startFrame", {{"type","integer"},{"minimum",0},{"maximum",2147483647}}},
                         {"replaceClipId", {{"type","string"},{"minLength",1}}}}},
         {"required",Json::array({"projectId","sequenceId","expectedRevision","bundleDir","sceneId"})},
         {"additionalProperties",false}}, false);
#endif
#ifdef MANDUO_HAS_MEDIA
    add(&NativeActions::apply_detect_cuts, "manduo_detect_cuts", "Detect hard cuts on an imported asset and persist candidates. Does not write the timeline.",
        {{"type", "object"},
         {"properties", {{"assetVersionId", {{"type", "string"}}}, {"threshold", {{"type", "number"}}}}},
         {"required", Json::array({"assetVersionId"})},
         {"additionalProperties", false}},
        false);
    add(&NativeActions::apply_apply_cuts, "manduo_apply_cuts", "Preview or commit persisted cut candidates as splitClip operations.",
        {{"type", "object"},
         {"properties",
          {{"analysisId", {{"type", "string"}}},
           {"mode", {{"type", "string"}}},
           {"sequenceId", {{"type", "string"}}},
           {"requestId", {{"type", "string"}}},
           {"targetClipId", {{"type", "string"}}},
           {"targetTrackId", {{"type", "string"}}},
           {"expectedRevision", {{"type", "integer"}}},
           {"previewDigest", {{"type", "string"}}},
           {"candidateIds", {{"type", "array"}, {"items", {{"type", "string"}}}}}}},
         {"required", Json::array({"analysisId", "mode"})},
         {"additionalProperties", false}},
        false);
    add(&NativeActions::apply_list_analysis, "manduo_list_analysis", "List persisted analysis rows, optionally filtered by asset and kind.",
        {{"type", "object"},
         {"properties", {{"assetVersionId", {{"type", "string"}}}, {"kind", {{"type", "string"}}}}},
         {"additionalProperties", false}},
        true);
    add(&NativeActions::apply_shot_analysis_start, "manduo_shot_analysis_start", "Start ordered multi-source shot boundary, representative frame, and audio/rhythm analysis.",
        {{"type", "object"},
         {"properties",
          {{"requestId", {{"type", "string"}}},
           {"async", {{"type","boolean"},{"default",false}}},
           {"items",
            {{"type", "array"},
             {"items",
              {{"type", "object"},
               {"properties",
                {{"itemId", {{"type", "string"}}},
                 {"assetVersionId", {{"type", "string"}}},
                 {"sourceInFrame", {{"type", "integer"}}},
                 {"sourceOutFrame", {{"type", "integer"}}},
                 {"threshold", {{"type", "number"}}},
                 {"audioTrack", {{"type", "integer"}}},
                 {"includeAudio", {{"type", "boolean"}}},
                 {"includeEvents", {{"type", "boolean"}}}}},
               {"required", Json::array({"assetVersionId"})}}}}}}},
         {"required", Json::array({"items"})},
         {"additionalProperties", false}},
        false);
    add(&NativeActions::apply_shot_analysis_read, "manduo_shot_analysis_read", "Read summary or paginated shots, events, audio, or missing items from a shot analysis manifest.",
        {{"type", "object"},
         {"properties",
          {{"analysisRef", {{"type", "string"}}},
           {"revision", {{"type", "integer"}, {"minimum", 0}}},
           {"view", {{"type", "string"}}},
           {"cursor", {{"type", "string"}}},
           {"limit", {{"type", "integer"}, {"minimum", 1}}}}},
         {"required", Json::array({"analysisRef"})},
         {"additionalProperties", false}},
        true);
    add(&NativeActions::apply_shot_analysis_revise, "manduo_shot_analysis_revise", "Revise a shot analysis manifest (split_shot, merge_shots, lock_frame, set_label) with optimistic baseRevision.",
        {{"type", "object"},
         {"properties",
          {{"analysisRef", {{"type", "string"}}},
           {"baseRevision", {{"type", "integer"}, {"minimum", 1}}},
           {"requestId", {{"type", "string"}}},
           {"actions", {{"type", "array"}}}}},
         {"required", Json::array({"analysisRef", "baseRevision", "actions"})},
         {"additionalProperties", false}},
        false);
    add(&NativeActions::apply_shot_frames_export, "manduo_shot_frames_export", "Export lossless PNG or JPEG frames with orientation correction, exact PTS, and scoped artifactRef.",
        {{"type", "object"},
         {"properties",
          {{"analysisRef", {{"type", "string"}}},
           {"revision", {{"type", "integer"}, {"minimum", 0}}},
           {"shotIds", {{"type", "array"}, {"items", {{"type", "string"}}}}},
           {"itemId", {{"type", "string"}}},
           {"roles", {{"type", "array"}, {"items", {{"type", "string"}}}}},
           {"explicitFrames", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
           {"explicitTimesMs", {{"type", "array"}, {"items", {{"type", "number"}}}}},
           {"format", {{"type", "string"}}},
           {"maxWidth", {{"type", "integer"}, {"minimum", 64}}}}},
         {"required", Json::array({"analysisRef"})},
         {"additionalProperties", false}},
        false);
#endif
    add(&NativeActions::apply_run_start, "manduo_run_start", "Start a rough-cut run and bind this session to it.",
        {{"type", "object"},
         {"properties",
          {{"workspaceId", {{"type","string"},{"minLength",1}}},
           {"importId", {{"type","string"},{"minLength",1}}},
           {"sequenceId", {{"type", "string"}}},
           {"skillId", {{"type", "string"}}},
           {"skillVersion", {{"type", "string"}}},
           {"skillDigest", {{"type", "string"}}},
           {"hostTaskId", {{"type", "string"}}}}},
         {"required", Json::array({"sequenceId", "skillId", "skillVersion", "skillDigest"})},
         {"additionalProperties", false}},
        false);
    add(&NativeActions::apply_run_status, "manduo_run_status", "Read run status. Pass bind true to attach this session to an existing run.",
        {{"type", "object"},
         {"properties",
          {{"runId", {{"type", "string"}}}, {"audioOffset",{{"type","integer"},{"minimum",0}}},{"audioLimit",{{"type","integer"},{"minimum",1},{"maximum",50}}},{"changeOffset",{{"type","integer"},{"minimum",0}}},{"changeLimit",{{"type","integer"},{"minimum",1},{"maximum",256}}},{"afterEventSeq", {{"type", "integer"}}}, {"bind", {{"type", "boolean"}}}}},
         {"required", Json::array({"runId"})},
         {"additionalProperties", false}},
        true);
    add(&NativeActions::apply_run_observe, "manduo_run_observe", "Record a non-writing observation. Does not increase the edit revision.",
        {{"type", "object"},
         {"properties", {{"runId", {{"type", "string"}}}, {"observation", observationSchema}}},
         {"required", Json::array({"runId", "observation"})},
         {"additionalProperties", false}},
        false);
    add(&NativeActions::apply_run_stop, "manduo_run_stop", "Stop a rough-cut run and keep committed edits.",
        {{"type", "object"},
         {"properties", {{"runId", {{"type", "string"}}}}},
         {"required", Json::array({"runId"})},
         {"additionalProperties", false}},
        false);
    add(&NativeActions::apply_run_finish, "manduo_run_finish", "Finish a rough-cut run as completed or failed.",
        {{"type", "object"},
         {"properties", {{"runId", {{"type", "string"}}}, {"failed", {{"type", "boolean"}}}, {"error", {{"type", "string"}}}}},
         {"required", Json::array({"runId"})},
         {"additionalProperties", false}},
        false);
    add(&NativeActions::apply_attach_sfx, "manduo_attach_sfx",
        "Preview or commit one authorized sound at cueFrame. Use previewRef with identical parameters. Source times are milliseconds or a 48 kHz anchor sample.",
        Json::parse(R"schema({
  "type": "object",
  "properties": {
"mode": {
  "type": "string",
  "enum": [
    "preview",
    "commit"
  ]
},
"projectRef": {
  "type": "string"
},
"projectId": {
  "type": "string"
},
"sequenceId": {
  "type": "string"
},
"runId": {
  "type": "string"
},
"requestId": {
  "type": "string"
},
"assetRef": {
  "type": "string"
},
"trackId": {
  "type": "string"
},
"replaceClipId": {
  "type": "string"
},
"previewRef": {
  "type": "string"
},
"expectedRevision": {
  "type": "integer"
},
"cueFrame": {
  "type": "integer"
},
"sourceAnchorMs": {
  "type": "integer"
},
"alignImpact": {
  "type": "boolean",
  "description": "Center nearby strong peaks of one heard impact with sample precision. Requires a source anchor."
},
"sourceAnchorSample": {
  "type": "integer"
},
"sourceInMs": {
  "type": "integer"
},
"sourceOutMs": {
  "type": "integer"
},
"fadeInFrames": {
  "type": "integer"
},
"fadeOutFrames": {
  "type": "integer"
},
"lockSourceIn": {
  "type": "boolean"
},
"lockSourceOut": {
  "type": "boolean"
},
"gainDb": {
  "type": "number"
}
  },
  "required": [
"mode",
"projectRef",
"projectId",
"sequenceId",
"expectedRevision",
"requestId",
"assetRef",
"cueFrame"
  ],
  "additionalProperties": false
})schema"),false);
#ifdef MANDUO_HAS_MEDIA
    add(&NativeActions::apply_attach_music, "manduo_attach_music",
        "Place an audio file on the music track (auto-probes duration; omit runId for standalone BGM + optional dialogue ducking).",
        {{"type", "object"},
         {"properties",
          {{"skillId", {{"type","string"}}},
           {"runId", {{"type", "string"}}},
           {"sequenceId", {{"type", "string"}}},
           {"requestId", {{"type", "string"}}},
           {"expectedRevision", {{"type", "integer"}}},
           {"mediaPath", {{"type", "string"}}},
           {"assetVersionId", {{"type", "string"}}},
           {"trackId", {{"type", "string"}}},
           {"durationSec", {{"type", "number"}}},
           {"durationFrames", {{"type", "integer"}}},
           {"replaceClipId", {{"type", "string"}}},
           {"replaceExisting", {{"type", "boolean"}}},
           {"gainDb", {{"type", "number"}}},
           {"fadeInSec", {{"type", "number"}}},
           {"fadeOutSec", {{"type", "number"}}},
           {"fadeInFrames", {{"type", "integer"}}},
           {"fadeOutFrames", {{"type", "integer"}}},
           {"duckDialogueTrackId", {{"type", "string"}}},
           {"duckGainDb", {{"type", "number"}}},
           {"duckFadeFrames", {{"type", "integer"}}},
           {"paid", {{"type", "boolean"}}},
           {"budgetCents", {{"type", "integer"}}},
           {"quoteCents", {{"type", "integer"}}}}},
         {"required", Json::array({"sequenceId", "requestId", "expectedRevision", "mediaPath"})},
         {"additionalProperties", false}},
        false);

#endif
    add(&NativeActions::apply_list_assets, "manduo_list_assets", "List project assets with stable pagination, filter-bound cursor and offline detection.",
        {{"type", "object"},
         {"properties",
          {{"scope", {{"type", "string"}, {"enum", Json::array({"all", "current", "history"})}}},
           {"query", {{"type", "string"}}},
           {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 200}}},
           {"cursor", {{"type", "string"}}}}}},
        true);
    add(&NativeActions::apply_asset_detail, "manduo_asset_detail", "Read full layered metadata (intentContext, generationRecord, draft, editor notes, provenance), online status and audio stream table for an asset. Pass sequenceId in a multi-sequence project.",
        {{"type", "object"},
         {"properties", {{"assetVersionId", {{"type", "string"}}}, {"includeAnalysis", {{"type", "boolean"}}}, {"sequenceId", {{"type", "string"}}}}},
         {"required", Json::array({"assetVersionId"})},
         {"additionalProperties", false}},
        true);
    add(&NativeActions::apply_get_episode_context, "manduo_get_episode_context", "Read paginated episode context (summary, script, scenes, characters, slots) or list all contexts (contextId='-', section='list').",
        {{"type", "object"},
         {"properties", {
             {"contextId", {{"type", "string"}}},
             {"section", {{"type", "string"}, {"enum", Json::array({"list", "summary", "script", "scenes", "characters", "slots"})}}},
             {"cursor", {{"type", "string"}}},
             {"limit", {{"type", "integer"}, {"minimum", 1}}}
         }},
         {"required", Json::array({"contextId", "section"})},
         {"additionalProperties", false}},
        true);
    add(&NativeActions::apply_set_asset_intent, "manduo_set_asset_intent", "Update editor notes for an asset version with optimistic revision check. Does not overwrite imported intent or observation evidence.",
        {{"type", "object"},
         {"properties", {
             {"assetVersionId", {{"type", "string"}}},
             {"expectedRevision", {{"type", "integer"}, {"minimum", 0}}},
             {"editorNotes", {{"type", "string"}}},{"author",{{"type","string"}}}
         }},
         {"required", Json::array({"assetVersionId", "expectedRevision", "editorNotes"})},
         {"additionalProperties", false}},
        false);
    add(&NativeActions::apply_list_folder, "manduo_list_folder", "List importable media files in a local folder with pagination and extension filtering.",
        {{"type", "object"},
         {"properties",
          {{"folderPath", {{"type", "string"}}},
           {"recursive", {{"type", "boolean"}}},
           {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 1000}}},
           {"offset", {{"type", "integer"}, {"minimum", 0}}},
           {"mediaOnly", {{"type", "boolean"}}},
           {"extensions", {{"type", "array"}, {"items", {{"type", "string"}}}}}}},
         {"required", Json::array({"folderPath"})}},
        true);
#ifdef MANDUO_HAS_MEDIA
    add(&NativeActions::apply_triage_folder, "manduo_triage_folder", "Zero-hash header-only folder triage: classifies raw clips, delivered edits, long recordings, duplicates, sidecars, clock drift, and computes a targetDurationSec sampling budget.",
        {{"type", "object"},
         {"properties",
          {{"folderPath", {{"type", "string"}}},
           {"recursive", {{"type", "boolean"}}},
           {"targetDurationSec", {{"type", "number"}, {"minimum", 5}}},
           {"includeDelivered", {{"type", "boolean"}}},
           {"longClipThresholdSec", {{"type", "number"}, {"minimum", 30}}},
           {"longClipThresholdGB", {{"type", "number"}, {"minimum", 0.1}}},
           {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 2000}}},
           {"offset", {{"type", "integer"}, {"minimum", 0}}},
           {"maxProbeCount", {{"type", "integer"}, {"minimum", 1}, {"maximum", 2000}}},
           {"skillId", {{"type", "string"}}}}},
         {"required", Json::array({"folderPath"})}},
        true);
#endif
    add(&NativeActions::apply_list_skills, "manduo_list_skills", "List installed editing-skill/v1 packs plus the neutral freeform default.", emptyObjectSchema(), true);
    add(&NativeActions::apply_get_skill, "manduo_get_skill", "Load an editing-skill/v1 pack (SKILL.md + profile.json + optional durationPreset). Omit skillId for neutral freeform defaults.",
        {{"type", "object"},
         {"properties", {{"skillId", {{"type", "string"}}}, {"targetDurationSec", {{"type", "number"}}}}}},
        true);
#ifdef MANDUO_HAS_MEDIA
    add(&NativeActions::apply_suggest_reframe, "manduo_suggest_reframe", "Estimate a lightweight 16:9 to 9:16 horizontal safe-crop center offset (0..1) without heavy ML dependencies.",
        {{"type", "object"},
         {"properties", {{"assetVersionId", {{"type", "string"}}}, {"path", {{"type", "string"}}}, {"frame", {{"type", "integer"}, {"minimum", 0}}}}}},
        true);
#endif
    add(&NativeActions::apply_open_in_editor, "manduo_open_in_editor", "Open a project in a running Manduo desktop window or launch manduo-app.exe if closed.",
        {{"type", "object"},
         {"properties", {{"projectPath", {{"type", "string"}}}, {"sequenceId", {{"type", "string"}}}, {"launchIfClosed", {{"type", "boolean"}}}}}},
        false);
    add(&NativeActions::apply_inspect_cut, "manduo_inspect_cut", "Inspect a clip or timeline frame for adjacent clips, trim handles, linked tracks and lock state.",
        {{"type", "object"},
         {"properties", {{"sequenceId", {{"type", "string"}}}, {"clipId", {{"type", "string"}}}, {"frame", {{"type", "integer"}}}}}},
        true);
    add(&NativeActions::apply_job_status, "manduo_job_status", "Read status and result of a recorded media/export/analysis job.",
        {{"type", "object"},
         {"properties", {{"jobId", {{"type", "string"}}}}},
         {"required", Json::array({"jobId"})}},
        true);
    add(&NativeActions::apply_job_list, "manduo_job_list", "List recorded jobs in the open project.",
        {{"type", "object"},
         {"properties", {{"kind", {{"type", "string"}}}, {"limit", {{"type", "integer"}}}}}},
        true);
    Json patchCue = Json::object();
    for (const auto& op : editSchema.at("properties").at("operations").at("items").at("oneOf")) {
        const auto& fields=op.at("properties");
        if (fields.at("op").value("const","")=="setCaptions")
            patchCue=fields.at("cues").at("items");
    }
    patchCue.erase("required");
    patchCue["properties"]["action"]={{"enum",Json::array({"update","delete","insert"})}};
    patchCue["properties"]["index"]={{"type","integer"},{"minimum",0}};
    add(&NativeActions::apply_patch_captions, "manduo_patch_captions", "Atomic cue edits at expectedRevision. Update (default) or delete by stable id or zero-based index. Insert requires begin/end in project frames [begin,end) and text; omit id to generate it. Only supplied fields change. Example patches: [{\"id\":\"cue-1\",\"begin\":20,\"end\":30,\"color\":\"#FFEEDD\"}].",
        {{"type", "object"},
         {"properties",
          {{"skillId", {{"type","string"}}},
           {"sequenceId", {{"type", "string"}}},
           {"expectedRevision", {{"type", "integer"}}},
           {"requestId", {{"type", "string"}}},
           {"patches", {{"type", "array"}, {"minItems",1}, {"items", patchCue}}}}},
         {"required", Json::array({"expectedRevision", "requestId", "patches"})}},
        false);
    add(&NativeActions::apply_plan_decisions, "manduo_plan_decisions", "Translate decisions.schema.json into a real nested-SourceTime EditBatch using exact rational math (no 30s cutoff) with decisionId->clipId bindings and an instance-scoped planRef. Preview and commit link source audio by default. Set pictureOnly=true per decision for a separate mix.",
        {{"type", "object"},
         {"properties",
          {{"decisionsDoc", {{"type", "object"}}},
           {"sequenceId", {{"type", "string"}}},
           {"trackId", {{"type", "string"}}},
           {"requestId", {{"type", "string"}}},
           {"expectedRevision", {{"type", "integer"}}},
           {"strict", {{"type", "boolean"}}},
           {"forbiddenRanges", {{"type", "array"}}}}},
         {"required", Json::array({"decisionsDoc", "requestId"})}},
        true);
    add(&NativeActions::apply_receipt_detail, "manduo_receipt_detail", "Read a paginated array section or section=full from a receiptRef in the same project, revision and session.",
        {{"type", "object"},
         {"properties",
          {{"receiptRef", {{"type", "string"}}},
           {"section", {{"type", "string"}}},
           {"offset", {{"type", "integer"}, {"minimum", 0}}},
           {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 200}}}}},
         {"required", Json::array({"receiptRef", "section"})},
         {"additionalProperties", false}},
        true);
    add(&NativeActions::apply_job_cancel, "manduo_job_cancel", "Cancel a pending or running job by jobId.",
        {{"type", "object"},
         {"properties", {{"jobId", {{"type", "string"}}}}},
         {"required", Json::array({"jobId"})}},
        false);
#ifdef MANDUO_HAS_MEDIA
    add(&NativeActions::apply_export_job, "manduo_export_job", "Freeze current sequence revision and source hashes, render to isolated temp file, verify, atomically promote, and re-verify final deliverable.",
        {{"type", "object"},
         {"properties",
          {{"sequenceId", {{"type", "string"}}},
           {"outputPath", {{"type", "string"}}},
           {"rangeStart", {{"type", "integer"}, {"minimum", 0}}},
           {"rangeEnd", {{"type", "integer"}, {"minimum", 0}}},
           {"width",{{"type","integer"},{"minimum",16},{"maximum",8192},{"multipleOf",2}}},
           {"height",{{"type","integer"},{"minimum",16},{"maximum",8192},{"multipleOf",2}}},
           {"fps",{{"type","integer"},{"minimum",1},{"description","Output frame rate numerator (omitted follows sequence)"}}},
           {"fpsDen",{{"type","integer"},{"minimum",1},{"maximum",100000}}},
           {"codec",{{"type","string"},{"enum",Json::array({"h264","hevc","prores"})},{"description","h264 or hevc MP4 with AAC, prores 422 MOV with PCM and no kbps"}}},
           {"sampleRate", {{"type", "integer"}}},
           {"channels", {{"type", "integer"}}},
           {"kbps", {{"type", "integer"}}},
           {"captions", {{"type", "boolean"}}},
           {"overwrite", {{"type", "boolean"}}},
           {"hwAccel", {{"type", "string"}, {"enum", Json::array({"off", "auto", "nvenc", "qsv"})}}},
           {"async", {{"type", "boolean"}}},
           {"jobId", {{"type", "string"}}}}},
         {"required", Json::array({"outputPath"})}},
        false);
    add(&NativeActions::apply_verify_delivery, "manduo_verify_delivery", "Independently re-open and decode a delivered MP4 or MOV file (streams, geometry, fps, duration, first/mid/last frames, audio levels, sha256, and dependency manifest).",
        {{"type", "object"},
         {"properties",
          {{"filePath", {{"type", "string"}}},
           {"sequenceId", {{"type", "string"}}},
           {"expectedWidth", {{"type", "integer"}}},
           {"expectedHeight", {{"type", "integer"}}},
           {"expectedFrames", {{"type", "integer"}}},
           {"expectedFps",{{"type","integer"},{"minimum",1}}},
           {"expectedFpsDen",{{"type","integer"},{"minimum",1}}},
           {"expectedChannels",{{"type","integer"}}},
           {"videoCodec",{{"type","string"}}},{"audioCodec",{{"type","string"}}},
           {"expectAudio", {{"type", "boolean"}}},
           {"expectedSampleRate", {{"type", "integer"}}}}},
         {"required", Json::array({"filePath"})}},
        true);
    add(&NativeActions::apply_quality_check, "manduo_quality_check", "Run separated timeline structural scan (gaps, missing media, caption risks) and media signal scan (black/freeze frames, clipping, silence, channel bias).",
        {{"type", "object"},
         {"properties",
          {{"sequenceId", {{"type", "string"}}},
           {"rangeStart", {{"type", "integer"}, {"minimum", 0}}},
           {"rangeEnd", {{"type", "integer"}, {"minimum", 0}}},
           {"renderedMediaPath", {{"type", "string"}}},
           {"sampleStepFrames", {{"type", "integer"}}},
           {"intentionalIds", {{"type", "array"}, {"items", {{"type", "string"}}}}},
           {"intentionalStills", {{"type", "array"}, {"items", {{"type", "object"}}}}}}}},
        true);
    add(&NativeActions::apply_read_source_frames, "manduo_read_source_frames", "Extract JPEG/PNG source frames, batch items, or zero-import labeled contact board (view='board' + paths + optional returnInline=true).",
        {{"type", "object"},
         {"properties",
          {{"samplingStrategy", {{"enum",Json::array({"stratified_chronological","sequential","uniform","timeline_spread","speech_anchor","motion_sharpness","audio_peak"})}}},
           {"assetVersionId", {{"type", "string"}}},
           {"frames", {{"type", "array"}, {"items", {{"type", "integer"}, {"minimum", 0}}}}},
           {"paths", {{"type", "array"}, {"items", {{"type", "string"}}}}},
           {"view", {{"type", "string"}, {"enum", Json::array({"frames", "board"})}}},
           {"format", {{"type", "string"}, {"enum", Json::array({"jpeg", "png"})}}},
           {"samplesPerClip", {{"type", "integer"}, {"minimum", 1}, {"maximum", 6}}},
           {"maxTiles", {{"type", "integer"}, {"minimum", 1}, {"maximum", 32}}},
           {"labelTiles", {{"type", "boolean"}}},
           {"previewLut", {{"type", "string"}}},
           {"returnInline", {{"type", "boolean"}}},
           {"skillId", {{"type", "string"}}},
           {"maxDimension", {{"type", "integer"}}},
           {"contactSheet", {{"type", "boolean"}}},
           {"items",
            {{"type", "array"},
             {"items",
              {{"type", "object"},
               {"properties",
                {{"assetVersionId", {{"type", "string"}}},
                 {"frames", {{"type", "array"}, {"items", {{"type", "integer"}, {"minimum", 0}}}}},
                 {"maxDimension", {{"type", "integer"}}},
                 {"contactSheet", {{"type", "boolean"}}}}},
               {"required", Json::array({"assetVersionId", "frames"})}}}}}}}},
        true);
    add(&NativeActions::apply_read_source_audio, "manduo_read_source_audio", "Extract a playable WAV clip from a specific source audio stream without changing track selection.",
        {{"type", "object"},
         {"properties",
          {{"assetVersionId", {{"type", "string"}}},
           {"startSec", {{"type", "number"}}},
           {"durationSec", {{"type", "number"}}},
           {"audioStreamIndex", {{"type", "integer"},{"description","Absolute streamIndex from asset detail"}}},
           {"channel",{{"enum",Json::array({"stereo","left","right"})}}}}},
         {"required", Json::array({"assetVersionId"})}},
        true);
    add(&NativeActions::apply_analyze_source_audio, "manduo_analyze_source_audio", "Analyze source audio waveform, peaks, RMS, silence, speech activity, noise floor, optional BPM beats (includeBeats=true), and long-clip top windows (topWindows).",
        {{"type", "object"},
         {"properties",
          {{"assetVersionId", {{"type", "string"}}},
           {"filePath", {{"type", "string"}}},
           {"startSec", {{"type", "number"}}},
           {"durationSec", {{"type", "number"}}},
           {"buckets", {{"type", "integer"}}},
           {"includeBeats", {{"type", "boolean"}}},
           {"scanMode", {{"enum", Json::array({"auto","full","strided"})}}},
           {"topWindows", {{"type", "integer"}, {"minimum", 0}, {"maximum", 20}}},
           {"windowSec", {{"type", "number"}, {"minimum", 5}, {"maximum", 120}}},
           {"audioStreamIndex", {{"type", "integer"},{"description","Absolute streamIndex from asset detail"}}},
           {"channel",{{"enum",Json::array({"stereo","left","right"})}}}}}},
        true);
    add(&NativeActions::apply_review_program_frames, "manduo_review_program_frames", "Render composite program JPEG/PNG frames (and optional contact sheet) keyed by sequence revision.",
        {{"type", "object"},
         {"properties",
          {{"sequenceId", {{"type", "string"}}},
           {"frames", {{"type", "array"}, {"minItems", 1}, {"items", {{"type", "integer"}, {"minimum", 0}}}}},
           {"maxDimension", {{"type", "integer"}}},
           {"format", {{"type", "string"}, {"enum", Json::array({"jpeg", "png"})}}},
           {"labelTiles", {{"type", "boolean"}}},
           {"previewLut", {{"type", "string"}}},
           {"returnInline", {{"type", "boolean"}}},
           {"contactSheet", {{"type", "boolean"}}}}},
         {"required", Json::array({"frames"})}},
        true);
    add(&NativeActions::apply_review_program_range, "manduo_review_program_range", "Render a mixed audio/video program review clip for a timeline frame range. Returns both outputPath and artifacts[0].path.",
        {{"type", "object"},
         {"properties",
          {{"sequenceId", {{"type", "string"}}},
           {"beginFrame", {{"type", "integer"}, {"minimum", 0}}},
           {"endFrame", {{"type", "integer"}, {"minimum", 1}}}}},
         {"required", Json::array({"beginFrame", "endFrame"})}},
        true);
    add(&NativeActions::apply_asr_models, "manduo_asr_models", "List BGXiong local ASR models, isDefault and canPrepare without loading a model.",
        emptyObjectSchema(), true);
    add(&NativeActions::apply_transcribe_source, "manduo_transcribe_source", "Any2Text ASR. Read-only when asrCommand and asrArgs are absent and either scope is a string or saveToAnalysis is false. Supply assetVersionId for source analysis, optionally with zero-based audioStreamIndex, channel and seconds. A timeline draft needs scope, clipId and expectedRevision. Range requires project frames [beginFrame,endFrame). Default save still writes analysis. Retry with retryClipIds from failures. Review returned cues and merge with existing captions via setCaptions before committing.",
        {{"type", "object"},
         {"properties",
          {{"assetVersionId", {{"type", "string"}}},
           {"scope", {{"enum",Json::array({"clip","range","track"})}}},
           {"clipId", {{"type","string"}}},
           {"sequenceId", {{"type","string"}}},
           {"expectedRevision", {{"type","integer"}}},
           {"beginFrame", {{"type","integer"},{"minimum",0}}},
           {"endFrame", {{"type","integer"},{"minimum",1}}},
           {"retryClipIds", {{"type","array"},{"items",{{"type","string"}}},{"minItems",1}}},
           {"channel", {{"enum",Json::array({"stereo","left","right"})}}},
           {"audioStreamIndex", {{"type", "integer"}, {"minimum", 0}}},
           {"startSec", {{"type", "number"}, {"minimum", 0}}},
           {"durationSec", {{"type", "number"}, {"minimum", 0}}},
           {"windows", {{"type", "array"}, {"items", {{"type", "object"}, {"properties", {{"startSec", {{"type", "number"}, {"minimum", 0}}}, {"durationSec", {{"type", "number"}, {"minimum", 0.1}}}}}, {"required", Json::array({"startSec", "durationSec"})}}}}},
           {"language", {{"type", "string"}}},
           {"modelId", {{"type", "string"}, {"minLength", 1}, {"description", "Omit for the BGXiong default. An explicit ID from manduo_asr_models must match exactly."}}},
           {"asrCommand", {{"type", "string"}}},
           {"asrArgs", {{"type", "array"}, {"items", {{"type", "string"}}}}},
           {"saveToAnalysis", {{"type", "boolean"}}}}},
         {"oneOf",Json::array({{{"required",Json::array({"assetVersionId"})}},
                               {{"required",Json::array({"clipId","scope","expectedRevision"})}}})},
         {"additionalProperties", false}},
        false);
    add(&NativeActions::apply_revise_transcript, "manduo_revise_transcript", "T10: Apply manual text/speaker revision to a persisted speech_transcript analysis record while preserving originalText.",
        {{"type", "object"},
         {"properties",
          {{"analysisId", {{"type", "string"}}},
           {"segmentIndex", {{"type", "integer"}, {"minimum", 0}}},
           {"revisedText", {{"type", "string"}}},
           {"speaker", {{"type", "string"}}},
           {"note", {{"type", "string"}}}}},
         {"required", Json::array({"analysisId", "segmentIndex"})}},
        false);
    add(&NativeActions::apply_index_events, "manduo_index_events", "T11: Index continuous-shot visual events (motion peaks, blur, similarity groups) with cache reuse and optional annotation merge.",
        {{"type", "object"},
         {"properties",
          {{"assetVersionId", {{"type", "string"}}},
           {"startSec", {{"type", "number"}, {"minimum", 0}}},
           {"endSec", {{"type", "number"}, {"minimum", 0}}},
           {"sampleFps", {{"type", "number"}}},
           {"motionThreshold", {{"type", "number"}}},
           {"analyzerVersion", {{"type", "string"}}},
           {"forceRecompute", {{"type", "boolean"}}},
           {"annotations", {{"type", "array"}}}}},
         {"required", Json::array({"assetVersionId"})}},
        false);
    add(&NativeActions::apply_search_events, "manduo_search_events", "T11: Search indexed events across assets by query, kind, similarityGroup, and minConfidence.",
        {{"type", "object"},
         {"properties",
          {{"query", {{"type", "string"}}},
           {"assetVersionId", {{"type", "string"}}},
           {"kind", {{"type", "string"}}},
           {"similarityGroup", {{"type", "string"}}},
           {"minConfidence", {{"type", "number"}}},
           {"limit", {{"type", "integer"}, {"minimum", 1}}}}}},
        true);
    add(&NativeActions::apply_precision_edit, "manduo_precision_edit", "T13: Atomic roll, slip, slide, ripple, or L/J-cut precision edit with track lock, headroom, and link-group enforcement.",
        {{"type", "object"},
         {"properties",
          {{"sequenceId", {{"type", "string"}}},
           {"clipId", {{"type", "string"}}},
           {"mode", {{"type", "string"}}},
           {"deltaFrames", {{"type", "integer"}}},
           {"edge", {{"type", "string"},{"enum",{"start","end"}}}},
           {"tracks", {{"type","array"},{"items",{{"type","string"}}}}},
           {"previewOnly", {{"type", "boolean"}}},
           {"expectedRevision", {{"type", "integer"}}},
           {"requestId", {{"type", "string"}}}}},
         {"required", Json::array({"clipId", "mode", "deltaFrames"})}},
        false);
    add(&NativeActions::apply_process_clip, "manduo_process_clip", "T14/T16: Headless derived clip processing (speed, reverse, freeze, denoise, normalize) with original-asset derivation trace.",
        {{"type", "object"},
         {"properties",
          {{"sequenceId", {{"type", "string"}}},
           {"clipId", {{"type", "string"}}},
           {"action", {{"type", "string"}}},
           {"parameter", {{"type", "number"}}},
           {"preservePitch", {{"type", "boolean"}}},
           {"expectedRevision", {{"type", "integer"}}},
           {"requestId", {{"type", "string"}}}}},
         {"required", Json::array({"clipId", "action"})}},
        false);
    add(&NativeActions::apply_add_transition, "manduo_add_transition", "T14: Add dissolve/crossfade transition at cut point with both-sides headroom validation (refuses insufficient headroom without hard-cut fallback).",
        {{"type", "object"},
         {"properties",
          {{"sequenceId", {{"type", "string"}}},
           {"outgoingClipId", {{"type", "string"}}},
           {"type", {{"enum",{"dissolve","black","white","wipe","audio","remove"}}}},
           {"durationFrames", {{"type", "integer"}, {"minimum", 0}}},
           {"expectedRevision", {{"type", "integer"}}},
           {"requestId", {{"type", "string"}}}}},
         {"required", Json::array({"outgoingClipId", "durationFrames"})}},
        false);
    add(&NativeActions::apply_music_budget, "manduo_music_budget", "T15/H08: Atomic music budget ledger (status, set_budget, reserve, settle, release, mark_unknown, reconcile).",
        {{"type", "object"},
         {"properties",
          {{"action", {{"type", "string"}}},
           {"currency", {{"type", "string"}}},
           {"limitCents", {{"type", "integer"}}},
           {"reservationId", {{"type", "string"}}},
           {"provider", {{"type", "string"}}},
           {"quoteCents", {{"type", "integer"}}},
           {"settledCents", {{"type", "integer"}}},
           {"runId", {{"type", "string"}}},
           {"note", {{"type", "string"}}}}},
         {"required", Json::array({"action"})}},
        false);
    add(&NativeActions::apply_duck_audio, "manduo_duck_audio", "Detect active dialogue on the selected stream/channel. Preview or apply a separate music envelope in dB. Set bypass=true to remove it without editing manual gain keys. A managed run requires its own music and speech placements and a same-session previewRef with identical requestId, revision and parameters.",
        {{"type", "object"},
         {"properties",
          {{"sequenceId", {{"type", "string"}}},
           {"runId", {{"type", "string"}}}, {"previewRef", {{"type", "string"}}},
           {"dialogueTrackId", {{"type", "string"}}},
           {"musicTrackId", {{"type", "string"}}},
           {"musicClipId", {{"type","string"}}},
           {"bypass", {{"type","boolean"}}},
           {"duckGainDb", {{"type", "number"},{"minimum",-48},{"maximum",0}}},
           {"fadeFrames", {{"type", "integer"},{"minimum",1},{"maximum",300}}},
           {"previewOnly", {{"type", "boolean"}}},
           {"expectedRevision", {{"type", "integer"}}},
           {"requestId", {{"type", "string"}}}}}},
        false);
    add(&NativeActions::apply_export_captions, "manduo_export_captions", "T17: Export sidecar SRT or VTT captions excluding title cues, with optional range timecode offset.",
        {{"type", "object"},
         {"properties",
          {{"sequenceId", {{"type", "string"}}},
           {"format", {{"type", "string"}}},
           {"outputPath", {{"type", "string"}}},
           {"rangeBeginFrame", {{"type", "integer"}, {"minimum", 0}}},
           {"rangeEndFrame", {{"type", "integer"}, {"minimum", 0}}},
           {"languageFilter", {{"type", "string"}}}}},
         {"required", Json::array({"format", "outputPath"})}},
        false);
    add(&NativeActions::apply_set_speed_curve, "manduo_set_speed_curve", "Set or clear a non-destructive speed-ramp curve on a clip (keyframes or slow-motion template middle/start/end).",
        {{"type", "object"},
         {"properties",
          {{"clipId", {{"type", "string"}}},
           {"sequenceId", {{"type", "string"}}},
           {"requestId", {{"type", "string"}}},
           {"durationMode", {{"type", "string"}, {"enum", Json::array({"ripple", "keep"})}}},
           {"preservePitch", {{"type", "boolean"}}},
           {"template", {{"type", "string"}, {"enum", Json::array({"middle", "start", "end"})}}},
           {"slowSpeed", {{"type", "number"}}},
           {"clear", {{"type", "boolean"}}},
           {"keys", {{"type", "array"}}}}},
         {"required", Json::array({"clipId"})}},
        false);
    add(&NativeActions::apply_inspect_visual, "manduo_inspect_visual", "T18: Inspect per-clip visual transforms/color/keyframes and explicitly report missing font or media dependencies.",
        {{"type", "object"},
         {"properties", {{"sequenceId", {{"type", "string"}}}}}},
        true);
#endif

    add(&NativeActions::apply_update_status, "manduo_update_status", "Read program and rule-pack update status. This tool does not install or switch anything.",
        {{"type", "object"},
         {"properties",
          {{"programManifest", {{"type", "string"}}},
           {"ruleActive", {{"type", "string"}}},
           {"currentVersion", {{"type", "string"}}},
           {"batch", {{"type", "string"}}},
           {"platform", {{"type", "string"}}}}},
         {"additionalProperties", false}},
        true);
    auto pathSchema=emptyObjectSchema();
    pathSchema["properties"]["path"]={{"type","string"},{"minLength",1}};
    pathSchema["required"]={"path"};
    add(&NativeActions::apply_edit_history, "manduo_edit_history","List committed changes, including zero-based steps and previous locations.",manduo::application::editHistorySchema(),true);
    add(&NativeActions::apply_edit_history, "manduo_revert_edit","Preview or commit compensation for a request, step or whole run without rolling back later edits.",manduo::application::revertEditSchema(),false);
    auto packageSchema=pathSchema;
    packageSchema["properties"]["mode"]={{"enum",Json::array({"all","used"})}};
    packageSchema["properties"]["sequenceId"]={{"type","string"},{"minLength",1}};
    packageSchema["properties"]["checkOnly"]={{"type","boolean"}};
    packageSchema["properties"]["expectedRevision"]={{"type","integer"},{"minimum",0}};
    add(&NativeActions::apply_package, "manduo_package","Package verified originals at a new path. Default all keeps every sequence and history. "
        "Use mode=used and sequenceId to snapshot that sequence and its descendants without unused assets or undo history. "
        "Set checkOnly=true first to review omittedAssets, missingFonts and issues. Pin expectedRevision when publishing.",
        packageSchema,false);
    add(&NativeActions::apply_package, "manduo_collect","Collect originals into this project.",emptyObjectSchema(),false);
    add(&NativeActions::apply_package, "manduo_relink","Relink missing or changed original media by content hash under path.",pathSchema,false);
#ifdef MANDUO_HAS_MEDIA
    add(&NativeActions::apply_timeline_exchange, "manduo_timeline_exchange","Check or write an original-media timeline package.",manduo::application::timelineExchangeSchema(),false);
    add(&NativeActions::apply_multicam, "manduo_multicam","Align sources, inspect, preview, commit, suggest or switch a camera.",manduo::application::multicamSchema(),false);
    add(&NativeActions::apply_export_snapshot, "manduo_export_snapshot","Render a frozen snapshot with sequence, media and optional output settings.",
        {{"type","object"},{"properties",{{"snapshot",{{"type","object"},{"required",{"sequence","media"}}}},
        {"outputPath",{{"type","string"}}}}},{"required",{"snapshot","outputPath"}},{"additionalProperties",false}},false);
#endif
    catalog.requestId=[&state](const Operation& op,const Json& args) {
        if(op.name=="manduo_commit_edit" && args.contains("previewRef")) {
            auto found=state.previews.find(args.at("previewRef").get<std::string>());
            if(found!=state.previews.end()) return found->second.batch.value("requestId","");
        }
        return (args.contains("batch")?args.at("batch"):args).value("requestId","");
    };
    catalog.principal=state.principal;
    catalog.workspaceAvailable=[](const std::string& id){
#ifdef MANDUO_CAPTIONS
        const auto reply=manduo::workspace::call(QString::fromStdString(id),{{"action","status"}},500);
        return reply.value("ok",false) && reply.value("workspaceId","")==id;
#else
        (void)id;
        return false;
#endif
    };
    catalog.pythonInterrupted=[&state] {
        if(state.exportStatusPump)state.exportStatusPump();
        return state.cancelled.load() || (state.disconnected && state.disconnected());
    };
    catalog.projectRevision=[&state]() -> Json {
        if(!state.session)return nullptr;
        return state.session->store().currentRevision();
    };
    catalog.projectBinding=[&state]() -> Json {
        if(!state.session && !state.commandProject.empty()){
            // Check and recovery must not open a mutable Session or migrate an old project.
            const auto path=manduo::pathFromUtf8(state.commandProject);
            require(state.allowedDirs.empty() || isPathWithinAllowedDirs(path,state.allowedDirs),"DIRECTORY_NOT_AUTHORIZED");
            sqlite3* raw=nullptr;
            auto rc=sqlite3_open_v2(manduo::pathToUtf8(path/"project.manduo").c_str(),&raw,SQLITE_OPEN_READONLY,nullptr);
            manduo::project::DbPtr db(raw);
            require(rc==SQLITE_OK,"TARGET_MISMATCH");
            auto id=manduo::project::prepare(raw,"SELECT project_id FROM project LIMIT 1");
            require(sqlite3_step(id.get())==SQLITE_ROW,"TARGET_MISMATCH");
            return {{"kind","project"},{"id",manduo::project::columnText(id.get(),0)},
                    {"path",state.commandProject},{"workspaceId",state.workspaceId}};
        }
        if(!state.session) return {{"kind","host"}};
        return {{"kind","project"},{"id",state.session->projectId()},
                {"path",manduo::pathToUtf8(state.session->root())},{"workspaceId",state.workspaceId}};
    };
    catalog.pythonAuthorized=[&state](const Json& args){
        return pathsAuthorized(args,state.allowedDirs.empty()?std::vector<std::string>{""}:state.allowedDirs);
    };
    catalog.cancelled=[&state] {return state.cancelled.load();};
    catalog.authorized=[&state](const Json& args){return state.allowedDirs.empty() || pathsAuthorized(args,state.allowedDirs);};
    if(!state.commandProject.empty()) {
        catalog.prepareSession=[&state] {
            if(state.session) return;
            const auto path=manduo::pathFromUtf8(state.commandProject);
            require(state.allowedDirs.empty() || isPathWithinAllowedDirs(path,state.allowedDirs),"DIRECTORY_NOT_AUTHORIZED");
            state.session=SessionRegistry::instance().openExisting(path);
        };
    }
    catalog.admit=[&state](const Json& input,bool open) {
        auto* store=open?nullptr:&requireSession(state)->store();
        auto key=store ? manduo::pathToUtf8(std::filesystem::weakly_canonical(store->root()))+"|"+store->projectId() : "host";
        if(store) {
            auto copyId=manduo::project::prepare(store->raw(),"SELECT 1 FROM sqlite_master WHERE type='table' AND name='motion_instance'");
            if(sqlite3_step(copyId.get())==SQLITE_ROW) {
                auto uid=manduo::project::prepare(store->raw(),"SELECT uid FROM motion_instance WHERE id=1");
                if(sqlite3_step(uid.get())==SQLITE_ROW) key+="|"+manduo::project::columnText(uid.get(),0);
            }
        }
        return std::make_unique<Journal>(state.hostIndex,store?store->raw():nullptr,key,input);
    };
    return catalog;
}

// A connection owns its operation bindings. A nested export-status pump
// borrows a separate catalog so it cannot overwrite the outer media buffer.
class CatalogLease {
    ServerState& state;
    std::unique_ptr<manduo::program::Catalog> current;
public:
    explicit CatalogLease(ServerState& s):state(s),current(std::move(s.idleCatalog)) {
        if(!current)current=std::make_unique<manduo::program::Catalog>(buildCatalog(s));
        auto& catalog=*current;
        catalog.shortLived=state.shortLived;
        // Resolve the live installation on every request, including an in-place
        // file replacement with the same size, mtime and advertised version.
        Json sources=Json::array();
        if(catalog.operations.contains("manduo_get_skill")) {
            for(auto& skill:manduo::application::listEditingSkills(executableDirectory(),&state.profileCache,
                    manduo::application::EditingSkillView::RuleSources))
                sources.push_back(Json::array({std::move(skill.profile),std::move(skill.skillMarkdown),skill.programCompatible}));
        }
        if(sources!=catalog.ruleSources) {
            Json rules=Json::array();
            for(const auto& row:sources) {
                const auto& profile=row.at(0);
                rules.push_back({{"skillId",profile.at("id")},{"version",profile.at("version")},
                    {"updateRequired",!row.at(2).get<bool>()},
                    {"revision",manduo::project::sha256Bytes(Json::array({profile,row.at(1)}).dump())},
                    {"operationId","manduo_get_skill"}});
            }
            catalog.rules=std::move(rules);
            catalog.ruleSources=std::move(sources);
            catalog.revision.clear();
        }
        catalog.seal(catalogScope(state));
        catalog.scopeCurrent=[&s,initial=catalog.sealedScope] {return catalogScope(s)==initial;};
        catalog.rulesCurrent=[&s,&catalog] {
            if(!catalog.operations.contains("manduo_get_skill"))return true;
            Json live=Json::array();
            for(auto& skill:manduo::application::listEditingSkills(executableDirectory(),&s.profileCache,
                    manduo::application::EditingSkillView::RuleSources))
                live.push_back(Json::array({std::move(skill.profile),std::move(skill.skillMarkdown),skill.programCompatible}));
            return live==catalog.ruleSources;
        };
    }
    ~CatalogLease() {
        current->media->clear();
        state.idleCatalog=std::move(current);
    }
    manduo::program::Catalog& get() const {return *current;}
};

Json handle(const Json& request, ServerState& state, const std::string& sessionId) {
    if (!request.is_object() || !request.contains("method") || !request["method"].is_string() ||
        request.value("jsonrpc", "") != "2.0")
        return failure(nullptr, -32600, "Invalid Request");
    if (!request.contains("id")) return nullptr;
    const auto& id = request["id"];
    const auto method = request["method"].get<std::string>();
    static const Json emptyObject=Json::object();
    const auto& params = request.contains("params")?request.at("params"):emptyObject;
    if (!params.is_object()) return failure(id, -32602, "Expected object params");
    Json result;
    if (method == "initialize") {
        const auto version = params.value("protocolVersion", "");
        result = {{"protocolVersion", version == "2025-06-18" ? version : "2025-11-25"},
                  {"capabilities", {{"resources", Json::object()}, {"tools", Json::object()}, {"prompts", Json::object()}}},
                  {"instructions", "Use manduo_find and manduo_describe to discover authorized operations. "
                    "Prefer Python (scriptVersion 1, initialize capabilities.manduoPython=1) for scripts, loops, paging and decisions. "
                    "Choose JSON (programVersion 1) for simple reads or a known batch. Both use the same operations. "
                    "Check python.ready with manduo_describe view=version. Honor explicit requests and never silently retry a write via another route. "
                    "Use manduo_check before manduo_read or manduo_run. For a requested visual edit, run manduo_begin_editing first. "
                    "Do not prepare an editor for a status query. See manduo://docs/connect."},
                  {"serverInfo", {{"name", serverId}, {"version", "0.2.0"}}}};
        result["_meta"]=nextVersion(CatalogLease(state).get());
        const bool scripts=params.value("capabilities",Json::object()).contains("manduoPython") &&
            params.at("capabilities").at("manduoPython")==1;
        if(sessionId.empty()) {
            state.pythonTools=scripts;
        } else {
            // The loopback server issues a fresh random id at each new handshake.
            // Bound retained ids. Older clients can always negotiate again.
            std::erase(state.pythonSessions,sessionId);
            if(scripts) {
                if(state.pythonSessions.size()>=1024)state.pythonSessions.pop_front();
                state.pythonSessions.push_back(sessionId);
            }
        }
        state.initialized = true;
    } else if (method == "ping") {
        result = Json::object();
    } else if (!state.initialized) {
        return failure(id, -32002, "Initialize first");
    } else if (method == "tools/list") {
        const auto& sessions=state.pythonSessions;
        const bool scripts=sessionId.empty()?state.pythonTools:
            std::find(sessions.begin(),sessions.end(),sessionId)!=sessions.end();
        result=manduo::program::tools(scripts);
    } else if (method == "tools/call") {
        const auto name=params.value("name","");
        if(name!="manduo_find" && name!="manduo_describe" && name!="manduo_check" &&
           name!="manduo_read" && name!="manduo_run")
            return failure(id,-32602,"Unknown tool or unsupported arguments");
        try {
            CatalogLease lease(state);
            auto& catalog=lease.get();
            const auto& arguments=params.contains("arguments")?params.at("arguments"):emptyObject;
            auto body=manduo::program::execute(catalog,name,arguments);
            result=encodeToolResult(body);
            // Keep the program response bound to its input. Supply the next
            // session revision as MCP transport metadata, including after binds.
            catalog.seal(catalogScope(state));
            result["_meta"]=nextVersion(catalog);
            if(body.contains("scriptVersion")) result["structuredContent"]=body;
            if(body.value("state","")=="cancelled" || body.value("state","")=="failed" || body.value("state","")=="unknown") result["isError"]=true;
            if(std::any_of(catalog.media->begin(),catalog.media->end(),[](const Json& part){return part.value("type","")=="resource";}))
                result["structuredContent"]=std::move(body);
            for(auto& part:*catalog.media) result["content"].push_back(std::move(part));
        } catch(const manduo::program::Error& error) {
            CatalogLease lease(state);
            auto& catalog=lease.get();
            catalog.seal(catalogScope(state));
            auto explained=manduo::program::explain(error.what(),error.detail);
            return {{"jsonrpc","2.0"},{"id",id},{"error",{{"code",-32602},{"message",error.what()},
                {"data",{{"code",error.what()},{"message",explained.at("message")},{"nextAction",explained.at("nextAction")},
                         {"catalogRev",catalog.revision},{"rulesRev",catalog.rulesRevision}}}}}};
        }
    } else if (method == "resources/list") {
        result = {{"resources",
                   Json::array({{{"uri", toolReferenceUri}, {"name", "Tool reference with parameter notes"}, {"mimeType", "application/json"}},
                                {{"uri", guideUri}, {"name", "bgxiong-manduo MCP connect guide"}, {"mimeType", "text/markdown"}},
                                {{"uri", editBatchUri}, {"name", "edit-batch.schema.json"}, {"mimeType", "application/schema+json"}},
                                {{"uri", eventUri}, {"name", "event.schema.json"}, {"mimeType", "application/schema+json"}},
                                {{"uri", runUri}, {"name", "run.schema.json"}, {"mimeType", "application/schema+json"}},
                                {{"uri", observationUri}, {"name", "observation.schema.json"}, {"mimeType", "application/schema+json"}},
                                {{"uri", canvasUri}, {"name", "canvas-snapshot.schema.json"}, {"mimeType", "application/schema+json"}},
                                {{"uri", mediaReadUri}, {"name", "media-read.schema.json"}, {"mimeType", "application/schema+json"}},
                                {{"uri", jobUri}, {"name", "job.schema.json"}, {"mimeType", "application/schema+json"}},
                                {{"uri", decisionsUri}, {"name", "decisions.schema.json"}, {"mimeType", "application/schema+json"}},
                                {{"uri", receiptViewUri}, {"name", "receipt-view.schema.json"}, {"mimeType", "application/schema+json"}},
                                {{"uri", episodeReviewUri}, {"name", "episode-review.schema.json"}, {"mimeType", "application/schema+json"}},
                                {{"uri", editingSkillUri}, {"name", "editing-skill.schema.json"}, {"mimeType", "application/schema+json"}}})}};
    } else if (method == "resources/read") {
        const auto uri = params.value("uri", "");
        if (uri == toolReferenceUri) {
            const auto detailed=CatalogLease(state).get().describe({{"view","schema"}});
            result = {{"contents", Json::array({{{"uri", uri}, {"mimeType", "application/json"},
                                                {"text", detailed.dump()}}})}};
        } else if (uri == guideUri) {
            result = {{"contents", Json::array({{{"uri", guideUri}, {"mimeType", "text/markdown"}, {"text", connectionGuide}}})}};
        } else if (uri == editBatchUri) {
            result = {{"contents", Json::array({{{"uri", uri}, {"mimeType", "application/schema+json"}, {"text", editBatchSchemaText}}})}};
        } else if (uri == eventUri) {
            result = {{"contents", Json::array({{{"uri", uri}, {"mimeType", "application/schema+json"}, {"text", eventSchemaText}}})}};
        } else if (uri == runUri) {
            result = {{"contents", Json::array({{{"uri", uri}, {"mimeType", "application/schema+json"}, {"text", runSchemaText}}})}};
        } else if (uri == observationUri) {
            result = {{"contents", Json::array({{{"uri", uri}, {"mimeType", "application/schema+json"}, {"text", observationSchemaText}}})}};
        } else if (uri == canvasUri) {
            result = {{"contents", Json::array({{{"uri", uri}, {"mimeType", "application/schema+json"}, {"text", canvasSnapshotSchemaText}}})}};
        } else if (uri == mediaReadUri) {
            result = {{"contents", Json::array({{{"uri", uri}, {"mimeType", "application/schema+json"}, {"text", mediaReadSchemaText}}})}};
        } else if (uri == jobUri) {
            result = {{"contents", Json::array({{{"uri", uri}, {"mimeType", "application/schema+json"}, {"text", jobSchemaText}}})}};
        } else if (uri == decisionsUri) {
            result = {{"contents", Json::array({{{"uri", uri}, {"mimeType", "application/schema+json"}, {"text", decisionsSchemaText}}})}};
        } else if (uri == receiptViewUri) {
            result = {{"contents", Json::array({{{"uri", uri}, {"mimeType", "application/schema+json"}, {"text", receiptViewSchemaText}}})}};
        } else if (uri == episodeReviewUri) {
            result = {{"contents", Json::array({{{"uri", uri}, {"mimeType", "application/schema+json"}, {"text", episodeReviewSchemaText}}})}};
        } else if (uri == editingSkillUri) {
            result = {{"contents", Json::array({{{"uri", uri}, {"mimeType", "application/schema+json"}, {"text", editingSkillSchemaText}}})}};
        } else {
            return failure(id, -32002, "Resource not found");
        }
    } else if (method == "prompts/list") {
        Json prompts = Json::array();
        prompts.push_back({{"name", "freeform-edit"},
                           {"description", "自由剪辑模式（无风格偏好限制，仅保留中立技术护栏）"},
                           {"arguments", Json::array({{{"name", "targetDurationSec"}, {"description", "目标时长（秒）"}, {"required", false}}})}});
        for (const auto& s : manduo::application::listEditingSkills(executableDirectory())) {
            if(!s.programCompatible)continue;
            prompts.push_back({{"name", s.id},
                               {"description", s.description.empty() ? s.displayName : s.description},
                               {"arguments", Json::array({{{"name", "targetDurationSec"}, {"description", "目标时长（秒）"}, {"required", false}}})}});
        }
        result = {{"prompts", std::move(prompts)}};
    } else if (method == "prompts/get") {
        const std::string pname = params.value("name", std::string{});
        const auto args = params.value("arguments", Json::object());
        double dur = 0.0;
        if (args.contains("targetDurationSec")) {
            if (args["targetDurationSec"].is_number()) dur = args["targetDurationSec"].get<double>();
            else if (args["targetDurationSec"].is_string()) dur = std::stod(args["targetDurationSec"].get<std::string>());
        }
        const auto sk = manduo::application::resolveEditingSkillJson(pname, dur, executableDirectory());
        if (!sk.value("ok", false)) return failure(id, -32602, sk.value("message", "prompt not found"));
        std::string txt = sk.value("skillMarkdown", "") + "\n\n```json\n" + sk.value("profile", Json::object()).dump(2) + "\n```";
        result = {{"description", sk.value("displayName", pname)},
                  {"messages", Json::array({{{"role", "user"}, {"content", {{"type", "text"}, {"text", std::move(txt)}}}}})}};
    } else if (method == "resources/templates/list") {
        result = {{"resourceTemplates", Json::array()}};
    } else {
        return failure(id, -32601, "Method not found");
    }
    Json response={{"jsonrpc","2.0"},{"id",id}};
    response["result"]=std::move(result);
    return response;
}

} // namespace

namespace manduo::application {
ToolProfile parseToolProfile(const std::string& name) {
    if (name == "lite" || name == "LITE") return ToolProfile::Lite;
    if (name == "standard" || name == "STANDARD") return ToolProfile::Standard;
    if (name == "full" || name == "FULL") return ToolProfile::Full;
    throw std::invalid_argument("Unknown profile. Use lite, standard or full");
}
std::string toolProfileName(ToolProfile profile) {
    switch (profile) {
        case ToolProfile::Lite: return "lite";
        case ToolProfile::Standard: return "standard";
        case ToolProfile::Full: return "full";
    }
    throw std::invalid_argument("Unknown profile");
}

struct ToolCatalog::Impl : ServerState {};
ToolCatalog::ToolCatalog() : state_(std::make_unique<Impl>()) {
#ifdef MANDUO_CAPTIONS
    const auto testRoot=qEnvironmentVariable("MANDUO_TEST_ROOT");
    if (QDir::isAbsolutePath(testRoot) && QFileInfo(testRoot).isDir())
        QStandardPaths::setTestModeEnabled(true);
#endif
}

ToolCatalog::~ToolCatalog()=default;
void ToolCatalog::setProfile(ToolProfile profile) {
    if(state_->profile!=profile)state_->idleCatalog.reset();
    state_->profile=profile;
}
ToolProfile ToolCatalog::profile() const noexcept { return state_->profile; }
void ToolCatalog::setTransport(const std::string& transport) { state_->transport=transport; }
void ToolCatalog::setPrincipal(const std::string& bearer) {
    state_->principal="http/"+manduo::project::sha256Bytes(bearer);
    state_->pythonSessions.clear();
    state_->pythonTools=false;
    state_->idleCatalog.reset();
}
std::function<bool()> ToolCatalog::exchangeDisconnect(std::function<bool()> probe) {
    state_->disconnected.swap(probe);
    return probe;
}
void ToolCatalog::setExportStatusPump(std::function<void()> pump) { state_->exportStatusPump=std::move(pump); }
void ToolCatalog::setAllowedDirectories(const std::vector<std::string>& dirs) { state_->allowedDirs = dirs; }
void ToolCatalog::cancel() noexcept { state_->cancelled.store(true); }
Json ToolCatalog::rpc(const Json& request) {
    return rpc(request,{});
}
Json ToolCatalog::rpc(const Json& request,const std::string& sessionId) {
    try {
        return request.is_discarded() ? failure(nullptr,-32700,"Parse error") : handle(request,*state_,sessionId);
    } catch (const Json::exception&) {
        return failure(request.is_object()?request.value("id",Json(nullptr)):Json(nullptr),-32602,"Invalid parameters");
    }
}
bool ToolCatalog::isExportStatusRead(const Json& request) const {
    try {
        if(!state_->initialized || request.at("jsonrpc")!="2.0" || !request.contains("id") ||
           request.at("method")!="tools/call") return false;
        const auto& params=request.at("params");
        const auto& program=params.at("arguments");
        if(program.contains("scriptVersion")){
            auto action=program.at("action");
            if(action!="status" && action!="page" && action!="cancel")return false;
            manduo::program::python::validate(params.at("name").get<std::string>(),program);
            return true;
        }
        if(params.at("name")!="manduo_read") return false;
        const auto& steps=program.at("steps");
        if(steps.size()!=1 || steps.at(0).at("op")!="manduo_job_status" || steps.at(0).contains("when")) return false;
        const auto& raw=steps.at(0).at("args");
        const auto& args=raw.contains("$literal")?raw.at("$literal"):raw;
        const auto id=args.at("jobId").get<std::string>();
        if(id.empty() || id.starts_with("job-sa-")) return false;
        CatalogLease lease(*state_);
        auto& catalog=lease.get();
        catalog.resolve("manduo_job_status").check(args,false);
        auto checked=manduo::program::execute(catalog,"manduo_check",program);
        return checked.at("state")=="checked" && checked.at("steps").at(0).at("effect")=="read";
    } catch(const std::exception&) {return false;}
}
void ToolCatalog::setCommandProject(const std::string& path) {
    if(path.empty() || path=="-") return;
    if(state_->session || !state_->commandProject.empty()) throw program::Error("AMBIGUOUS_PROJECT");
    state_->idleCatalog.reset();
    state_->commandProject=pathToUtf8(std::filesystem::weakly_canonical(std::filesystem::absolute(pathFromUtf8(path))));
}

Json ToolCatalog::api(const std::string& entry,const Json& input) {
    state_->shortLived=true;
    state_->transport="cli";
    CatalogLease lease(*state_);
    auto& catalog=lease.get();
    auto result=program::execute(catalog,entry,input);
    if(!catalog.media->empty()) result["content"]=std::move(*catalog.media);
    return result;
}

// Shortcut parameters originate in native code or are literal file data. They
// must not be interpreted as a second program by the expression evaluator.
static Json literalParameters(const Json& input) {
    if(program::expression(input)) return {{"$literal",input}};
    if(!input.is_structured()) return input;
    Json out(input.type());
    for(auto it=input.begin();it!=input.end();++it) {
        if(input.is_array()) out.push_back(literalParameters(*it));
        else out[it.key()]=literalParameters(*it);
    }
    return out;
}
Json ToolCatalog::single(const std::string& operationId,const Json& args) {
    state_->shortLived=true;
    CatalogLease lease(*state_);
    auto& catalog=lease.get();
    catalog.resolve(operationId);
    unsigned char random[16];
    sqlite3_randomness(sizeof(random),random);
    auto request="client-"+project::sha256Bytes(std::string(reinterpret_cast<const char*>(random),sizeof(random))).substr(0,32);
    const Json step={{"id","s"},{"op",operationId},{"args",literalParameters(args)}};
    const Json input={{"programVersion",1},{"catalogRev",catalog.revision},{"rulesRev",catalog.rulesRevision},
        {"programId",request},{"steps",Json::array({step})},{"return",{{"$ref","s#"}}}};
    auto result=program::execute(catalog,"manduo_run",input);
    if(result.contains("error")) {
        const auto& error=result.at("error");
        if(error.contains("native")) return error.at("native");
        return {{"ok",false},{"code",error.at("code")},{"error",error}};
    }
    auto data=std::move(result.at("output"));
    for(auto& part:*catalog.media)
        if(part.at("type")=="resource") data["resource"]=std::move(part.at("resource"));
        else data["content"].push_back(std::move(part));
    return data;
}
} // namespace manduo::application
