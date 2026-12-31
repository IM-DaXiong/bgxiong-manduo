#include "application/ProgramRunner.h"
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
    "用户委托在剪辑台剪片时，第一步立即调用 manduo_begin_editing，在读素材、整理提示词和分析前通知目标窗口。仅查状态、咨询或无窗任务不要调用。"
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
    "未连接 Creator 时可以继续独立剪辑。";

Json motionCapabilities() {
    Json info{{"optional", true}, {"provider", "BGXiong Creator"}, {"providerConnection", "check_in_client"},
              {"instructions", motionInstructions}, {"guide", "manduo://docs/connect"}};
#ifdef MANDUO_MOTION_CARDS
    info["projectTool"] = "manduo_motion_project";
    info["importTool"] = "manduo_import_motion_card";
    info["inputProfile"] = "transparent-png-sequence";
    info["editTools"] = {"manduo_preview_edit", "manduo_commit_edit", "manduo_dump_sequence", "manduo_undo"};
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
#ifdef MANDUO_CAPTIONS
    std::unordered_map<std::string, std::unique_ptr<AsyncShotTask>> asyncShots;
    bool shortLived=false;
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
    std::atomic<bool> cancelled{false};
    manduo::application::ToolProfile profile{manduo::application::ToolProfile::Full};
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

Json toolDef(const char* name, const char* desc, const Json& schema, bool readOnly) {
    return {{"name", name}, {"description", desc}, {"inputSchema", schema}, {"annotations", {{"readOnlyHint", readOnly}}}};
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
    if (!state.session) throw std::runtime_error("open or create a project first");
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
    return encodeToolResult(withNext({{"ok", false},
                            {"code", "managed_write_refused"},
                            {"message", "this session is bound to rough-cut run " + *session.boundRunId()}}));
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

Json shotJobStatus(manduo::project::ProjectStore& store, const std::string& jobId, Json status) {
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
        updateShotJob(store,status);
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
void compactSchemaNotes(Json& node) {
    if (node.is_object() && node.contains("description") && node["description"].is_string())
        node.erase("description");
    if (node.is_array() || node.is_object())
        for (auto& child : node) compactSchemaNotes(child);
}

void compactStandardTool(Json& tool, const std::string& name) {
    static const std::unordered_map<std::string, std::string> notes = {
        {"connection_status","Check host and permissions."},
        {"list_workspaces","List authorized workspaces."},
        {"import_directory","Import approved files recursively."},
        {"create_project","Create a new editing project."},
        {"open_project","Activate an existing project."},
        {"project_status","Read active project revision."},
        {"preview_edit","Validate edits without writing."},
        {"commit_edit","Apply validated edits once."},
        {"undo","Undo last edit."}, {"redo","Redo last undo."},
        {"sequence","Manage project sequences."},
        {"dump_sequence","Read timeline or summary."},
        {"import_assets","Register original media."},
        {"capabilities","Inspect installed features."},
        {"music","Check local models first. Never auto-install."},
        {"speech","Check voices first. Never auto-install."},
        {"attach_sfx","Place sound effects."},
        {"attach_music","Place music with optional ducking."},
        {"list_assets","List imported assets."},
        {"asset_detail","Inspect stream and color metadata."},
        {"list_folder","List an approved folder."},
        {"triage_folder","Classify files before import."},
        {"list_skills","List editing profiles."},
        {"get_skill","Read style or neutral defaults."},
        {"suggest_reframe","Suggest a crop for target aspect."},
        {"open_in_editor","Open timeline in desktop editor."},
        {"job_status","Poll a background job."},
        {"patch_captions","Edit captions in sequence frames."},
        {"plan_decisions","Build a plan for preview."},
        {"job_cancel","Request cancellation."},
        {"export_job","Render a delivery file."},
        {"verify_delivery","Inspect rendered media."},
        {"quality_check","Check timeline and delivery."},
        {"read_source_frames","Sample stills or contact sheet."},
        {"read_source_audio","Read source audio evidence."},
        {"analyze_source_audio","Find active audio windows."},
        {"review_program_frames","Inspect edited frames."},
        {"asr_models","List speech recognition models."},
        {"transcribe_source","Transcribe selected time ranges."},
        {"index_events","Index media events."},
        {"search_events","Search indexed events."},
        {"precision_edit","Trim by source time."},
        {"process_clip","Apply clip processing."},
        {"add_transition","Blend adjacent clips."},
        {"duck_audio","Lower audio under dialogue."},
        {"export_captions","Write subtitle file."},
        {"set_speed_curve","Set variable playback speed."},
        {"update_status","Inspect version and updates."}
    };
    const auto it = notes.find(name.substr(7));
    if (it == notes.end()) return;
    tool["description"] = it->second;
    compactSchemaNotes(tool["inputSchema"]);
    auto& hints = tool["annotations"];
    for (const auto* key : {"readOnlyHint", "manduoBatchEdit"})
        if (hints.contains(key) && hints[key] == false) hints.erase(key);
    if (hints.empty()) tool.erase("annotations");
}

constexpr auto toolReferenceUri = "manduo://docs/tools.json";

manduo::program::Catalog operationCatalog(ServerState& state) {
    using namespace manduo::program;
    Catalog catalog;
    auto add=[&](const std::string& name, const char* description, Json schema, Effect effect,
                 auto native) {
        if(!toolVisibleInProfile(name,state.profile)) return;
        auto callback=[&state,name,native=std::move(native)](const Json& args) {
            require(toolVisibleInProfile(name,state.profile),"OPERATION_UNAVAILABLE");
            try {
#ifdef MANDUO_CAPTIONS
                auto target=state.workspaceId;
                if(name!="manduo_open_project" && target.empty() && state.session && state.session->boundRunId())
                    target=Runs(state.session->store()).workspaceId(*state.session->boundRunId());
                manduo::workspace::Activity activity(state.session.get(),name,args,ensureGui,target,
                    state.attaching?nullptr:(state.shortLived?"CLI":"MCP"));
                auto value=native(args,activity,target);
                activity.readResult(value);
#else
                auto value=native(args);
#endif
                if(supportsView(name) && args.value("view","full")=="summary") return deliveryView(state,name,value);
                return value;
            } catch(const std::exception&) {
                if(name=="manduo_preview_edit" || name=="manduo_commit_edit") state.closeAutomatic();
                throw;
            }
        };
        require(catalog.operations.emplace(name,Operation{description,std::move(schema),effect,std::move(callback)}).second,
                "DUPLICATE_OPERATION");
    };
    static const auto edits=Json::parse(editBatchSchemaText);
    add("manduo_open_project", "Open an existing project. Pass runId to bind an existing rough-cut run.",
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
    add("manduo_project_status", "Read the open project's path, revision and sequences.", emptyObjectSchema(), Effect::Read,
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
    add("manduo_preview_edit", "Validate a non-empty edit batch (or planRef) without changing the timeline. See manduo://contracts/roughcut/v1/edit-batch.schema.json. Pass exactly one of batch or planRef.",
            {{"type", "object"},
             {"properties", {{"batch", edits}, {"view", Json::parse(receiptViewSchemaText)}, {"planRef", {{"type", "string"}}}}},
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
    add("manduo_commit_edit", "Commit an edit batch (or previewRef) through the same ProjectStore as the CLI. See manduo://contracts/roughcut/v1/edit-batch.schema.json. Pass exactly one of batch or previewRef.",
            {{"type", "object"},
             {"properties", {{"workspace",Json::parse(R"({"type":"object","properties":{"workspaceId":{"type":"string","minLength":1},"projectId":{"type":"string","minLength":1},"sequenceId":{"type":"string","minLength":1}},"additionalProperties":false,"required":["workspaceId","projectId","sequenceId"]})")}, {"batch", edits}, {"previewRef", {{"type", "string"}}}, {"runId", {{"type", "string"}}}, {"view", {{"type", "string"}, {"enum", Json::array({"summary", "full"})}}}}},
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
                        result = Json::parse(blocked.at("content").at(0).at("text").get<std::string>());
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
    add("manduo_edit_receipt", "Look up a committed edit receipt by requestId without writing. Use after a lost commit reply before any retry.",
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
    add("manduo_dump_sequence", "Dump a sequence as JSON (use summaryOnly=true or trackIds for compact inspection).",
            {{"type", "object"},
             {"properties",
              {{"sequenceId", {{"type", "string"}}},
               {"summaryOnly", {{"type", "boolean"}}},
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
            if (arguments.contains("sfxAlignment")) {
                result = manduo::application::sfxAlignment(store,seq,arguments.at("sfxAlignment"));
            } else if (!summaryOnly) {
                result = {{"ok", true}, {"sequence", manduo::toJson(seq)}, {"sfxReviewRequired",review}};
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
                                       {"start", c.timeline.begin},
                                       {"end", c.timeline.end}};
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
                                {"videoTracks", std::move(vTracks)},
                                {"audioTracks", std::move(aTracks)}};
                result = {{"ok", true}, {"summaryOnly", true}, {"sequence", std::move(summary)}, {"sfxReviewRequired",review}};
            }
            return result;
        });

    catalog.cancelled=[&state] {return state.cancelled.load();};
    catalog.authorized=[&state](const Json& args){return state.allowedDirs.empty() || pathsAuthorized(args,state.allowedDirs);};
    Json scope=Json::array({manduo::application::toolProfileName(state.profile),state.allowedDirs,state.workspaceId});
    if(state.session) {
        scope.push_back(manduo::pathToUtf8(state.session->root()));
        scope.push_back(state.session->projectId());
        scope.push_back(state.session->boundRunId().value_or(""));
    }
    catalog.seal(scope.dump());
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
        return std::make_unique<Journal>(store?store->raw():nullptr,key,input);
    };
    return catalog;
}

// Remaining operations await descriptor-by-descriptor migration in S02.
// Neither function is registered, and neither is an RPC method.
[[maybe_unused]] Json unregisteredDescriptors(ServerState& state,bool reference) {
        Json result;
        const auto& editSchema = parsedSchema(editBatchSchemaText);
        const auto& observationSchema = parsedSchema(observationSchemaText);
        const auto& canvasSchema = parsedSchema(canvasSnapshotSchemaText);
        Json tools = Json::array();
        auto add = [&](const char* n, const char* d, const Json& schema, bool ro) { tools.push_back(toolDef(n, d, schema, ro)); };
        add(statusTool, "Read service identity, connection scope and optional BGXiong dynamic template workflow (via Creator).", emptyObjectSchema(), true);
#ifdef MANDUO_CAPTIONS
        add("manduo_list_workspaces","List running Manduo editors for the local user. Select the intended workspaceId before directory import.",emptyObjectSchema(),true);
        add("manduo_begin_editing","First call on accepting a visual edit, before reading media or planning. Omit workspaceId only for a single editor. Pass the returned workspaceId and importId to import_directory, or both with cancel:true to dismiss preparation. No project writes.",
            {{"type","object"},{"properties",{{"workspaceId",{{"type","string"},{"minLength",1}}},
             {"importId",{{"type","string"},{"minLength",1}}},{"cancel",{{"type","boolean"}}}}},{"additionalProperties",false}},false);
        add("manduo_import_status","Recover a directory import by its original workspaceId and importId without creating a new project.",
            {{"type","object"},{"properties",{{"workspaceId",{{"type","string"}}},{"importId",{{"type","string"}}}}},
             {"required",Json::array({"workspaceId","importId"})},{"additionalProperties",false}},true);
        add("manduo_import_directory","Import a local media folder recursively as a new managed project version in the named open editor. On success this MCP session follows that project. Use returned run_start arguments, observe real source ranges, preview and commit each independent shot separately, then dump and finish.",
            {{"type","object"},{"properties",{{"workspaceId",{{"type","string"}}},{"importId",{{"type","string"},{"minLength",1},{"maxLength",128}}},{"directory",{{"type","string"},{"description","Absolute local directory"}}}}},
             {"required",Json::array({"workspaceId","directory"})},{"additionalProperties",false}},false);
#endif
        add("manduo_create_project", "Create a project and attach this MCP session to it.",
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


        add("manduo_undo", "Undo the last committed edit in this process.",
            {{"type", "object"},
             {"properties", {{"undoToken", {{"type", "string"}}}, {"requestId", {{"type", "string"}}}}},
             {"required", Json::array({"undoToken", "requestId"})},
             {"additionalProperties", false}},
            false);
        add("manduo_redo", "Redo the last undone edit in this process.",
            {{"type", "object"},
             {"properties", {{"undoToken", {{"type", "string"}}}, {"requestId", {{"type", "string"}}}}},
             {"required", Json::array({"undoToken", "requestId"})},
             {"additionalProperties", false}},
            false);
        add("manduo_sequence","Manage project sequences. Select sequenceId explicitly. Writes need requestId and expectedRevision.",
            Json::parse(R"({"type":"object","properties":{"action":{"enum":["list","new","copy","rename","configure","delete","compound","insert","dissolve","remove","move"]},"sequenceId":{"type":"string"},"name":{"type":"string"},"childId":{"type":"string"},"refId":{"type":"string"},"width":{"type":"integer"},"height":{"type":"integer"},"fpsNum":{"type":"integer"},"fpsDen":{"type":"integer"},"begin":{"type":"integer"},"clipIds":{"type":"array","items":{"type":"string"}},"requestId":{"type":"string"},"expectedRevision":{"type":"integer"}},"required":["action"],"additionalProperties":false})"),false);
        add("manduo_motion_changes", "Read the durable motion-card change log after a cursor. Entries cover place, move, trim, delete, restore and replace, including undo and redo.",
            {{"type","object"},{"properties",{{"afterCursor",{{"type","integer"},{"minimum",0}}},{"limit",{{"type","integer"},{"minimum",1},{"maximum",500}}},{"sequenceId",{{"type","string"}}}}},{"additionalProperties",false}},true);
        add("manduo_motion_changes_ack", "Acknowledge motion-card change entries up to cursor so acknowledged history can be bounded.",
            {{"type","object"},{"properties",{{"cursor",{{"type","integer"},{"minimum",0}}},{"consumer",{{"type","string"},{"minLength",1},{"maxLength",32}}}}},{"required",Json::array({"cursor"})},{"additionalProperties",false}},false);


        add("manduo_search", "Search the project media index.",
            {{"type", "object"},
             {"properties", {{"text", {{"type", "string"}}}, {"scope", {{"type", "string"}}}, {"limit", {{"type", "integer"}}}, {"includeSnippets", {{"type", "boolean"}}}}},
             {"required", Json::array({"text"})},
             {"additionalProperties", false}},
            true);
        add("manduo_import_asset", "Register a media asset in the open project.",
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
        add("manduo_import_assets", "Batch register multiple media assets in parallel with a single SQLite transaction and per-item error isolation.",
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
        add("manduo_import_canvas", "Import a canvas snapshot. Partial pages cannot refresh the current set. Set bindProjectMedia=true when files are already frozen inside <project>/media/. Supports contextSchemaVersion=1.",
            {{"type", "object"},
             {"properties", {{"snapshot", {{"type", "object"}, {"description", "Canvas snapshot object (see resource manduo://contracts/roughcut/v1/canvas-snapshot.schema.json)."}}}, {"refreshCurrent", {{"type", "boolean"}}}, {"bindProjectMedia", {{"type", "boolean"}}}, {"contextSchemaVersion", {{"type", "integer"}, {"const", 1}}}}},
             {"required", Json::array({"snapshot"})},
             {"additionalProperties", true}},
            false);
        add("manduo_save_as", "Copy the consistent project to a new directory without writing in place.",
            {{"type", "object"},
             {"properties", {{"path", {{"type", "string"}}}}},
             {"required", Json::array({"path"})},
             {"additionalProperties", false}},
            false);
        add("manduo_capabilities", "List compile-time and runtime capabilities and the optional BGXiong motion template workflow.", emptyObjectSchema(), true);
#ifdef MANDUO_MOTION_CARDS
        add("manduo_music","Local music generation. In a run omit params.selection for automatic installed local music. Read rules, discover models, describe and preflight, then generate with a stable requestKey. Bound ACE-Step generation defaults to local planning, preferring installed 0.6B. Omit plannerModel. A missing describe default alone is not a blocker. Check preflight readiness and plannerModel. Never install automatically. For a bound run use sequenceId, runId, cueId, attemptId. Read status, inspect, review each WAV, mix, select, preview and commit in this session before run_finish.",
            manduo::application::musicSchema(),false);
        add("manduo_speech","BGXiong TTS. In a run omit selectionRef and speechModelId to select a compatible installed local model. Design the voice in input.voiceDesign.controlPrompt, mode=voice_design. No automatic download or paid fallback. Read rules, discover models and voices, preflight and quote before submitting an artifact. Use taskId and sha256 to audition. In a run use cueId and attemptId, review, mix and select before preview. Commit with the same session and previewRef before run_finish.",
            manduo::application::speechSchema(),false);
        add("manduo_motion_project",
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
        add("manduo_import_motion_card",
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
        add("manduo_detect_cuts", "Detect hard cuts on an imported asset and persist candidates. Does not write the timeline.",
            {{"type", "object"},
             {"properties", {{"assetVersionId", {{"type", "string"}}}, {"threshold", {{"type", "number"}}}}},
             {"required", Json::array({"assetVersionId"})},
             {"additionalProperties", false}},
            false);
        add("manduo_apply_cuts", "Preview or commit persisted cut candidates as splitClip operations.",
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
        add("manduo_list_analysis", "List persisted analysis rows, optionally filtered by asset and kind.",
            {{"type", "object"},
             {"properties", {{"assetVersionId", {{"type", "string"}}}, {"kind", {{"type", "string"}}}}},
             {"additionalProperties", false}},
            true);
        add("manduo_shot_analysis_start", "Start ordered multi-source shot boundary, representative frame, and audio/rhythm analysis.",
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
        add("manduo_shot_analysis_read", "Read summary or paginated shots, events, audio, or missing items from a shot analysis manifest.",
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
        add("manduo_shot_analysis_revise", "Revise a shot analysis manifest (split_shot, merge_shots, lock_frame, set_label) with optimistic baseRevision.",
            {{"type", "object"},
             {"properties",
              {{"analysisRef", {{"type", "string"}}},
               {"baseRevision", {{"type", "integer"}, {"minimum", 1}}},
               {"requestId", {{"type", "string"}}},
               {"actions", {{"type", "array"}}}}},
             {"required", Json::array({"analysisRef", "baseRevision", "actions"})},
             {"additionalProperties", false}},
            false);
        add("manduo_shot_frames_export", "Export lossless PNG or JPEG frames with orientation correction, exact PTS, and scoped artifactRef.",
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
        add("manduo_run_start", "Start a rough-cut run and bind this session to it.",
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
        add("manduo_run_status", "Read run status. Pass bind true to attach this session to an existing run.",
            {{"type", "object"},
             {"properties",
              {{"runId", {{"type", "string"}}}, {"audioOffset",{{"type","integer"},{"minimum",0}}},{"audioLimit",{{"type","integer"},{"minimum",1},{"maximum",50}}},{"changeOffset",{{"type","integer"},{"minimum",0}}},{"changeLimit",{{"type","integer"},{"minimum",1},{"maximum",256}}},{"afterEventSeq", {{"type", "integer"}}}, {"bind", {{"type", "boolean"}}}}},
             {"required", Json::array({"runId"})},
             {"additionalProperties", false}},
            true);
        add("manduo_run_observe", "Record a non-writing observation. Does not increase the edit revision.",
            {{"type", "object"},
             {"properties", {{"runId", {{"type", "string"}}}, {"observation", observationSchema}}},
             {"required", Json::array({"runId", "observation"})},
             {"additionalProperties", false}},
            false);
        add("manduo_run_stop", "Stop a rough-cut run and keep committed edits.",
            {{"type", "object"},
             {"properties", {{"runId", {{"type", "string"}}}}},
             {"required", Json::array({"runId"})},
             {"additionalProperties", false}},
            false);
        add("manduo_run_finish", "Finish a rough-cut run as completed or failed.",
            {{"type", "object"},
             {"properties", {{"runId", {{"type", "string"}}}, {"failed", {{"type", "boolean"}}}, {"error", {{"type", "string"}}}}},
             {"required", Json::array({"runId"})},
             {"additionalProperties", false}},
            false);
        add("manduo_attach_sfx",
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
        add("manduo_attach_music",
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
        add("manduo_list_assets", "List project assets with stable pagination, filter-bound cursor and offline detection.",
            {{"type", "object"},
             {"properties",
              {{"scope", {{"type", "string"}, {"enum", Json::array({"all", "current", "history"})}}},
               {"query", {{"type", "string"}}},
               {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 200}}},
               {"cursor", {{"type", "string"}}}}}},
            true);
        add("manduo_asset_detail", "Read full layered metadata (intentContext, generationRecord, draft, editor notes, provenance), online status and audio stream table for an asset. Pass sequenceId in a multi-sequence project.",
            {{"type", "object"},
             {"properties", {{"assetVersionId", {{"type", "string"}}}, {"includeAnalysis", {{"type", "boolean"}}}, {"sequenceId", {{"type", "string"}}}}},
             {"required", Json::array({"assetVersionId"})},
             {"additionalProperties", false}},
            true);
        add("manduo_get_episode_context", "Read paginated episode context (summary, script, scenes, characters, slots) or list all contexts (contextId='-', section='list').",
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
        add("manduo_set_asset_intent", "Update editor notes for an asset version with optimistic revision check. Does not overwrite imported intent or observation evidence.",
            {{"type", "object"},
             {"properties", {
                 {"assetVersionId", {{"type", "string"}}},
                 {"expectedRevision", {{"type", "integer"}, {"minimum", 0}}},
                 {"editorNotes", {{"type", "string"}}},{"author",{{"type","string"}}}
             }},
             {"required", Json::array({"assetVersionId", "expectedRevision", "editorNotes"})},
             {"additionalProperties", false}},
            false);
        add("manduo_list_folder", "List importable media files in a local folder with pagination and extension filtering.",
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
        add("manduo_triage_folder", "Zero-hash header-only folder triage: classifies raw clips, delivered edits, long recordings, duplicates, sidecars, clock drift, and computes a targetDurationSec sampling budget.",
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
        add("manduo_list_skills", "List installed editing-skill/v1 packs plus the neutral freeform default.", emptyObjectSchema(), true);
        add("manduo_get_skill", "Load an editing-skill/v1 pack (SKILL.md + profile.json + optional durationPreset). Omit skillId for neutral freeform defaults.",
            {{"type", "object"},
             {"properties", {{"skillId", {{"type", "string"}}}, {"targetDurationSec", {{"type", "number"}}}}}},
            true);
#ifdef MANDUO_HAS_MEDIA
        add("manduo_suggest_reframe", "Estimate a lightweight 16:9 to 9:16 horizontal safe-crop center offset (0..1) without heavy ML dependencies.",
            {{"type", "object"},
             {"properties", {{"assetVersionId", {{"type", "string"}}}, {"path", {{"type", "string"}}}, {"frame", {{"type", "integer"}, {"minimum", 0}}}}}},
            true);
#endif
        add("manduo_open_in_editor", "Open a project in a running Manduo desktop window or launch manduo-app.exe if closed.",
            {{"type", "object"},
             {"properties", {{"projectPath", {{"type", "string"}}}, {"sequenceId", {{"type", "string"}}}, {"launchIfClosed", {{"type", "boolean"}}}}}},
            false);
        add("manduo_inspect_cut", "Inspect a clip or timeline frame for adjacent clips, trim handles, linked tracks and lock state.",
            {{"type", "object"},
             {"properties", {{"sequenceId", {{"type", "string"}}}, {"clipId", {{"type", "string"}}}, {"frame", {{"type", "integer"}}}}}},
            true);
        add("manduo_job_status", "Read status and result of a recorded media/export/analysis job.",
            {{"type", "object"},
             {"properties", {{"jobId", {{"type", "string"}}}}},
             {"required", Json::array({"jobId"})}},
            true);
        add("manduo_job_list", "List recorded jobs in the open project.",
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
        add("manduo_patch_captions", "Atomic cue edits at expectedRevision. Update (default) or delete by stable id or zero-based index. Insert requires begin/end in project frames [begin,end) and text; omit id to generate it. Only supplied fields change. Example patches: [{\"id\":\"cue-1\",\"begin\":20,\"end\":30,\"color\":\"#FFEEDD\"}].",
            {{"type", "object"},
             {"properties",
              {{"skillId", {{"type","string"}}},
               {"sequenceId", {{"type", "string"}}},
               {"expectedRevision", {{"type", "integer"}}},
               {"requestId", {{"type", "string"}}},
               {"patches", {{"type", "array"}, {"minItems",1}, {"items", patchCue}}}}},
             {"required", Json::array({"expectedRevision", "requestId", "patches"})}},
            false);
        add("manduo_plan_decisions", "Translate decisions.schema.json into a real nested-SourceTime EditBatch using exact rational math (no 30s cutoff) with decisionId->clipId bindings and an instance-scoped planRef. Preview and commit link source audio by default. Set pictureOnly=true per decision for a separate mix.",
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
        add("manduo_receipt_detail", "Read a paginated array section or section=full from a receiptRef in the same project, revision and session.",
            {{"type", "object"},
             {"properties",
              {{"receiptRef", {{"type", "string"}}},
               {"section", {{"type", "string"}}},
               {"offset", {{"type", "integer"}, {"minimum", 0}}},
               {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 200}}}}},
             {"required", Json::array({"receiptRef", "section"})},
             {"additionalProperties", false}},
            true);
        add("manduo_job_cancel", "Cancel a pending or running job by jobId.",
            {{"type", "object"},
             {"properties", {{"jobId", {{"type", "string"}}}}},
             {"required", Json::array({"jobId"})}},
            false);
#ifdef MANDUO_HAS_MEDIA
        add("manduo_export_job", "Freeze current sequence revision and source hashes, render to isolated temp file, verify, atomically promote, and re-verify final deliverable.",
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
        add("manduo_verify_delivery", "Independently re-open and decode a delivered MP4 or MOV file (streams, geometry, fps, duration, first/mid/last frames, audio levels, sha256, and dependency manifest).",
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
        add("manduo_quality_check", "Run separated timeline structural scan (gaps, missing media, caption risks) and media signal scan (black/freeze frames, clipping, silence, channel bias).",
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
        add("manduo_read_source_frames", "Extract JPEG/PNG source frames, batch items, or zero-import labeled contact board (view='board' + paths + optional returnInline=true).",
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
        add("manduo_read_source_audio", "Extract a playable WAV clip from a specific source audio stream without changing track selection.",
            {{"type", "object"},
             {"properties",
              {{"assetVersionId", {{"type", "string"}}},
               {"startSec", {{"type", "number"}}},
               {"durationSec", {{"type", "number"}}},
               {"audioStreamIndex", {{"type", "integer"},{"description","Absolute streamIndex from asset detail"}}},
               {"channel",{{"enum",Json::array({"stereo","left","right"})}}}}},
             {"required", Json::array({"assetVersionId"})}},
            true);
        add("manduo_analyze_source_audio", "Analyze source audio waveform, peaks, RMS, silence, speech activity, noise floor, optional BPM beats (includeBeats=true), and long-clip top windows (topWindows).",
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
        add("manduo_review_program_frames", "Render composite program JPEG/PNG frames (and optional contact sheet) keyed by sequence revision.",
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
        add("manduo_review_program_range", "Render a mixed audio/video program review clip for a timeline frame range. Returns both outputPath and artifacts[0].path.",
            {{"type", "object"},
             {"properties",
              {{"sequenceId", {{"type", "string"}}},
               {"beginFrame", {{"type", "integer"}, {"minimum", 0}}},
               {"endFrame", {{"type", "integer"}, {"minimum", 1}}}}},
             {"required", Json::array({"beginFrame", "endFrame"})}},
            true);
        add("manduo_asr_models", "List BGXiong local ASR models, isDefault and canPrepare without loading a model.",
            emptyObjectSchema(), true);
        add("manduo_transcribe_source", "Any2Text ASR. Supply assetVersionId for source analysis, optionally with zero-based audioStreamIndex, channel and seconds. For a read-only timeline draft supply scope, clipId and expectedRevision. The clip selects one audible track and its recorded channel settings. Range requires project frames [beginFrame,endFrame). Retry with retryClipIds from failures. Review returned cues and merge with existing captions via setCaptions before committing.",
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
               {"saveToAnalysis", {{"type", "boolean"}}},
               {"cancelBeforeWrite", {{"type", "boolean"}}}}},
             {"oneOf",Json::array({{{"required",Json::array({"assetVersionId"})}},
                                   {{"required",Json::array({"clipId","scope","expectedRevision"})}}})}},
            false);
        add("manduo_revise_transcript", "T10: Apply manual text/speaker revision to a persisted speech_transcript analysis record while preserving originalText.",
            {{"type", "object"},
             {"properties",
              {{"analysisId", {{"type", "string"}}},
               {"segmentIndex", {{"type", "integer"}, {"minimum", 0}}},
               {"revisedText", {{"type", "string"}}},
               {"speaker", {{"type", "string"}}},
               {"note", {{"type", "string"}}}}},
             {"required", Json::array({"analysisId", "segmentIndex"})}},
            false);
        add("manduo_index_events", "T11: Index continuous-shot visual events (motion peaks, blur, similarity groups) with cache reuse and optional annotation merge.",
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
        add("manduo_search_events", "T11: Search indexed events across assets by query, kind, similarityGroup, and minConfidence.",
            {{"type", "object"},
             {"properties",
              {{"query", {{"type", "string"}}},
               {"assetVersionId", {{"type", "string"}}},
               {"kind", {{"type", "string"}}},
               {"similarityGroup", {{"type", "string"}}},
               {"minConfidence", {{"type", "number"}}},
               {"limit", {{"type", "integer"}, {"minimum", 1}}}}}},
            true);
        add("manduo_precision_edit", "T13: Atomic roll, slip, slide, ripple, or L/J-cut precision edit with track lock, headroom, and link-group enforcement.",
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
        add("manduo_process_clip", "T14/T16: Headless derived clip processing (speed, reverse, freeze, denoise, normalize) with original-asset derivation trace.",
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
        add("manduo_add_transition", "T14: Add dissolve/crossfade transition at cut point with both-sides headroom validation (refuses insufficient headroom without hard-cut fallback).",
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
        add("manduo_music_budget", "T15/H08: Atomic music budget ledger (status, set_budget, reserve, settle, release, mark_unknown, reconcile).",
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
        add("manduo_duck_audio", "Detect active dialogue on the selected stream/channel. Preview or apply a separate music envelope in dB. Set bypass=true to remove it without editing manual gain keys. A managed run requires its own music and speech placements and a same-session previewRef with identical requestId, revision and parameters.",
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
        add("manduo_export_captions", "T17: Export sidecar SRT or VTT captions excluding title cues, with optional range timecode offset.",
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
        add("manduo_set_speed_curve", "Set or clear a non-destructive speed-ramp curve on a clip (keyframes or slow-motion template middle/start/end).",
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
        add("manduo_inspect_visual", "T18: Inspect per-clip visual transforms/color/keyframes and explicitly report missing font or media dependencies.",
            {{"type", "object"},
             {"properties", {{"sequenceId", {{"type", "string"}}}}}},
            true);
#endif

        add("manduo_update_status", "Read program and rule-pack update status. This tool does not install or switch anything.",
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
        add("manduo_edit_history","List committed changes, including zero-based steps and previous locations.",manduo::application::editHistorySchema(),true);
        add("manduo_revert_edit","Preview or commit compensation for a request, step or whole run without rolling back later edits.",manduo::application::revertEditSchema(),false);
        auto packageSchema=pathSchema;
        packageSchema["properties"]["mode"]={{"enum",Json::array({"all","used"})}};
        packageSchema["properties"]["sequenceId"]={{"type","string"},{"minLength",1}};
        packageSchema["properties"]["checkOnly"]={{"type","boolean"}};
        packageSchema["properties"]["expectedRevision"]={{"type","integer"},{"minimum",0}};
        add("manduo_package","Package verified originals at a new path. Default all keeps every sequence and history. "
            "Use mode=used and sequenceId to snapshot that sequence and its descendants without unused assets or undo history. "
            "Set checkOnly=true first to review omittedAssets, missingFonts and issues. Pin expectedRevision when publishing.",
            packageSchema,false);
        add("manduo_collect","Collect originals into this project.",emptyObjectSchema(),false);
        add("manduo_relink","Relink missing or changed original media by content hash under path.",pathSchema,false);
#ifdef MANDUO_HAS_MEDIA
        add("manduo_timeline_exchange","Check or write an original-media timeline package.",manduo::application::timelineExchangeSchema(),false);
        add("manduo_multicam","Align sources, inspect, preview, commit, suggest or switch a camera.",manduo::application::multicamSchema(),false);
        add("manduo_export_snapshot","Render a frozen snapshot with sequence, media and optional output settings.",
            {{"type","object"},{"properties",{{"snapshot",{{"type","object"},{"required",{"sequence","media"}}}},
            {"outputPath",{{"type","string"}}}}},{"required",{"snapshot","outputPath"}},{"additionalProperties",false}},false);
#endif
        static const Json receiptView = Json::parse(receiptViewSchemaText);
        Json filteredTools = Json::array();
        for (auto& tool: tools) {
            const auto n=tool.at("name").get<std::string>();
            if (!toolVisibleInProfile(n, state.profile)) continue;
            if (supportsView(n)) {
                auto& view = tool["inputSchema"]["properties"]["view"];
                view = receiptView;
                view["default"] = compactDefault(n) ? "summary" : "full";
                if (!reference && state.profile != manduo::application::ToolProfile::Full) view.erase("description");
            }
            tool["annotations"]["manduoBatchEdit"]=n=="manduo_preview_edit" || n=="manduo_commit_edit";
            if (!reference && state.profile == manduo::application::ToolProfile::Standard)
                compactStandardTool(tool, n);
            filteredTools.push_back(std::move(tool));
        }
        result = {{"tools", std::move(filteredTools)}};

        return result;
}
[[maybe_unused]] Json unregisteredHandlers(const Json& params, ServerState& state) {
        Json id=nullptr,result;
        const auto name = params.value("name", "");
        auto arguments = params.value("arguments", Json::object());
        if (!arguments.is_object()) return failure(id, -32602, "Unknown tool or unsupported arguments");
        if(supportsView(name) && arguments.contains("view") && arguments["view"]!="summary" && arguments["view"]!="full")
            return failure(id,-32602,"Expected summary or full");
        try {
            auto rejectCall = [&](const Json& error) -> Json {
                return {{"jsonrpc","2.0"},{"id",id},{"result",encodeToolResult(error)}};
            };
            if (!state.allowedDirs.empty() && !pathsAuthorized(arguments, state.allowedDirs))
                return rejectCall({{"ok",false},{"code","directory_not_authorized"},{"message","Path outside authorized directories"}});
            if (arguments.contains("skillId") && (name == "manduo_attach_music" || name == "manduo_patch_captions" ||
                name == "manduo_read_source_frames")) {
                const auto skill = manduo::application::resolveEditingSkillJson(arguments.at("skillId").get<std::string>(), 0, executableDirectory());
                if (!skill.value("ok",false)) return rejectCall(skill);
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
#ifdef MANDUO_CAPTIONS
            if (!state.automaticRun.empty() && state.session && !Runs(state.session->store()).isWritable(state.automaticRun))
                state.closeAutomatic();
            auto target=state.workspaceId;
            if (name!="manduo_open_project" && target.empty() && state.session && state.session->boundRunId())
                target=Runs(state.session->store()).workspaceId(*state.session->boundRunId());
            // A recovery query can target an import from a different window.
            const bool ownImport=name!="manduo_import_status" ||
                (!state.importId.empty() && arguments.contains("importId") && arguments.at("importId")==state.importId &&
                 arguments.contains("workspaceId") && arguments.at("workspaceId")==state.workspaceId);
            const char* source=(state.attaching || !ownImport)?nullptr:(state.shortLived?"CLI":"MCP");
            manduo::workspace::Activity activity(state.session.get(),name,arguments,ensureGui,target,source);
            // Capture the actual result before encoding it. No second parse of
            // large frame/audio responses, and no change to the MCP envelope.
            const auto okCall=[&activity](const Json& body) {
                activity.readResult(body);
                return encodeToolResult(body);
            };
#else
            const auto okCall=encodeToolResult;
#endif
            auto targetId=[&] {
                auto session=requireSession(state);
                const auto requested=arguments.value("sequenceId",session->boundSequenceId().value_or(""));
                if (session->boundSequenceId() && requested!=*session->boundSequenceId())
                    throw std::runtime_error("当前任务已绑定其他序列");
                return session->store().resolveSequence(requested);
            };
            if (name=="manduo_sequence") {
                auto session=requireSession(state);
                if(session->boundRunId() && arguments.value("action","")!="list") result=managedBlock(*session,"","",false);
                else result=okCall(session->store().manageSequence(arguments));
            } else if(name=="manduo_edit_history" || name=="manduo_revert_edit") {
                auto session=requireSession(state);
                if(name=="manduo_edit_history") {
                    auto directed=arguments;
                    directed["sequenceId"]=targetId();
                    result=okCall(manduo::application::editHistory(session->store(),directed));
                }
                else if(session->boundRunId()) result=managedBlock(*session,"","",false);
                else result=okCall(manduo::application::revertEdit(session->store(),arguments));
            } else if (name=="manduo_package" || name=="manduo_collect" || name=="manduo_relink") {
                auto session=requireSession(state);
                if (auto blocked=managedBlock(*session,"","",false);blocked.is_object()) return {{"id",id},{"jsonrpc","2.0"},{"result",blocked}};
                if (name=="manduo_collect") {
                    if(!arguments.empty()) return failure(id,-32602,"Expected empty arguments");
                    result=okCall({{"ok",true},{"collected",session->store().collectMedia()}});
                } else if (name=="manduo_package") {
                    for (const auto& [key,value]:arguments.items())
                        if (key!="path" && key!="mode" && key!="sequenceId" && key!="checkOnly" && key!="expectedRevision")
                            return failure(id,-32602,"Unknown package argument");
                    const auto mode=arguments.value("mode","all");
                    const auto selected=arguments.value("sequenceId","");
                    if (arguments.value("path","").empty() || (mode!="all" && mode!="used") ||
                        (mode=="used")!=!selected.empty() || (arguments.contains("expectedRevision") &&
                        (!arguments["expectedRevision"].is_number_integer() || arguments["expectedRevision"]<0)))
                        return failure(id,-32602,"Expected path, mode all or used, and sequenceId for used only");
                    std::function<bool(const std::string&)> fontCheck;
#ifdef MANDUO_CAPTIONS
                    ensureGui();
                    fontCheck=[names=QFontDatabase::families()](const std::string& font) {
                        return names.contains(QString::fromStdString(font),Qt::CaseInsensitive);
                    };
#endif
                    auto report=session->store().packageSnapshot(manduo::pathFromUtf8(arguments.at("path").get<std::string>()),
                        selected,arguments.value("checkOnly",false),&state.cancelled,fontCheck,
                        arguments.value("expectedRevision",int64_t{-1}));
                    report.erase("media");
                    result=okCall(report);
                } else {
                    if(arguments.size()!=1 || !arguments.contains("path") || !arguments["path"].is_string() || arguments["path"]=="")
                        return failure(id,-32602,"Expected a path");
                    const auto path=manduo::pathFromUtf8(arguments.at("path").get<std::string>());
                    result=okCall({{"ok",true},{"relinked",session->store().relinkByHash(path)}});
                }
#ifdef MANDUO_HAS_MEDIA
            } else if (name=="manduo_timeline_exchange") {
                auto session=requireSession(state);
                if(session->boundRunId()) result=managedBlock(*session,"","",false);
                else {
                    if (arguments.value("preRender",false) && !arguments.value("preview",false))
                        ensureGuiForCaptions(session->store().renderSequence(targetId()));
                    result=okCall(manduo::application::timelineExchange(session->store(),arguments,&state.cancelled));
                }
            } else if (name=="manduo_multicam") {
                auto session=requireSession(state);
                auto action=arguments.value("action","");
                auto directed=arguments;
                directed["sequenceId"]=targetId();
                auto blocked=managedBlock(*session,arguments.value("runId",""),directed.at("sequenceId").get<std::string>(),true);
                if ((action=="commit" || action=="switch") && blocked.is_object()) result=blocked;
                else result=okCall(manduo::application::multicam(session->store(),directed,&state.cancelled));
            } else if (name=="manduo_export_snapshot") {
                if(state.session && state.session->boundRunId()) result=managedBlock(*state.session,"","",false);
                else if(arguments.size()!=2 || !arguments.contains("snapshot") || !arguments.contains("outputPath"))
                    return failure(id,-32602,"Expected snapshot and outputPath");
                else result=okCall(exportSnapshot(arguments.at("snapshot"),arguments.at("outputPath").get<std::string>()));
#endif
            } else if (name == statusTool) {
                if (!arguments.empty()) return failure(id, -32602, "Unknown tool or unsupported arguments");
                Json status = {{"serverId", serverId}, {"transport", "stdio"}, {"scope", "connection-discovery"},
                               {"projectTools", true}, {"guideUri", guideUri}, {"motionTemplates", motionCapabilities()}};
                if (state.session) {
                    status["projectId"] = state.session->projectId();
                    status["path"] = manduo::pathToUtf8(state.session->root());
                    status["revision"] = state.session->store().currentRevision();
                    if (state.session->boundRunId()) status["runId"] = *state.session->boundRunId();
                }
                result = okCall(status);
#ifdef MANDUO_CAPTIONS
            } else if (name == "manduo_list_workspaces") {
                if (!arguments.empty()) return failure(id,-32602,"Expected empty arguments");
                ensureGui();
                result=okCall(manduo::workspace::list());
            } else if (name == "manduo_begin_editing") {
                const bool cancel=arguments.value("cancel",false);
                if (arguments.size()!=arguments.count("workspaceId")+arguments.count("cancel")+arguments.count("importId") ||
                    (arguments.contains("workspaceId") && (!arguments.at("workspaceId").is_string() || arguments.at("workspaceId")=="")) ||
                    (cancel && (!arguments.contains("workspaceId") || !arguments.contains("importId") ||
                                !arguments.at("importId").is_string() || arguments.at("importId")=="")) ||
                    (!cancel && arguments.contains("importId")))
                    return failure(id,-32602,"Pass workspaceId or, to cancel, workspaceId and importId");
                ensureGui();
                auto target=QString::fromStdString(arguments.value("workspaceId",""));
                if (target.isEmpty()) {
                    const auto ids=manduo::workspace::windows();
                    if (ids.size()==1) target=ids.front();
                }
                if (target.isEmpty()) {
                    auto choices=manduo::workspace::list();
                    choices["ok"]=false;
                    choices["code"]="workspace_selection_required";
                    result=okCall(choices);
                } else {
                    auto peer=cancel || state.shortLived ? nullptr : std::make_unique<QLocalSocket>();
                    auto reply=manduo::workspace::call(target,{{"action","prepareEditing"},{"cancel",cancel},
                        {"importId",arguments.value("importId","")},{"detached",state.shortLived}},2000,peer.get());
                    if (reply.value("ok",false) && !cancel) {
                        state.preparation=std::move(peer);
                        reply["nextAction"]="Use workspaceId and importId for directory import, or start a visual run on the existing project. Cancel preparation with both IDs if abandoning.";
                    }
                    result=okCall(reply);
                }
            } else if (name == "manduo_import_status") {
                if (arguments.size()!=2 || !arguments.contains("workspaceId") || !arguments.at("workspaceId").is_string() ||
                    !arguments.contains("importId") || !arguments.at("importId").is_string() || arguments.at("importId")=="")
                    return failure(id,-32602,"Pass workspaceId and importId");
                ensureGui();
                result=okCall(manduo::workspace::call(QString::fromStdString(arguments.at("workspaceId").get<std::string>()),
                        {{"action","importStatus"},{"importId",arguments.at("importId")}},2000));
            } else if (name == "manduo_import_directory") {
                if (arguments.size()!=2+arguments.count("importId") ||
                    (arguments.contains("importId") && (!arguments.at("importId").is_string() || arguments.at("importId")=="")) || !arguments.contains("workspaceId") || !arguments.at("workspaceId").is_string()
                    || !arguments.contains("directory") || !arguments.at("directory").is_string())
                    return failure(id,-32602,"Pass workspaceId and directory strings");
                if (state.session && state.session->boundRunId()) {
                    result=managedBlock(*state.session,"","",false);
                } else {
                    ensureGui();
                    auto reply=manduo::workspace::call(QString::fromStdString(arguments.at("workspaceId").get<std::string>()),
                                  {{"action","directory"},{"directory",arguments.at("directory")},{"importId",arguments.value("importId","")}},600000);
                    if (reply.value("ok",false)) {
                        auto next=SessionRegistry::instance().openExisting(manduo::pathFromUtf8(reply.at("path").get<std::string>()));
                        if (next->projectId()!=reply.at("projectId").get<std::string>()) throw std::runtime_error("workspace project changed");
                        state.clearProgramCache();
                        state.leaveWorkspace();
                        state.session=std::move(next);
                        state.workspaceId=reply.at("workspaceId").get<std::string>();
                        state.importId=reply.at("importId").get<std::string>();
                        const auto ref=directoryIdentity(false);
                        reply["runStart"]={{"sequenceId",reply.at("sequenceId")},{"workspaceId",state.workspaceId},
                            {"importId",state.importId},{"skillId",ref.skillId},{"skillVersion",ref.version},{"skillDigest",ref.digest}};
                        reply["nextAction"]="Call manduo_run_start with runStart, then observe, preview and commit one independent shot at a time. Keep linked media together.";
                        state.session->clearRunBinding();
                        reply["sequences"]=state.session->store().sequenceIds();
                    }
                    result=okCall(reply);
                }
#endif
            } else if (name == "manduo_create_project") {
                manduo::Rational rate{25, 1};
                if (arguments.contains("frameRate") && arguments["frameRate"].is_object()) {
                    const auto& fr = arguments["frameRate"];
                    const int64_t n = fr.value("num", int64_t{25});
                    const int64_t d = fr.value("den", int64_t{1});
                    if (n > 0 && d > 0) rate = {n, d};
                } else if (arguments.contains("fpsNum") && arguments["fpsNum"].is_number_integer()) {
                    const int64_t n = arguments["fpsNum"].get<int64_t>();
                    const int64_t d = arguments.value("fpsDen", int64_t{1});
                    if (n > 0 && d > 0) rate = {n, d};
                } else if (arguments.contains("fps") && arguments["fps"].is_number()) {
                    const double f = arguments["fps"].get<double>();
                    if (std::abs(f - 23.976) < 0.01) rate = {24000, 1001};
                    else if (std::abs(f - 29.97) < 0.01) rate = {30000, 1001};
                    else if (std::abs(f - 59.94) < 0.01) rate = {60000, 1001};
                    else if (f > 0.0) rate = {std::max<int64_t>(1, static_cast<int64_t>(std::llround(f))), 1};
                }
                const int width = arguments.value("width", 1920);
                const int height = arguments.value("height", 1080);
                state.clearProgramCache();
                state.leaveWorkspace();
                state.session = SessionRegistry::instance().create(
                    manduo::pathFromUtf8(arguments.at("path").get<std::string>()), arguments.at("projectId").get<std::string>(),
                    arguments.value("name", "Untitled"), rate, width, height);
                state.session->clearRunBinding();
                result = okCall({{"ok", true},
                                 {"projectId", state.session->projectId()},
                                 {"path", manduo::pathToUtf8(state.session->root())},
                                 {"revision", state.session->store().currentRevision()},
                                 {"frameRate", {{"num", rate.num}, {"den", rate.den}}},
                                 {"width", width},
                                 {"height", height},
                                 {"sequences", state.session->store().sequenceIds()}});
            } else if (name == "manduo_run_start") {
                auto& session = requireSession(state);
                manduo::application::RoughCutSkillRef skill;
                skill.skillId = arguments.at("skillId").get<std::string>();
                skill.version = arguments.at("skillVersion").get<std::string>();
                skill.digest = arguments.at("skillDigest").get<std::string>();
                std::optional<std::string> host;
                if (arguments.contains("hostTaskId")) host = arguments.at("hostTaskId").get<std::string>();
                result=okCall(startSessionRun(state,arguments,skill,host,false));
            } else if (name == "manduo_run_status") {
                auto& session = requireSession(state);
                manduo::application::RoughCutRun run(session->store());
                const auto rid=arguments.at("runId").get<std::string>();
                const int offset=arguments.value("changeOffset",0),limit=arguments.value("changeLimit",128);
                if (offset<0 || limit<1 || limit>256) return failure(id,-32602,"Invalid change page");
                auto status = run.status(rid, arguments.value("afterEventSeq", int64_t{}),offset,limit);
                if (status.value("ok",false) && !run.workspaceId(rid).empty()) {
                    status["workspaceId"]=run.workspaceId(rid);
                    if (arguments.value("bind",false)) confirmRun(state,rid,false);
                }
                if (arguments.value("bind", false) && status.value("ok", false)) {
                    const auto& snap = status.at("run");
                    if (snap.value("projectId", "") == session->projectId())
                        session->bindRun(snap.value("sequenceId", ""), snap.value("runId", ""));
                }
                if(status.value("ok",false)) {
                    auto page=run.audioPage(rid,std::max(0,arguments.value("audioOffset",0)),std::clamp(arguments.value("audioLimit",10),1,50));
                    if(!page["items"].empty() || arguments.contains("audioOffset"))status["audioLinks"]=std::move(page);
                }
                result = okCall(status);
            } else if (name == "manduo_run_observe") {
                auto& store = requireSession(state)->store();
                const auto before = store.currentRevision();
                manduo::application::RoughCutRun run(store);
                const auto observedId=arguments.at("runId").get<std::string>();
                if (!run.workspaceId(observedId).empty()) confirmRun(state,observedId,true);
                auto observed = run.observe(arguments.at("runId").get<std::string>(), arguments.at("observation"));
                observed["revisionUnchanged"] = store.currentRevision() == before;
                result = okCall(observed);
            } else if (name == "manduo_run_stop") {
                auto& session = requireSession(state);
                auto& store = session->store();
                const auto runId = arguments.at("runId").get<std::string>();
                manduo::application::RoughCutRun run(store);
                auto res = run.stop(runId);
#ifdef MANDUO_MOTION_CARDS
                if(res.value("ok",false) && !res.value("idempotent",false)) {
                    auto requested=manduo::application::audio::cancelRun(store,runId);
                    if(!requested.empty())res["audioCancellation"]=std::move(requested);
                }
#endif
                if (res.value("ok", false) && session->boundRunId() && *session->boundRunId() == runId) {
                    session->clearRunBinding();
                }
                result = okCall(res);
            } else if (name == "manduo_run_finish") {
                auto& session = requireSession(state);
                auto& store = session->store();
                const auto runId = arguments.at("runId").get<std::string>();
                manduo::application::RoughCutRun run(store);
                if (!arguments.value("failed",false) && run.isWritable(runId) && !run.workspaceId(runId).empty())
                    confirmRun(state,runId,true);
                auto res = run.finish(runId, arguments.value("failed", false),
                                      arguments.value("error", ""));
                if (res.value("ok", false) && session->boundRunId() && *session->boundRunId() == runId) {
                    session->clearRunBinding();
                }
                result = okCall(res);
            } else if (name == "manduo_undo" || name == "manduo_redo") {
                auto& session = requireSession(state);
                if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                    result = blocked;
                } else if (arguments.value("undoToken", std::string{}).empty()) {
                    result = okCall({{"ok", false}, {"code", "invalid_arguments"}, {"message", "undoToken is required"}});
                } else {
                    const auto token = arguments.at("undoToken").get<std::string>();
                    const auto requestId = arguments.at("requestId").get<std::string>();
                    result = okCall(commitOut((name == "manduo_undo") ? session->store().undo(token, requestId)
                                                                       : session->store().redo(token, requestId)));
                }
            } else if (name == "manduo_motion_changes") {
                auto& store = requireSession(state)->store();
                result = okCall(manduo::application::readMotionChanges(store, arguments));
            } else if (name == "manduo_motion_changes_ack") {
                auto& store = requireSession(state)->store();
                if (!arguments.contains("cursor") || !arguments.at("cursor").is_number_integer())
                    return failure(id, -32602, "cursor is required");
                result = okCall(manduo::application::ackMotionChanges(store, arguments.at("cursor").get<int64_t>(),
                                                                      arguments.value("consumer", "host")));
            } else if (name == "manduo_search") {
                auto& store = requireSession(state)->store();
                manduo::project::SearchQuery q;
                q.text = arguments.at("text").get<std::string>();
                if (arguments.contains("scope")) q.scope = arguments["scope"].get<std::string>();
                if (arguments.contains("limit")) q.limit = arguments["limit"].get<int>();
                const bool includeSnippets = arguments.value("includeSnippets", false);
                Json hits = Json::array();
                for (const auto& hit : store.search(q)) {
                    Json row = {{"assetVersionId", hit.assetVersionId}, {"alias", hit.alias}, {"fields", hit.fields},{"shotIndex",hit.shotIndex}};
                    if (includeSnippets) {
                        if (const auto rec = store.getAsset(hit.assetVersionId)) {
                            if (!rec->promptPreview.empty()) row["snippet"] = rec->promptPreview;
                            else if (rec->editorNotes && !rec->editorNotes->empty())
                                row["snippet"] = manduo::project::utf8PreviewCodePoints(*rec->editorNotes, 80);
                            else if (rec->intent && !rec->intent->empty())
                                row["snippet"] = manduo::project::utf8PreviewCodePoints(*rec->intent, 80);
                        }
                    }
                    hits.push_back(std::move(row));
                }
                result = okCall({{"ok", true}, {"hits", hits}});
            } else if (name == "manduo_import_asset") {
                auto& session = requireSession(state);
                if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                    result = blocked;
                } else {
                    manduo::project::AssetVersionRecord rec;
                    rec.assetVersionId = arguments.at("assetVersionId").get<std::string>();
                    rec.isCurrent = true;
                    rec.alias = arguments.at("alias").get<std::string>();
                    rec.originalPath = manduo::pathToUtf8(std::filesystem::absolute(manduo::pathFromUtf8(arguments.at("mediaPath").get<std::string>())));
                    rec.mediaObjectId = "media-" + rec.assetVersionId;
                    if(arguments.contains("mood")) rec.mood=arguments.at("mood").get<std::string>();
                    if(arguments.contains("characters")) rec.characters=arguments.at("characters").get<std::string>();
                    if(arguments.contains("prompt")) rec.prompt=arguments.at("prompt").get<std::string>();
                    if(arguments.contains("sourceNodeId")) rec.sourceNodeId=arguments.at("sourceNodeId").get<std::string>();
                    if(arguments.contains("isCurrent")) rec.isCurrent=arguments.at("isCurrent").get<bool>();
                    const auto inputPath=manduo::pathFromUtf8(*rec.originalPath);
                    if(std::filesystem::is_regular_file(inputPath)) rec.byteSize=static_cast<int64_t>(std::filesystem::file_size(inputPath));
                    if (arguments.contains("keywords")) rec.keywords = arguments["keywords"].get<std::string>();
                    if (arguments.contains("intent")) rec.intent = arguments["intent"].get<std::string>();
#ifdef MANDUO_HAS_MEDIA
                    {
                        const auto p = std::filesystem::u8path(*rec.originalPath);
                        const auto info = manduo::media::probeLocal(p, session->store().loadSequence(targetId()).frameRate);
                        if (info.video || info.audio || info.still) {
                            rec.sourceIdentity=manduo::project::sourceIdentity(info,p);
                            rec.timeBase = info.timeBase;
                            rec.durationTicks = info.duration > 0 ? info.duration : info.frames;
                            if (info.width > 0) rec.width = info.width;
                            if (info.height > 0) rec.height = info.height;
                            rec.hasAudio = info.audio;
                            if (info.sampleRate > 0) rec.sampleRate = info.sampleRate;
                            if (info.channels > 0) rec.channels = info.channels;
                            rec.kind = info.still ? manduo::project::MediaKind::Image
                                                  : (info.video ? manduo::project::MediaKind::Video : manduo::project::MediaKind::Audio);
                        }
                    }
#endif
                    session->store().upsertAsset(rec);
#ifdef MANDUO_CAPTIONS
                    activity.imported(rec.assetVersionId);
#endif
                    result = okCall({{"ok", true}, {"assetVersionId", rec.assetVersionId},
                                     {"online", std::filesystem::is_regular_file(std::filesystem::u8path(*rec.originalPath))}});
                }
            } else if (name == "manduo_import_assets") {
                auto& session = requireSession(state);
                if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                    result = blocked;
                } else if (!arguments.contains("items") || !arguments["items"].is_array()) {
                    result = okCall(withNext({{"ok", false}, {"code", "invalid_argument"}, {"message", "items must be an array"}}));
                } else {
                    const auto& itemsJson = arguments["items"];
                    const size_t n = itemsJson.size();
                    struct ImportTaskResult {
                        bool ok{false};
                        bool online{false};
                        std::string assetVersionId;
                        std::string code;
                        std::string error;
                        manduo::project::AssetVersionRecord rec;
                    };
                    std::vector<ImportTaskResult> results(n);
                    const manduo::Rational projRate=session->store().loadSequence(targetId()).frameRate;
                    const int defaultThreads = std::clamp<int>(static_cast<int>(std::thread::hardware_concurrency()), 2, 8);
                    const int maxConc = std::clamp(arguments.value("maxConcurrency", defaultThreads), 1, 8);
                    const size_t workerCount = std::min<size_t>(n, static_cast<size_t>(maxConc));
                    std::atomic<size_t> nextIdx{0};
                    auto workerFn = [&]() {
                        while (true) {
                            const size_t i = nextIdx.fetch_add(1);
                            if (i >= n) break;
                            auto& r = results[i];
                            const auto& item = itemsJson[i];
                            if (!item.is_object() || !item.contains("assetVersionId") || !item.contains("alias") || !item.contains("mediaPath")) {
                                r.code = "invalid_item";
                                r.error = "each item requires assetVersionId, alias, and mediaPath";
                                continue;
                            }
                            try {
                                r.assetVersionId = item.at("assetVersionId").get<std::string>();
                                r.rec.assetVersionId = r.assetVersionId;
                                r.rec.isCurrent = true;
                                r.rec.alias = item.at("alias").get<std::string>();
                                const auto rawPath = std::filesystem::u8path(item.at("mediaPath").get<std::string>());
                                const auto absPath = std::filesystem::absolute(rawPath);
                                r.rec.originalPath = manduo::pathToUtf8(absPath);
                                r.rec.mediaObjectId = "media-" + r.rec.assetVersionId;
                                if (item.contains("keywords") && item["keywords"].is_string()) r.rec.keywords = item["keywords"].get<std::string>();
                                if (item.contains("intent") && item["intent"].is_string()) r.rec.intent = item["intent"].get<std::string>();
                                std::error_code ec;
                                r.online = std::filesystem::is_regular_file(absPath, ec);
                                if (!r.online) {
                                    r.code = "media_not_found";
                                    r.error = "mediaPath does not exist: " + *r.rec.originalPath;
                                    continue;
                                }
#ifdef MANDUO_HAS_MEDIA
                                const auto info = manduo::media::probeLocal(absPath, projRate);
                                if (info.video || info.audio || info.still) {
                                    r.rec.sourceIdentity=manduo::project::sourceIdentity(info,absPath);
                                    r.rec.timeBase = info.timeBase;
                                    r.rec.durationTicks = info.duration > 0 ? info.duration : info.frames;
                                    if (info.width > 0) r.rec.width = info.width;
                                    if (info.height > 0) r.rec.height = info.height;
                                    r.rec.hasAudio = info.audio;
                                    if (info.sampleRate > 0) r.rec.sampleRate = info.sampleRate;
                                    if (info.channels > 0) r.rec.channels = info.channels;
                                    r.rec.kind = info.still ? manduo::project::MediaKind::Image
                                                            : (info.video ? manduo::project::MediaKind::Video : manduo::project::MediaKind::Audio);
                                }
#endif
                                r.ok = true;
                            } catch (const std::exception& ex) {
                                r.ok = false;
                                r.code = "import_error";
                                r.error = ex.what();
                            }
                        }
                    };
                    std::vector<std::thread> threads;
                    threads.reserve(workerCount);
                    for (size_t w = 0; w < workerCount; ++w) threads.emplace_back(workerFn);
                    for (auto& t : threads) t.join();
                    std::vector<manduo::project::AssetVersionRecord> validRecords;
                    validRecords.reserve(n);
                    for (const auto& r : results) {
                        if (r.ok) validRecords.push_back(r.rec);
                    }
                    if (!validRecords.empty()) {
                        session->store().upsertAssets(validRecords);
#ifdef MANDUO_CAPTIONS
                        for (const auto& rec : validRecords) activity.imported(rec.assetVersionId);
#endif
                    }
                    Json outItems = Json::array();
                    size_t importedCount = 0, failedCount = 0;
                    for (const auto& r : results) {
                        if (r.ok) {
                            ++importedCount;
                            outItems.push_back({{"assetVersionId", r.assetVersionId},
                                                {"ok", true},
                                                {"online", r.online},
                                                {"kind", r.rec.kindName()},
                                                {"width", r.rec.width},
                                                {"height", r.rec.height},
                                                {"durationTicks", r.rec.durationTicks}});
                        } else {
                            ++failedCount;
                            outItems.push_back({{"assetVersionId", r.assetVersionId},
                                                {"ok", false},
                                                {"online", false},
                                                {"code", r.code},
                                                {"error", r.error}});
                        }
                    }
                    result = okCall({{"ok", failedCount == 0},
                                     {"totalCount", n},
                                     {"importedCount", importedCount},
                                     {"failedCount", failedCount},
                                     {"items", std::move(outItems)}});
                }
            } else if (name == "manduo_import_canvas") {
                auto& session = requireSession(state);
                if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                    result = blocked;
                } else {
                    auto snapshot = arguments.at("snapshot");
                    const bool refresh = arguments.value("refreshCurrent", false);
                    const bool bindProjectMedia = arguments.value("bindProjectMedia", false);
                    const bool partial = snapshot.value("partial", false) ||
                                         (snapshot.contains("nextPageToken") && snapshot["nextPageToken"].is_string() &&
                                          !snapshot["nextPageToken"].get<std::string>().empty()) ||
                                         (snapshot.contains("page") && snapshot["page"].is_number_integer() && snapshot["page"].get<int>() > 0);
                    if (arguments.contains("contextSchemaVersion") &&
                        (!arguments["contextSchemaVersion"].is_number_integer() || arguments["contextSchemaVersion"].get<int>() != 1)) {
                        result = okCall(withNext({{"ok", false}, {"code", "unsupported_context_schema_version"}, {"message", "Only contextSchemaVersion=1 is supported"}}));
                    } else if (refresh && partial) {
                        result = okCall(withNext({{"ok", false},
                                                  {"code", "partial_snapshot_cannot_refresh"},
                                                  {"message", "a partial story page cannot refresh the whole current set"}}));
                    } else if (bindProjectMedia) {
                        if (refresh) {
                            result = okCall(withNext({{"ok", false},
                                                      {"code", "bind_project_media_cannot_refresh"},
                                                      {"message", "bindProjectMedia only supports partial isolated project imports"}}));
                        } else {
                            // Validate every relativeMediaPath resolves strictly inside <projectRoot>/media/.
                            std::error_code ec;
                            const auto projectRoot = std::filesystem::weakly_canonical(session->store().root(), ec);
                            const auto mediaRoot = std::filesystem::weakly_canonical(projectRoot / "media", ec);
                            bool valid = !ec && mediaRoot == projectRoot / "media" &&
                                         snapshot.contains("versions") && snapshot["versions"].is_array();
                            std::unordered_map<std::string, manduo::project::LiveMediaBinding> bindings;
                            if (valid) {
                                for (auto& v : snapshot["versions"]) {
                                    const std::string vid = v.value("assetVersionId", v.value("id", std::string{}));
                                    const std::string rel = v.value("relativeMediaPath", std::string{});
                                    const auto path = manduo::pathFromUtf8(rel);
                                    if (vid.empty() || rel.empty() || path.has_root_path() ||
                                        rel.find("..") != std::string::npos || rel.find(':') != std::string::npos ||
                                        rel.find('\0') != std::string::npos) {
                                        valid = false;
                                        break;
                                    }
                                    const auto resolved = std::filesystem::weakly_canonical(projectRoot / path, ec);
                                    const auto under = resolved.lexically_relative(mediaRoot);
                                    if (ec || under.empty() || *under.begin() == ".." ||
                                        !std::filesystem::is_regular_file(resolved, ec)) {
                                        valid = false;
                                        break;
                                    }
                                    manduo::project::LiveMediaBinding b;
                                    b.relativePath = rel;
                                    b.originalPath = manduo::pathToUtf8(resolved);
                                    // Only read the checked local file, never an external mediaPath hint.
                                    v["mediaPath"] = b.originalPath;
                                    b.byteSize = static_cast<int64_t>(std::filesystem::file_size(resolved, ec));
                                    if (ec) { valid = false; break; }
                                    b.sha256 = manduo::project::sha256File(resolved);
                                    b.available = true;
                                    if (!bindings.emplace(vid, std::move(b)).second) { valid = false; break; }
                                }
                            }
                            if (!valid) {
                                result = okCall(withNext({{"ok", false},
                                                          {"code", "invalid_project_media_binding"},
                                                          {"message", "expected unique assets and regular files under project media/"}}));
                            } else {
                                auto report = session->store().importCanvasReport(snapshot, false, &bindings, true);
#ifdef MANDUO_CAPTIONS
                                if (report.value("ok",false)) activity.canvas(snapshot);
#endif
                                report["boundProjectMedia"] = true;
                                result = okCall(report);
                            }
                        }
                    } else {
                        auto report=session->store().importCanvasReport(snapshot, refresh);
#ifdef MANDUO_CAPTIONS
                        if (report.value("ok",false)) activity.canvas(snapshot);
#endif
                        result = okCall(report);
                    }
                }
            } else if (name == "manduo_save_as") {
                auto& session = requireSession(state);
                if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                    result = blocked;
                } else {
                    const auto dest = arguments.at("path").get<std::string>();
                    const auto original = manduo::pathToUtf8(session->store().root());
                    const auto rev = session->store().currentRevision();
                    session->store().saveAs(manduo::pathFromUtf8(dest));
                    result = okCall({{"ok", true},
                                     {"originalPath", original},
                                     {"originalRevision", rev},
                                     {"originalRevisionAfter",session->store().currentRevision()},
                                     {"originalUnchanged",session->store().currentRevision()==rev},
                                     {"destination", manduo::pathToUtf8(std::filesystem::absolute(manduo::pathFromUtf8(dest)))}});
                }
            } else if (name == "manduo_capabilities") {
#ifdef MANDUO_HAS_MEDIA
                const bool compiledMedia = true;
                std::string runtimeMedia = "error";
                std::string runtimeDetail;
                std::string mltPrefixStr;
                try {
                    manduo::media::Engine probeEngine;
                    mltPrefixStr = manduo::pathToUtf8(manduo::media::defaultMltPrefix());
                    if (probeEngine.ok()) {
                        runtimeMedia = "ready";
                    } else {
                        runtimeDetail = probeEngine.error();
                    }
                } catch (const std::exception& ex) {
                    runtimeDetail = ex.what();
                }
#else
                const bool compiledMedia = false;
                std::string runtimeMedia = "absent";
                std::string runtimeDetail = "built without MANDUO_HAS_MEDIA";
                std::string mltPrefixStr;
#endif
                Json runtimeObj = {{"media", runtimeMedia}, {"decoder", compiledMedia ? "avformat" : "none"}};
                if (!mltPrefixStr.empty()) runtimeObj["mltPrefix"] = mltPrefixStr;
                if (!runtimeDetail.empty()) runtimeObj["detail"] = runtimeDetail;
                const auto catalog=operationCatalog(state);
                Json ids=Json::array();
                for(const auto& [op,entry]:catalog.operations) ids.push_back(op);
                result = okCall({{"ok", true},
                                 {"toolIds",ids},
                                 {"serverId", serverId},
                                 {"sameStoreAsCli", true},
                                 {"motionTemplates", motionCapabilities()},
                                 {"compile", {{"media", compiledMedia}, {"speedRamp", true}, {"batchImport", true}, {"hwAccelExport", compiledMedia}, {"asyncExport", compiledMedia}, {"asyncShotAnalysis", compiledMedia && asyncShotAnalysis}, {"programEngineCache", compiledMedia}}},
                                 {"runtime", runtimeObj},
                                 {"mediaEngine", compiledMedia ? "mlt-ffmpeg" : "absent"},
                                 {"editCommands", Json::array({"split", "ripple_delete", "overwrite", "insert", "move", "trim", "slip", "slide", "disable", "lock_track"})},
                                 {"inventory", Json::array({"list_assets", "asset_detail", "list_folder"})},
                                 {"mediaRead", compiledMedia ? Json::array({"read_source_frames", "read_source_audio", "analyze_source_audio"}) : Json::array()},
                                 {"review", compiledMedia ? Json::array({"inspect_cut", "review_program_frames", "review_program_range"}) : Json::array({"inspect_cut"})},
                                 {"jobs", Json::array({"job_status", "job_list", "job_cancel"})},
                    {"delivery", compiledMedia ? Json::array({"export_job", "verify_delivery", "quality_check", "timeline_exchange"}) : Json::array()},
                    {"captions", compiledMedia ? Json::array({"setCaptions", "patch_captions", "export_captions"}) : Json::array({"setCaptions", "patch_captions"})},
                    {"planning", Json::array({"plan_decisions"})},
                    {"analysis", compiledMedia ? Json::array({"transcribe_source", "revise_transcript", "index_events", "search_events"}) : Json::array()},
                    {"finishing", compiledMedia ? Json::array({"precision_edit", "process_clip", "music_budget", "duck_audio", "inspect_visual"}) : Json::array()},
                                 {"observations", compiledMedia
                                     ? Json::array({"dump_sequence", "search", "status", "detect_cuts", "list_analysis", "run_status", "update_status"})
                                     : Json::array({"dump_sequence", "search", "status", "run_status", "update_status"})},
#ifdef MANDUO_MOTION_CARDS
                                 {"audio",Json::array({"music","speech"})},
#endif
                                 {"roughCut", Json::array({"run_start", "run_status", "run_observe", "run_stop", "run_finish", "attach_music", "attach_sfx"})},
                                 {"cutWriteback", compiledMedia ? Json::array({"detect_cuts", "apply_cuts_preview", "apply_cuts_commit"})
                                                                : Json::array()}});
#ifdef MANDUO_MOTION_CARDS
            } else if (name=="manduo_speech" || name=="manduo_music") {
                auto session=requireSession(state);
                auto body=name=="manduo_music"?manduo::application::musicCreator(*session,arguments,state.cancelled)
                                                :manduo::application::speechAttach(*session,arguments,state.cancelled);
                Json resource;
                if(body.contains("_resource")) {
                    resource=std::move(body["_resource"]);
                    body.erase("_resource");
                }
                result=okCall(body);
                result["structuredContent"]=body;
                if(resource.is_object())result["content"].push_back({{"type","resource"},{"resource",std::move(resource)}});
            } else if (name == "manduo_motion_project") {
                auto& session = requireSession(state);
                const auto action = arguments.value("action", "");
                const bool edit = action=="local.place" || action=="local.autoPlan" || action=="local.autoPlace" || (manduo::MotionProjectClient::isAllowedHostAction(action)
                                  && !manduo::MotionProjectClient::readOnlyAction(action));
                if (auto blocked = managedBlock(*session, "", "", false); edit && blocked.is_object())
                    result = blocked;
                else {
                    auto directed=arguments;
                    if (session->boundSequenceId() && (action=="local.media" || action=="local.references" || action=="capabilities"))
                        directed["sequenceId"]=targetId();
                    result=okCall(manduo::MotionProjectClient::request(session->store(),directed));
                }
            } else if (name == "manduo_import_motion_card") {
                auto& session = requireSession(state);
                if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                    result = blocked;
                } else {
                    try {
                        result = okCall(manduo::application::importMotionCard(session->store(), arguments));
                    } catch (const std::exception& ex) {
                        const std::string message(ex.what());
                        const std::string code = message.starts_with("motion_") ? message : "motion_invalid_bundle";
                        result = okCall({{"ok",false},{"code",code},{"timelineChanged",false},
                            {"nextAction","Check project, revision, target track and exported PNG sequence. Read manduo://docs/connect."}});
                    }
                }
#endif
#ifdef MANDUO_HAS_MEDIA
            } else if (name == "manduo_detect_cuts") {
                auto& session = requireSession(state);
                if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                    result = blocked;
                } else {
                    const double threshold = arguments.value("threshold", 0.35);
                    result = okCall(manduo::media::detectCutsForAsset(session->store(), arguments.at("assetVersionId").get<std::string>(), threshold));
                }
            } else if (name == "manduo_apply_cuts") {
                auto& session = requireSession(state);
                const auto mode = arguments.at("mode").get<std::string>();
                auto runApply = [&]() {
                    manduo::media::ApplyCutsOptions opts;
                    opts.analysisId = arguments.at("analysisId").get<std::string>();
                    opts.mode = mode;
                    opts.sequenceId = targetId();
                    opts.requestId = arguments.value("requestId", "");
                    opts.targetClipId = arguments.value("targetClipId", "");
                    opts.targetTrackId = arguments.value("targetTrackId", "");
                    opts.expectedRevision = arguments.value("expectedRevision", int64_t{-1});
                    opts.previewDigest = arguments.value("previewDigest", "");
                    if (arguments.contains("candidateIds") && arguments["candidateIds"].is_array()) {
                        opts.hasExplicitCandidateIds = true;
                        for (const auto& item : arguments["candidateIds"]) opts.candidateIds.push_back(item.get<std::string>());
                    }
                    return okCall(manduo::media::applyPersistedCuts(session->store(), opts));
                };
                if (mode != "preview") {
                    if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                        result = blocked;
                    } else {
                        result = runApply();
                    }
                } else {
                    result = runApply();
                }
            } else if (name == "manduo_list_analysis") {
                auto& store = requireSession(state)->store();
                Json arr = Json::array();
                for (const auto& row : store.listAnalysis(arguments.value("assetVersionId", ""), arguments.value("kind", "")))
                    arr.push_back(manduo::media::analysisToJson(row));
                result = okCall({{"ok", true}, {"rows", arr}});
            } else if (name == "manduo_shot_analysis_start") {
                auto& store = requireSession(state)->store();
                manduo::application::ShotAnalysisStartRequest sreq;
#ifdef MANDUO_CAPTIONS
                sreq.onProgress=[&activity](size_t done){activity.report({{"done",done}});};
#endif
                sreq.requestId = arguments.value("requestId", "");
                if (arguments.contains("items") && arguments["items"].is_array()) {
                    for (const auto& it : arguments["items"]) {
                        manduo::application::ShotAnalysisItemInput item;
                        item.itemId = it.value("itemId", "");
                        item.assetVersionId = it.at("assetVersionId").get<std::string>();
                        item.sourceInFrame = it.value("sourceInFrame", int64_t{-1});
                        item.sourceOutFrame = it.value("sourceOutFrame", int64_t{-1});
                        item.threshold = it.value("threshold", 0.35);
                        item.audioTrack = it.value("audioTrack", 0);
                        item.includeAudio = it.value("includeAudio", true);
                        item.includeEvents = it.value("includeEvents", false);
                        sreq.items.push_back(std::move(item));
                    }
                }
#ifdef MANDUO_CAPTIONS
                result=okCall(startShotJob(state,store,std::move(sreq),arguments.value("async",false)));
#else
                if (arguments.value("async",false)) {
                    result=okCall({{"ok",false},{"code","async_not_supported"}});
                } else result = okCall(manduo::application::startShotAnalysis(store, sreq));
#endif
            } else if (name == "manduo_shot_analysis_read") {
                auto& store = requireSession(state)->store();
                manduo::application::ShotAnalysisReadRequest rreq;
                rreq.analysisRef = arguments.at("analysisRef").get<std::string>();
                rreq.revision = arguments.value("revision", int64_t{0});
                rreq.view = arguments.value("view", "summary");
                rreq.cursor = arguments.value("cursor", "");
                rreq.limit = arguments.value("limit", 50);
                result = okCall(manduo::application::readShotAnalysis(store, rreq));
            } else if (name == "manduo_shot_analysis_revise") {
                auto& store = requireSession(state)->store();
                manduo::application::ShotAnalysisReviseRequest vreq;
                vreq.analysisRef = arguments.at("analysisRef").get<std::string>();
                vreq.baseRevision = arguments.at("baseRevision").get<int64_t>();
                vreq.requestId = arguments.value("requestId", "");
                if (arguments.contains("actions")) vreq.actions = arguments["actions"];
                result = okCall(manduo::application::reviseShotAnalysis(store, vreq));
            } else if (name == "manduo_shot_frames_export") {
                auto& store = requireSession(state)->store();
                manduo::application::ShotAnalysisExportFramesRequest ereq;
                ereq.analysisRef = arguments.at("analysisRef").get<std::string>();
                ereq.revision = arguments.value("revision", int64_t{0});
                ereq.itemId = arguments.value("itemId", "");
                ereq.format = arguments.value("format", "png");
                ereq.maxWidth = arguments.value("maxWidth", 1280);
                if (arguments.contains("shotIds") && arguments["shotIds"].is_array()) {
                    for (const auto& s : arguments["shotIds"]) ereq.shotIds.push_back(s.get<std::string>());
                }
                if (arguments.contains("roles") && arguments["roles"].is_array()) {
                    for (const auto& r : arguments["roles"]) ereq.roles.push_back(r.get<std::string>());
                }
                if (arguments.contains("explicitFrames") && arguments["explicitFrames"].is_array()) {
                    for (const auto& f : arguments["explicitFrames"]) ereq.explicitFrames.push_back(f.get<int64_t>());
                }
                if (arguments.contains("explicitTimesMs") && arguments["explicitTimesMs"].is_array()) {
                    for (const auto& ms : arguments["explicitTimesMs"]) ereq.explicitTimesMs.push_back(ms.get<double>());
                }
                result = okCall(manduo::application::exportShotAnalysisFrames(store, ereq));
#endif
            } else if (name == "manduo_attach_sfx") {
                auto& session=requireSession(state);
                result=okCall(withNext(manduo::application::attachSfx(*session,arguments)));
#ifdef MANDUO_HAS_MEDIA
            } else if (name == "manduo_attach_music") {
                auto& session = requireSession(state);
                const auto runId = arguments.value("runId", "");
                const auto sequenceId = arguments.value("sequenceId", "");
                const bool boundMismatch = (!runId.empty() && session->boundRunId().value_or("") != runId) ||
                                           (runId.empty() && session->boundRunId().has_value()) ||
                                           (session->boundSequenceId() && sequenceId != *session->boundSequenceId());
                if (boundMismatch) {
                    result = okCall(withNext({{"ok", false},
                                              {"attached", false},
                                              {"code", "managed_write_refused"},
                                              {"message", "music attach does not match the bound run"}}));
                } else {
                    for(auto& [key,value]:arguments.items()) if(key.starts_with("_") || key=="hostTaskId")
                        return failure(id,-32602,"Internal audio fields cannot be supplied");
                    auto enriched = arguments;
#ifdef MANDUO_HAS_MEDIA
                    const auto mpath = arguments.value("mediaPath", "");
                    if (!mpath.empty()) {
                        const auto p = manduo::pathFromUtf8(mpath);
                        std::error_code ec;
                        if (std::filesystem::is_regular_file(p, ec) && !ec) {
                            const auto info = manduo::media::probeLocal(
                                p, session->store().loadSequence(targetId()).frameRate);
                            if (info.audio) {
                                if (info.sampleRate > 0) enriched["_probedSampleRate"] = info.sampleRate;
                                if (info.channels > 0) enriched["_probedChannels"] = info.channels;
                                const int64_t ticks = info.duration > 0 ? info.duration : info.frames;
                                if (ticks > 0 && info.timeBase.num > 0 && info.timeBase.den > 0) {
                                    enriched["_probedDurationTicks"] = ticks;
                                    enriched["_probedTimeBaseNum"] = info.timeBase.num;
                                    enriched["_probedTimeBaseDen"] = info.timeBase.den;
                                    if (!enriched.contains("durationSec") && !enriched.contains("durationFrames")) {
                                        const double durSec = static_cast<double>(ticks) * static_cast<double>(info.timeBase.num) /
                                                              static_cast<double>(info.timeBase.den);
                                        if (durSec > 0.0) enriched["durationSec"] = durSec;
                                    }
                                }
                            }
                        }
                    }
#endif
                    manduo::application::MusicEnvelopePlanner envelope;
                    const auto dialogue = arguments.value("duckDialogueTrackId", "");
                    if (runId.empty() && !dialogue.empty()) {
                        envelope = [&](const auto& seq, const auto& track, const auto& clip, auto& operations) {
                            manduo::application::AudioDuckRequest req;
                            req.sequenceId = sequenceId;
                            req.dialogueTrackId = dialogue;
                            req.musicTrackId = track;
                            req.musicClipId = clip;
                            req.duckGainDb = arguments.value("duckGainDb", -12.0);
                            req.fadeFrames = arguments.value("duckFadeFrames", int64_t{8});
                            return manduo::application::planDucking(session->store(), seq, req, operations);
                        };
                    }
                    auto attached = manduo::application::attachMusic(session->store(), enriched, envelope);
                    result = okCall(attached);
                }
#endif
            } else if (name == "manduo_list_assets") {
                auto& store = requireSession(state)->store();
                const std::string scope = arguments.value("scope", "all");
                const std::string queryText = arguments.value("query", "");
                const int limit = std::clamp(arguments.value("limit", 50), 1, 200);
                const std::string snapDigest = computeAssetSnapshotDigest(store);
                const std::string filterKey = manduo::project::sha256Bytes(scope + "|" + queryText).substr(0, 12);
                int offset = 0;
                if (arguments.contains("cursor") && arguments["cursor"].is_string() && !arguments["cursor"].get<std::string>().empty()) {
                    const std::string cur = arguments["cursor"].get<std::string>();
                    std::vector<std::string> parts;
                    size_t start = 0;
                    while (true) {
                        auto pos = cur.find(':', start);
                        if (pos == std::string::npos) { parts.push_back(cur.substr(start)); break; }
                        parts.push_back(cur.substr(start, pos - start));
                        start = pos + 1;
                    }
                    if (parts.size() != 4 || parts[0] != "v1" || parts[1] != snapDigest || parts[2] != filterKey) {
                        result = okCall(withNext({{"ok", false}, {"code", "stale_cursor"},
                                                  {"message", "asset inventory or filter changed since cursor was issued; re-read from start"},
                                                  {"snapshotDigest", snapDigest}}));
                    } else {
                        offset = std::max(0, std::stoi(parts[3]));
                    }
                }
                if (result.is_null()) {
                    manduo::project::SearchQuery q;
                    q.text = queryText;
                    q.scope = scope;
                    q.limit = 10000;
                    auto allItems = store.binPage(q, Json::object());
                    std::sort(allItems.begin(), allItems.end(), [](const auto& a, const auto& b) {
                        if (a.asset.alias != b.asset.alias) return a.asset.alias < b.asset.alias;
                        return a.asset.assetVersionId < b.asset.assetVersionId;
                    });
                    const int total = static_cast<int>(allItems.size());
                    int offlineCount = 0;
                    Json items = Json::array();
                    const int endIdx = std::min(total, offset + limit);
                    for (int i = 0; i < total; ++i) {
                        const auto p = resolveAssetPath(store, allItems[i].asset);
                        const bool online = !p.empty() && std::filesystem::is_regular_file(p);
                        if (!online) ++offlineCount;
                        if (i < offset || i >= endIdx) continue;
                        const auto& a = allItems[i].asset;
                        Json item = {
                            {"assetVersionId", a.assetVersionId},
                            {"alias", a.alias},
                            {"isCurrent", a.isCurrent},
                            {"kind", a.kindName()},
                            {"online", online},
                            {"status", online ? "online" : "offline"},
                            {"hasAudio", a.hasAudio},
                            {"durationTicks", a.durationTicks},
                            {"timeBase", manduo::toJson(a.timeBase)},
                            {"refs", allItems[i].refs}
                        };
                        if (a.width) item["width"] = *a.width;
                        if (a.height) item["height"] = *a.height;
                        if (a.intent) item["intent"] = *a.intent;
                        if (a.keywords) item["keywords"] = *a.keywords;
                        if (a.contextId) item["contextId"] = *a.contextId;
                        if (a.playOrder) item["playOrder"] = *a.playOrder;
                        if (a.stage) item["stage"] = *a.stage;
                        if (!a.sceneSummary.empty()) item["sceneSummary"] = a.sceneSummary;
                        if (!a.roleSummary.empty()) item["roleSummary"] = a.roleSummary;
                        if (!a.moodSummary.empty()) item["moodSummary"] = a.moodSummary;
                        item["hasPrompt"] = a.hasPrompt;
                        item["hasDialogue"] = a.hasDialogue;
                        if (!a.promptPreview.empty()) item["promptPreview"] = a.promptPreview;
                        if (!p.empty()) item["resolvedPath"] = manduo::pathToUtf8(p);
                        items.push_back(std::move(item));
                    }
                    Json out = {{"ok", true}, {"items", items}, {"total", total}, {"offset", offset},
                                {"offlineCount", offlineCount}, {"snapshotDigest", snapDigest}};
                    if (endIdx < total) {
                        out["nextCursor"] = "v1:" + snapDigest + ":" + filterKey + ":" + std::to_string(endIdx);
                    } else {
                        out["nextCursor"] = nullptr;
                    }
                    result = okCall(out);
                }
            } else if (name == "manduo_asset_detail") {
                auto& store = requireSession(state)->store();
                const auto id = arguments.at("assetVersionId").get<std::string>();
                const bool includeAnalysis = arguments.value("includeAnalysis", false);
                const auto rec = store.getAsset(id);
                // Probe timing follows the requested sequence, else the preferred or only sequence.
                if (!arguments.contains("sequenceId") && store.sequenceIds().size() > 1 && !requireSession(state)->boundSequenceId())
                    store.preferSequence(store.sequenceIds().front());
                if (!rec) {
                    result = okCall(withNext({{"ok", false}, {"code", "asset_not_found"}, {"message", "assetVersionId not found"}}));
                } else {
                    const auto p = resolveAssetPath(store, *rec);
                    const bool online = !p.empty() && std::filesystem::is_regular_file(p);
                    Json out = store.getAssetDetail(id, includeAnalysis);
                    out["online"] = online;
                    out["status"] = online ? "online" : "offline";
                    out["resolvedPath"] = p.empty() ? "" : manduo::pathToUtf8(p);
                    out["durationTicks"] = rec->durationTicks;
                    out["timeBase"] = manduo::toJson(rec->timeBase);
                    if (rec->intent) out["intent"] = *rec->intent;
                    if (rec->keywords) out["keywords"] = *rec->keywords;
#ifdef MANDUO_HAS_MEDIA
                    if (online) {
                        const auto info = manduo::media::probeLocal(p, store.loadSequence(targetId()).frameRate);
                        out["probe"] = {
                            {"video", info.video}, {"audio", info.audio}, {"still", info.still},
                            {"variable", info.variable}, {"width", info.width}, {"height", info.height},
                            {"rotation", info.rotation}, {"frames", info.frames},
                            {"fps", manduo::toJson(info.fps)}, {"timeBase", manduo::toJson(info.timeBase)},
                            {"streamStart", info.start}, {"durationTicks", info.duration},
                            {"sampleRate", info.sampleRate}, {"channels", info.channels},
                            {"codec", info.codecName}, {"pixFmt", info.pixFmt},
                            {"colorSpace", info.colorSpace}, {"colorTransfer", info.colorTransfer},
                            {"colorPrimaries", info.colorPrimaries}, {"logSuspected", info.logSuspected},
                            {"creationTime", info.creationTime}, {"startTimecode", info.timecode},
                            {"reel", info.reel}
                        };
                        out["fps"] = manduo::toJson(info.fps);
                        if (!info.timecode.empty()) out["startTimecode"] = info.timecode;
                        if (!info.reel.empty()) out["reel"] = info.reel;
                        if (!info.creationTime.empty()) out["creationTime"] = info.creationTime;
                        out["pixFmt"] = info.pixFmt;
                        out["colorTransfer"] = info.colorTransfer;
                        out["logSuspected"] = info.logSuspected;
                        out["recommendedLut"] = info.recommendedLut;
                        if (info.logHistogramChecked) {
                            out["lumaP05"] = info.lumaP05;
                            out["lumaP95"] = info.lumaP95;
                        }
                        Json streams = Json::array();
                        for (const auto& s : manduo::media::probeAudioStreams(p)) {
                            streams.push_back({{"ordinal", s.ordinal}, {"streamIndex", s.streamIndex},
                                               {"sampleRate", s.sampleRate}, {"channels", s.channels},
                                               {"codec", s.codec}, {"language", s.language}});
                        }
                        out["audioStreams"] = streams;
                    }
#endif
                    result = okCall(out);
                }
            } else if (name == "manduo_get_episode_context") {
                auto& store = requireSession(state)->store();
                const auto contextId = arguments.at("contextId").get<std::string>();
                const auto section = arguments.at("section").get<std::string>();
                const auto cursor = arguments.value("cursor", std::string{});
                const int limit = arguments.value("limit", 0);
                result = okCall(store.readEpisodeContextSection(contextId, section, cursor, limit));
            } else if (name == "manduo_set_asset_intent") {
                auto& session = requireSession(state);
                if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                    result = blocked;
                } else {
                    const auto id = arguments.at("assetVersionId").get<std::string>();
                    const int expectedRev = arguments.at("expectedRevision").get<int>();
                    const auto editorNotes = arguments.at("editorNotes").get<std::string>();
                    const auto r = session->store().updateAssetEditorNotes(id, expectedRev, editorNotes, arguments.value("author","agent"));
                    Json out = {{"ok", r.ok}, {"conflict", r.conflict}, {"changed", r.changed},
                                {"revision", r.revision}, {"editorNotes", r.editorNotes}};
                    if (!r.errorCode.empty()) out["errorCode"] = r.errorCode;
                    if (!r.message.empty()) out["message"] = r.message;
                    result = okCall(out);
                }
            } else if (name == "manduo_list_folder") {
                const auto folder = std::filesystem::u8path(arguments.at("folderPath").get<std::string>());
                const bool recursive = arguments.value("recursive", false);
                const int limit = std::clamp(arguments.value("limit", 100), 1, 1000);
                const int offset = std::max(0, arguments.value("offset", 0));
                const bool mediaOnly = arguments.value("mediaOnly", true);
                std::unordered_set<std::string> customExts;
                if (arguments.contains("extensions") && arguments["extensions"].is_array()) {
                    for (const auto& e : arguments["extensions"]) {
                        if (!e.is_string()) continue;
                        std::string s = e.get<std::string>();
                        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                        if (!s.empty() && s[0] != '.') s = "." + s;
                        if (!s.empty()) customExts.insert(std::move(s));
                    }
                }
                if (!isPathWithinAllowedDirs(folder, state.allowedDirs)) {
                    result = okCall({{"ok", false}, {"code", "directory_not_authorized"}, {"message", "folderPath is outside authorized directories"}});
                } else if (!std::filesystem::is_directory(folder)) {
                    result = okCall(withNext({{"ok", false}, {"code", "folder_not_found"}, {"message", "folderPath is not a directory"}}));
                } else {
                    auto matchesExt = [&](std::string ext) {
                        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                        if (!customExts.empty()) return customExts.count(ext) > 0;
                        if (!mediaOnly) return true;
                        return ext == ".mp4" || ext == ".mov" || ext == ".mkv" || ext == ".mxf" || ext == ".avi" ||
                               ext == ".m4v" || ext == ".mts" || ext == ".m2ts" || ext == ".mpg" || ext == ".mpeg" || ext == ".webm" ||
                               ext == ".wav" || ext == ".mp3" || ext == ".aac" || ext == ".flac" || ext == ".m4a" || ext == ".ogg" ||
                               ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp" || ext == ".gif" || ext == ".heif" || ext == ".heic";
                    };
                    std::vector<std::filesystem::path> found;
                    std::error_code ec;
                    if (recursive) {
                        for (const auto& entry : std::filesystem::recursive_directory_iterator(folder, ec)) {
                            if (entry.is_regular_file(ec) && matchesExt(entry.path().extension().string()))
                                found.push_back(entry.path());
                        }
                    } else {
                        for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
                            if (entry.is_regular_file(ec) && matchesExt(entry.path().extension().string()))
                                found.push_back(entry.path());
                        }
                    }
                    std::sort(found.begin(), found.end());
                    const size_t totalCount = found.size();
                    const size_t startIdx = std::min<size_t>(static_cast<size_t>(offset), totalCount);
                    const size_t endIdx = std::min<size_t>(startIdx + static_cast<size_t>(limit), totalCount);
                    const bool truncated = endIdx < totalCount;
                    Json files = Json::array();
                    for (size_t i = startIdx; i < endIdx; ++i) {
                        const auto& f = found[i];
                        files.push_back({{"path", manduo::pathToUtf8(f)},
                                         {"name", manduo::pathToUtf8(f.filename())},
                                         {"bytes", std::filesystem::file_size(f, ec)}});
                    }
                    result = okCall({{"ok", true},
                                     {"folderPath", manduo::pathToUtf8(folder)},
                                     {"totalCount", totalCount},
                                     {"offset", offset},
                                     {"limit", limit},
                                     {"count", files.size()},
                                     {"truncated", truncated},
                                     {"files", std::move(files)}});
                }
            } else if (name == "manduo_inspect_cut") {
                auto& store = requireSession(state)->store();
                const auto seqId = targetId();
                const auto seq = store.loadSequence(seqId);
                const std::string targetClipId = arguments.value("clipId", "");
                const int64_t targetFrame = arguments.value("frame", -1);
                Json matches = Json::array();
                auto scanTracks = [&](const std::vector<manduo::Track>& tracks) {
                    for (const auto& tr : tracks) {
                        for (size_t i = 0; i < tr.clips.size(); ++i) {
                            const auto& c = tr.clips[i];
                            const bool hit = (!targetClipId.empty() && c.clipId == targetClipId) ||
                                             (targetFrame >= 0 && targetFrame >= c.timeline.begin && targetFrame <= c.timeline.end);
                            if (!hit) continue;
                            Json info = {
                                {"clipId", c.clipId}, {"trackId", tr.trackId},
                                {"trackKind", tr.kind == manduo::TrackKind::Video ? "video" : "audio"},
                                {"trackLocked", tr.locked}, {"trackMuted", tr.muted},
                                {"timeline", manduo::toJson(c.timeline)},
                                {"sourceStart", manduo::toJson(c.sourceStart)},
                                {"sourceEnd", manduo::toJson(c.sourceEnd)},
                                {"headHandlePts", c.sourceStart.pts},
                                {"pictureOnly", c.pictureOnly},
                                {"enabled", c.enabled}
                            };
                            if (c.linkGroupId) info["linkGroupId"] = *c.linkGroupId;
                            if (const auto rec = store.getAsset(c.assetVersionId); rec && rec->durationTicks > 0) {
                                info["tailHandlePts"] = std::max<int64_t>(0, rec->durationTicks - c.sourceEnd.pts);
                            }
                            if (i > 0) info["prevClipId"] = tr.clips[i - 1].clipId;
                            if (i + 1 < tr.clips.size()) info["nextClipId"] = tr.clips[i + 1].clipId;
                            matches.push_back(std::move(info));
                        }
                    }
                };
                scanTracks(seq.videoTracks);
                scanTracks(seq.audioTracks);
                result = okCall({{"ok", true}, {"sequenceId", seq.sequenceId}, {"revision", seq.revision}, {"matches", matches}});
#ifdef MANDUO_HAS_MEDIA
            } else if (name == "manduo_triage_folder") {
                const auto folder = manduo::pathFromUtf8(arguments.at("folderPath").get<std::string>());
                if (!isPathWithinAllowedDirs(folder, state.allowedDirs)) {
                    result = okCall({{"ok", false}, {"code", "directory_not_authorized"}, {"message", "folderPath is outside authorized directories"}});
                } else {
                    manduo::application::FolderTriageRequest treq;
                    treq.folderPath = folder;
                    treq.recursive = arguments.value("recursive", true);
                    treq.targetDurationSec = arguments.value("targetDurationSec", 30.0);
                    treq.includeDelivered = arguments.value("includeDelivered", false);
                    treq.longClipThresholdSec = arguments.value("longClipThresholdSec", 300.0);
                    treq.longClipThresholdGB = arguments.value("longClipThresholdGB", 4.0);
                    treq.limit = arguments.value("limit", 500);
                    treq.offset = arguments.value("offset", 0);
                    treq.maxProbeCount = arguments.value("maxProbeCount", 64);
                    treq.skillId = arguments.value("skillId", std::string{});
                    treq.packageDir = executableDirectory();
                    result = okCall(manduo::application::triageFolder(treq));
                }
#endif
            } else if (name == "manduo_list_skills") {
                const auto skills = manduo::application::listEditingSkills(executableDirectory());
                Json arr = Json::array();
                for (const auto& s : skills) {
                    arr.push_back({{"id", s.id}, {"version", s.version}, {"displayName", s.displayName},
                                   {"description", s.description}, {"hasSqlRules", s.hasSqlRules},
                                   {"categories", s.profile.value("categories", Json::array())}});
                }
                result = okCall({{"ok", true}, {"neutralDefaultAvailable", true}, {"neutralId", "freeform-edit"}, {"skills", std::move(arr)}});
            } else if (name == "manduo_get_skill") {
                result = okCall(manduo::application::resolveEditingSkillJson(
                    arguments.value("skillId", std::string{}),
                    arguments.value("targetDurationSec", 0.0),
                    executableDirectory()));
#ifdef MANDUO_HAS_MEDIA
            } else if (name == "manduo_suggest_reframe") {
                std::filesystem::path p;
                if (arguments.contains("path") && arguments["path"].is_string()) {
                    p = manduo::pathFromUtf8(arguments["path"].get<std::string>());
                    if (!isPathWithinAllowedDirs(p, state.allowedDirs)) {
                        result = okCall({{"ok", false}, {"code", "directory_not_authorized"}, {"message", "path is outside authorized directories"}});
                    }
                } else if (arguments.contains("assetVersionId") && arguments["assetVersionId"].is_string()) {
                    auto& store = requireSession(state)->store();
                    const auto rec = store.getAsset(arguments["assetVersionId"].get<std::string>());
                    if (rec) p = resolveAssetPath(store, *rec);
                }
                if (result.is_null()) {
                    if (p.empty() || !std::filesystem::is_regular_file(p)) {
                        result = okCall({{"ok", false}, {"code", "media_missing"}, {"message", "valid path or assetVersionId required"}});
                    } else {
                        manduo::media::Engine eng;
                        const auto info = manduo::media::probeLocal(p);
                        const int64_t f = std::clamp<int64_t>(arguments.value("frame", int64_t{info.frames / 2}), 0, std::max<int64_t>(0, info.frames - 1));
                        int w = 0, h = 0;
                        std::vector<uint8_t> rgb;
                        if (!eng.ok() || !eng.getMediaFrameRgb(p, f, w, h, rgb, 320, 320, info.fps, true)) {
                            result = okCall({{"ok", false}, {"code", "decode_failed"}, {"message", "cannot decode frame for reframe suggestion"}});
                        } else {
                            const double cx = manduo::media::estimateHorizontalSaliencyCenter(rgb, w, h);
                            const int targetW = std::max(1, arguments.value("targetWidth", 1080));
                            const int targetH = std::max(1, arguments.value("targetHeight", 1920));
                            double recScale = 1.0, recX = 0.0, recY = 0.0;
                            if (info.width > 0 && info.height > 0) {
                                const double seqAsp = double(targetW) / double(targetH);
                                const double srcAsp = double(info.width) / double(info.height);
                                if (srcAsp > seqAsp * 1.02) {
                                    recScale = srcAsp / seqAsp;
                                    const double maxShift = (recScale - 1.0) * double(targetW) * 0.5;
                                    recX = std::clamp((0.5 - cx) * recScale * double(targetW), -maxShift, maxShift);
                                } else if (seqAsp > srcAsp * 1.02) {
                                    recScale = seqAsp / srcAsp;
                                }
                            }
                            result = okCall({{"ok", true}, {"frame", f}, {"sourceWidth", info.width}, {"sourceHeight", info.height},
                                             {"targetWidth", targetW}, {"targetHeight", targetH},
                                             {"centerXNormalized", std::round(cx * 1000.0) / 1000.0},
                                             {"recommendedTransform", {
                                                 {"scale", std::round(recScale * 10000.0) / 10000.0},
                                                 {"rotationDeg", 0.0},
                                                 {"x", std::round(recX * 100.0) / 100.0},
                                                 {"y", std::round(recY * 100.0) / 100.0},
                                                 {"fill", false}
                                             }},
                                             {"method", "edge_gradient_saliency"}});
                        }
                    }
                }
#endif
            } else if (name == "manduo_open_in_editor") {
                std::string projPath = arguments.value("projectPath", std::string{});
                if (projPath.empty() && state.session) projPath = manduo::pathToUtf8(state.session->store().root());
                const bool launchIfClosed = arguments.value("launchIfClosed", true);
                if (projPath.empty()) {
                    result = okCall({{"ok", false}, {"code", "invalid_arguments"}, {"message", "projectPath is required when no project is open"}});
                } else {
#ifdef MANDUO_CAPTIONS
                    const auto dir = QFileInfo(QString::fromStdString(projPath)).canonicalFilePath();
                    const auto sequence = arguments.value("sequenceId", std::string{});
                    const auto handoff = [&](const QString& id, bool launched) {
                        const auto reply = manduo::workspace::call(id, {{"action", "openProject"},
                            {"path", dir.toStdString()}, {"sequenceId", sequence}}, 15000);
                        if (!reply.value("ok", false)) return okCall(reply);
                        return okCall({{"ok", true}, {"launched", launched}, {"workspaceId", id.toStdString()},
                            {"projectPath", reply.at("path")}, {"sequenceId", reply.at("sequenceId")},
                            {"revision", reply.at("revision")}, {"pid", reply.at("pid")}});
                    };
                    if (dir.isEmpty() || !QFileInfo(QDir(dir).filePath("project.manduo")).isFile()) {
                        result = okCall({{"ok", false}, {"code", "project_not_found"}});
                    } else {
                        // Prefer the same project. Never replace an unrelated open workspace.
                        QString selected, empty;
                        const auto rows = manduo::workspace::list().at("workspaces");
                        for (const auto& row : rows) {
                            const auto id = QString::fromStdString(row.at("workspaceId").get<std::string>());
                            const auto path = QString::fromStdString(row.at("path").get<std::string>());
                            if (path.isEmpty() && !row.value("busy", false) && !row.value("preparing", false))
                                empty = id;
                            else if (!path.isEmpty() && QFileInfo(path) == QFileInfo(dir)) {
                                selected = id;
                                break;
                            }
                        }
                        if (selected.isEmpty()) selected = empty;
                        if (!selected.isEmpty()) {
                            result = handoff(selected, false);
                        } else if (!launchIfClosed) {
                            result = okCall({{"ok", false}, {"code", "no_running_workspace"}});
                        } else {
                            const auto exe = executableDirectory() / "manduo-app.exe";
                            QProcess editor;
                            editor.setProgram(QString::fromStdWString(exe.wstring()));
                            editor.setWorkingDirectory(QString::fromStdWString(executableDirectory().wstring()));
                            editor.setArguments({"--open", dir});
                            auto env = QProcessEnvironment::systemEnvironment();
                            // The MCP's headless platform must not leak into the interactive editor.
                            if (env.value("QT_QPA_PLATFORM") == "offscreen" || env.value("QT_QPA_PLATFORM") == "minimal")
                                env.remove("QT_QPA_PLATFORM");
                            editor.setProcessEnvironment(env);
                            editor.setStandardOutputFile(QProcess::nullDevice());
                            editor.setStandardErrorFile(QProcess::nullDevice());
                            editor.setStandardInputFile(QProcess::nullDevice());
                            qint64 pid = 0;
                            if (!std::filesystem::is_regular_file(exe)) {
                                result = okCall({{"ok", false}, {"code", "editor_binary_missing"}});
                            } else if (!editor.startDetached(&pid)) {
                                result = okCall({{"ok", false}, {"code", "launch_failed"}});
                            } else {
                                QDeadlineTimer limit(15000);
                                while (!limit.hasExpired() && selected.isEmpty()) {
                                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                                    const auto live = manduo::workspace::list().at("workspaces");
                                    for (const auto& row : live) {
                                        if (row.value("pid", qint64{}) == pid &&
                                            QFileInfo(QString::fromStdString(row.at("path").get<std::string>())) == QFileInfo(dir)) {
                                            selected = QString::fromStdString(row.at("workspaceId").get<std::string>());
                                            break;
                                        }
                                    }
                                }
                                result = selected.isEmpty()
                                    ? okCall({{"ok", false}, {"code", "editor_not_ready"}, {"pid", pid}})
                                    : handoff(selected, true);
                            }
                        }
                    }
#else
                    result = okCall({{"ok", false}, {"code", "editor_unavailable"}, {"message", "Desktop handoff requires Qt build"}});
#endif
                }
            } else if (name == "manduo_job_status") {
                auto& store = requireSession(state)->store();
                const auto jobId = arguments.at("jobId").get<std::string>();
                auto ait = state.asyncExports.find(jobKey(store,jobId));
                if (ait != state.asyncExports.end() && ait->second) {
                    auto& task = ait->second;
                    if(task->done.load() && task->worker.joinable()) task->worker.join();
                    std::string liveState;
                    Json liveOutcome;
                    {
                        std::lock_guard<std::mutex> lk(task->mu);
                        liveState = task->state;
                        liveOutcome = task->outcome;
                    }
                    Json out = {
                        {"ok", true},
                        {"jobId", task->jobId},
                        {"kind", "export"},
                        {"status", liveState},
                        {"async", true},
                        {"frozenRevision", task->frozenRevision},
                        {"currentFrame", task->currentFrame.load()},
                        {"totalFrames", task->totalFrames.load()},
                        {"progress", task->done.load() && liveState == "completed" ? 100.0 : task->progressPct.load()},
                        {"done", task->done.load()},
                        {"outputPath", task->outputPath}
                    };
                    if (task->done.load()) out["result"] = liveOutcome;
                    result = okCall(out);
                } else {
                    sqlite3_stmt* stmt = nullptr;
                    if (sqlite3_prepare_v2(store.raw(),
                            "SELECT job_id,kind,status,frozen_revision,request,result,created_at,updated_at FROM job WHERE job_id=?",
                            -1, &stmt, nullptr) == SQLITE_OK) {
                        sqlite3_bind_text(stmt, 1, jobId.c_str(), -1, SQLITE_TRANSIENT);
                        if (sqlite3_step(stmt) == SQLITE_ROW) {
                            auto col = [&](int c) {
                                const auto* t = sqlite3_column_text(stmt, c);
                                return t ? std::string(reinterpret_cast<const char*>(t)) : std::string{};
                            };
                            Json out = {
                                {"ok", true},
                                {"jobId", col(0)}, {"kind", col(1)}, {"status", col(2)},
                                {"frozenRevision", sqlite3_column_int64(stmt, 3)},
                                {"request", Json::parse(col(4), nullptr, false)},
                                {"result", Json::parse(col(5), nullptr, false)},
                                {"createdAt", col(6)}, {"updatedAt", col(7)}
                            };
                            if (out.at("kind")=="shot_analysis") {
                                sqlite3_finalize(stmt);
                                stmt=nullptr;
#ifdef MANDUO_CAPTIONS
                                result=okCall(shotJobStatus(store,jobId,out.at("result")));
#else
                                result=okCall(out.at("result"));
#endif
                            } else result = okCall(out);
                        } else {
                            result = okCall(withNext({{"ok", false}, {"code", "job_not_found"}, {"message", "jobId not found"}}));
                        }
                        sqlite3_finalize(stmt);
                    }
                }
            } else if (name == "manduo_job_list") {
                auto& store = requireSession(state)->store();
                const auto kind = arguments.value("kind", "");
                const int limit = std::clamp(arguments.value("limit", 50), 1, 200);
                sqlite3_stmt* stmt = nullptr;
                const char* sql = kind.empty()
                    ? "SELECT job_id,kind,status,frozen_revision,created_at,updated_at FROM job ORDER BY updated_at DESC LIMIT ?"
                    : "SELECT job_id,kind,status,frozen_revision,created_at,updated_at FROM job WHERE kind=? ORDER BY updated_at DESC LIMIT ?";
                Json jobs = Json::array();
                if (sqlite3_prepare_v2(store.raw(), sql, -1, &stmt, nullptr) == SQLITE_OK) {
                    if (kind.empty()) {
                        sqlite3_bind_int(stmt, 1, limit);
                    } else {
                        sqlite3_bind_text(stmt, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
                        sqlite3_bind_int(stmt, 2, limit);
                    }
                    while (sqlite3_step(stmt) == SQLITE_ROW) {
                        auto col = [&](int c) {
                            const auto* t = sqlite3_column_text(stmt, c);
                            return t ? std::string(reinterpret_cast<const char*>(t)) : std::string{};
                        };
                        jobs.push_back({{"jobId", col(0)}, {"kind", col(1)}, {"status", col(2)},
                                        {"frozenRevision", sqlite3_column_int64(stmt, 3)},
                                        {"createdAt", col(4)}, {"updatedAt", col(5)}});
                    }
                    sqlite3_finalize(stmt);
                }
                result = okCall({{"ok", true}, {"jobs", jobs}});
            } else if (name == "manduo_patch_captions") {
                auto sess = requireSession(state);
                auto& store = sess->store();
                const auto seqId = targetId();
                const auto expRev = arguments.at("expectedRevision").get<int64_t>();
                const auto reqId = arguments.at("requestId").get<std::string>();
                auto seq = store.loadSequence(seqId);
                if (seq.revision != expRev) {
                    result = okCall({{"ok", false}, {"conflictCode", "revision_conflict"},
                                     {"error", {{"code", "revision_conflict"}, {"expected", expRev}, {"actual", seq.revision}}}});
                } else {
                    auto cues = seq.captions;
                    const auto& patches = arguments.at("patches");
                    if (!patches.is_array() || patches.empty()) throw std::invalid_argument("caption patches required");
                    int updated = 0, inserted = 0, deleted = 0;
                    std::vector<size_t> toDelete;
                    for (const auto& patch : patches) {
                        const auto action = patch.value("action", "update");
                        if (action == "insert") {
                            if (!patch.contains("begin") || !patch.contains("end") || !patch.contains("text"))
                                throw std::invalid_argument("insert needs begin, end and text");
                            cues.push_back(patch.get<manduo::Cue>());
                            inserted++;
                            continue;
                        }
                        auto idx=patch.value("index", -1);
                        if (patch.contains("id")) {
                            const auto cueId=patch.at("id").get<std::string>();
                            auto it=std::find_if(cues.begin(),cues.end(),[&](const auto& c){return c.id==cueId;});
                            if (cueId.empty() || it==cues.end() || (patch.contains("index") && idx!=it-cues.begin()))
                                throw std::invalid_argument("caption id not found or stale index");
                            idx=int(it-cues.begin());
                        }
                        if (idx<0 || size_t(idx)>=cues.size()) throw std::invalid_argument("caption index not found");
                        if (action=="delete") {toDelete.push_back(size_t(idx));continue;}
                        if (action!="update") throw std::invalid_argument("unknown caption edit");
                        Json changed=cues[idx];
                        changed.update(patch);
                        cues[idx]=changed.get<manduo::Cue>();
                        updated++;
                    }
                    std::sort(toDelete.rbegin(), toDelete.rend());
                    toDelete.erase(std::unique(toDelete.begin(), toDelete.end()), toDelete.end());
                    for (auto idx : toDelete) { cues.erase(cues.begin() + idx); deleted++; }
                    Json cuesJson = cues;
                    Json batchJson = {
                        {"requestId", reqId},
                        {"projectId", store.projectId()},
                        {"sequenceId", seqId},
                        {"expectedRevision", expRev},
                        {"summary", "patch captions"},
                        {"operations", Json::array({{{"op", "setCaptions"}, {"cues", cuesJson}}})}
                    };
                    auto batch = manduo::batchFromJson(batchJson);
                    auto cr = store.commit(batch);
                    if (cr.ok) {
                        result = okCall({{"ok", true}, {"revision", cr.newRevision}, {"receiptId", cr.receiptId},
                                         {"undoToken", cr.undoToken}, {"updated", updated}, {"inserted", inserted},
                                         {"deleted", deleted}, {"captionCount", cues.size()}});
                    } else {
                        result = okCall({{"ok", false}, {"conflictCode", cr.conflictCode},
                                         {"error", {{"code", cr.error ? cr.error->code : "commit_failed"},
                                                    {"message", cr.error ? cr.error->message : "commit failed"}}}});
                    }
                }
            } else if (name == "manduo_plan_decisions") {
                auto sess = requireSession(state);
                auto& store = sess->store();
                const auto seqId = targetId();
                auto seq = store.loadSequence(seqId);
                const auto trackId = arguments.value("trackId", "V1");
                const auto reqId = arguments.at("requestId").get<std::string>();
                const auto expRev = arguments.value("expectedRevision", seq.revision);
                std::vector<std::pair<int64_t, int64_t>> forb;
                if (arguments.contains("forbiddenRanges") && arguments["forbiddenRanges"].is_array()) {
                    for (const auto& fr : arguments["forbiddenRanges"]) {
                        if (fr.is_object()) forb.push_back({fr.value("begin", int64_t{0}), fr.value("end", int64_t{0})});
                    }
                }
                const bool strict = arguments.value("strict", false);
                manduo::application::PlanDecisionsContext planCtx;
                planCtx.sequenceWidth = seq.width > 0 ? seq.width : 1920;
                planCtx.sequenceHeight = seq.height > 0 ? seq.height : 1080;
                planCtx.packageDir = executableDirectory();
#ifdef MANDUO_HAS_MEDIA
                const auto& decDoc = arguments.at("decisionsDoc");
                if (decDoc.is_object() && decDoc.contains("decisions") && decDoc["decisions"].is_array()) {
                    for (const auto& di : decDoc["decisions"]) {
                        if (!di.is_object()) continue;
                        const std::string aid = di.value("assetVersionId", std::string{});
                        if (aid.empty() || planCtx.assets.count(aid)) continue;
                        const auto rec = store.getAsset(aid);
                        if (!rec) continue;
                        const auto fp = resolveAssetPath(store, *rec);
                        manduo::application::PlanAssetMeta meta;
                        meta.filePath = fp;
                        if (rec->width) meta.width = *rec->width;
                        if (rec->height) meta.height = *rec->height;
                        std::error_code ec;
                        if (std::filesystem::is_regular_file(fp, ec)) {
                            const auto info = manduo::media::probeLocal(fp, seq.frameRate);
                            if (info.width > 0) meta.width = info.width;
                            if (info.height > 0) meta.height = info.height;
                            if (info.fps.num > 0 && info.fps.den > 0) meta.fps = info.fps.toDouble();
                            meta.logSuspected = info.logSuspected;
                            meta.recommendedLut = info.recommendedLut;
                        }
                        planCtx.assets.emplace(aid, std::move(meta));
                    }
                }
                planCtx.saliencyCenterFn = [](const manduo::application::PlanAssetMeta& m, int64_t inPts, manduo::Rational tb) -> double {
                    if (m.filePath.empty() || !std::filesystem::is_regular_file(m.filePath)) return 0.5;
                    manduo::media::Engine eng;
                    if (!eng.ok()) return 0.5;
                    const auto info = manduo::media::probeLocal(m.filePath);
                    const double fps = (info.fps.num > 0 && info.fps.den > 0) ? info.fps.toDouble() : 25.0;
                    const double tSec = (tb.num > 0 && tb.den > 0) ? (double(inPts) * double(tb.num) / double(tb.den)) : 0.0;
                    const int64_t f = std::clamp<int64_t>(int64_t(std::llround(tSec * fps)), 0, std::max<int64_t>(0, info.frames - 1));
                    int w = 0, h = 0;
                    std::vector<uint8_t> rgb;
                    if (!eng.getMediaFrameRgb(m.filePath, f, w, h, rgb, 320, 320, info.fps, true)) return 0.5;
                    return manduo::media::estimateHorizontalSaliencyCenter(rgb, w, h);
                };
#endif
                auto planned = manduo::application::RoughCutPlanner::planDecisions(
                    arguments.at("decisionsDoc"), store.projectId(), seqId, expRev, reqId, trackId, seq.frameRate, forb, strict, &planCtx);
                if (planned.value("ok", false)) {
                    const std::string instanceKey = manduo::pathToUtf8(store.root()) + "|" + sess->projectId();
                    const std::string planRef = "pln_" + manduo::project::sha256Bytes(instanceKey + "|" + reqId + "|" + planned["batch"].dump()).substr(0, 16);
                    state.plans[planRef] = {instanceKey, seqId, expRev, planned["batch"]};
                    planned["planRef"] = planRef;
                }
                if (planned.value("ok", false) && planned.contains("decisionBindings") && !planned["decisionBindings"].empty()) {
                    manduo::project::AnalysisRecord trace;
                    trace.analysisId = "decision-trace-" + reqId;
                    trace.assetVersionId = planned["decisionBindings"][0].value("assetVersionId", "");
                    trace.kind = "decision_trace";
                    trace.algorithmVersion = "decisions-v1";
                    trace.confidence = 1.0;
                    trace.payload = Json{{"requestId", reqId}, {"sequenceId", seqId},
                                         {"decisionBindings", planned.value("decisionBindings", Json::array())},
                                         {"skipped", planned.value("skipped", Json::array())}}.dump();
                    store.upsertAnalysis(trace);
                    planned["traceAnalysisId"] = trace.analysisId;
                }
                result = okCall(planned);
            } else if (name == "manduo_receipt_detail") {
                auto sess = requireSession(state);
                const std::string instanceKey = manduo::pathToUtf8(sess->store().root()) + "|" + sess->projectId();
                const std::string ref = arguments.value("receiptRef", std::string{});
                const std::string section = arguments.value("section", std::string{});
                const size_t offset = static_cast<size_t>(std::max<int64_t>(0, arguments.value("offset", int64_t{0})));
                const size_t limit = static_cast<size_t>(std::max<int64_t>(1, arguments.value("limit", int64_t{50})));
                auto rit = state.receipts.find(ref);
                if (rit == state.receipts.end() || rit->second.instanceKey != instanceKey || rit->second.revision!=sess->store().currentRevision()) {
                    result = okCall({{"ok", false}, {"code", "receipt_ref_invalid_or_expired"},
                                     {"message", "receiptRef not found for current project instance"}});
                } else {
                    if(section=="full") result=okCall(rit->second.full);
                    else result = okCall(manduo::application::paginateReceiptSection(rit->second.full, section, offset, std::min<size_t>(200,limit)));
                }
            } else if (name == "manduo_job_cancel") {
                auto& store = requireSession(state)->store();
                const auto jid = arguments.at("jobId").get<std::string>();
                auto ait = state.asyncExports.find(jobKey(store,jid));
#ifdef MANDUO_CAPTIONS
                auto shot=state.asyncShots.find(jobKey(store,jid));
                if (shot!=state.asyncShots.end() && !shot->second->finished.load()) {
                    shot->second->stop.store(true);
                    result=okCall({{"ok",true},{"jobId",jid},{"status","cancelling"},{"cancelRequested",true}});
                } else
#endif
                if (ait != state.asyncExports.end() && ait->second) {
                    auto& task = ait->second;
                    if (task->done.load()) {
                        std::string st;
                        { std::lock_guard<std::mutex> lk(task->mu); st = task->state; }
                        if (st == "completed" || st == "failed") {
                            result = okCall({{"ok", false}, {"jobId", jid}, {"status", st}, {"reason", "job already terminal"}});
                        } else {
                            result = okCall({{"ok", true}, {"jobId", jid}, {"status", st}});
                        }
                    } else {
                        task->cancelFlag.store(true);
                        // Wait briefly for quick cancellation so callers see terminal state when possible.
                        for (int w = 0; w < 25 && !task->done.load(); ++w) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(20));
                        }
                        std::string st = "cancelling";
                        if (task->done.load()) {
                            if (task->worker.joinable()) task->worker.join();
                            std::lock_guard<std::mutex> lk(task->mu);
                            st = task->state;
                        }
                        result = okCall({{"ok", true}, {"jobId", jid}, {"status", st}, {"cancelRequested", true}});
                    }
                } else {
                sqlite3_stmt* stmt = nullptr;
                std::string curStatus;
                if (sqlite3_prepare_v2(store.raw(), "SELECT status FROM job WHERE job_id=?", -1, &stmt, nullptr) == SQLITE_OK) {
                    sqlite3_bind_text(stmt, 1, jid.c_str(), -1, SQLITE_TRANSIENT);
                    if (sqlite3_step(stmt) == SQLITE_ROW) {
                        const auto* t = sqlite3_column_text(stmt, 0);
                        curStatus = t ? reinterpret_cast<const char*>(t) : "";
                    }
                    sqlite3_finalize(stmt);
                }
                if (curStatus.empty()) {
                    result = okCall({{"ok", false}, {"error", {{"code", "not_found"}, {"message", "job not found: " + jid}}}});
                } else {
                    result=okCall({{"ok",false},{"jobId",jid},{"status",curStatus},
                        {"code",curStatus=="running"?"job_owned_elsewhere":"job_terminal"}});
                }
                }
#ifdef MANDUO_HAS_MEDIA
            } else if (name == "manduo_export_job") {
                auto sess = requireSession(state);
                auto& store = sess->store();
                manduo::application::ExportJobRequest req;
                req.jobId = arguments.value("jobId", "");
                req.projectDir = store.root();
                req.sequenceId = targetId();
                req.outputPath = manduo::pathFromUtf8(arguments.at("outputPath").get<std::string>());
                req.rangeStart = arguments.value("rangeStart", int64_t{0});
                req.rangeEnd = arguments.value("rangeEnd", int64_t{0});
                req.sampleRate = arguments.value("sampleRate", 0);
                req.channels = arguments.value("channels", 0);
                req.width=arguments.value("width",0);
                req.height=arguments.value("height",0);
                req.fps=arguments.value("fps",0);
                req.fpsDen=arguments.value("fpsDen",1);
                req.codec=arguments.value("codec","h264");
                req.kbps = arguments.value("kbps", 0);
                req.captions = arguments.value("captions", true);
                req.overwrite = arguments.value("overwrite", false);
                req.hwAccel = arguments.value("hwAccel", std::string{"auto"});
                const bool isAsync = arguments.value("async", false);
                if(state.cancelled.load()) return {{"jsonrpc","2.0"},{"id",id},{"result",okCall({{"ok",false},{"code","cancelled"}})}};
                if(!req.jobId.empty()) {
                    auto existing=manduo::project::prepare(store.raw(),"SELECT status FROM job WHERE job_id=?");
                    manduo::project::bindText(existing.get(),1,req.jobId);
                    if(sqlite3_step(existing.get())==SQLITE_ROW)
                        return {{"jsonrpc","2.0"},{"id",id},{"result",okCall({{"ok",false},{"code","job_id_in_use"},
                            {"jobId",req.jobId},{"status",manduo::project::columnText(existing.get(),0)}})}};
                }
                auto snap = manduo::application::freezeExportSnapshot(store, req);
                ensureGuiForCaptions(snap.sequence);
                auto owner=isAsync ? std::make_shared<manduo::project::ProjectStore>(
                    manduo::project::ProjectStore::open(store.root())) : nullptr;
                recordJob(store, "export", "running", snap.revision,
                          {{"outputPath", arguments.at("outputPath")}, {"rangeStart", snap.startFrame}, {"rangeEnd", snap.endFrame}, {"hwAccel", req.hwAccel}, {"async", isAsync}},
                          Json::object(), snap.jobId);
                auto& cancelFlag=state.cancelled;
                if (const char* fault = std::getenv("MANDUO_TEST_EXPORT_FAULT"); fault && !isAsync) {
                    const std::string f(fault);
                    if (f == "cancel_before_render") {
                        req.beforeRenderHook = [&]() { cancelFlag.store(true); };
                    } else if (f == "cancel_before_promote") {
                        req.beforePromoteHook = [&]() { cancelFlag.store(true); };
                    } else if (f == "crash_before_promote") {
                        req.beforePromoteHook = [&]() {
#ifdef _WIN32
                            ::_exit(98);
#else
                            _exit(98);
#endif
                        };
                    } else if (f == "target_appear_after_enqueue") {
                        req.beforePromoteHook = [&]() {
                            std::ofstream ofs(snap.finalPath, std::ios::binary);
                            ofs << "existing-deliverable-appeared-after-enqueue";
                        };
                    } else if (f == "swap_source_after_freeze") {
                        req.beforeRenderHook = [&]() {
                            for (const auto& [id, inp] : snap.mediaInputs) {
                                if (!inp.path.empty() && std::filesystem::exists(inp.path)) {
                                    std::ofstream ofs(inp.path, std::ios::binary | std::ios::app);
                                    ofs << "mutated-after-freeze";
                                    break;
                                }
                            }
                        };
                    } else if (f == "disk_full") {
                        req.beforeRenderHook = [&]() {
                            std::error_code ec;
                            std::filesystem::create_directories(snap.tempPath, ec);
                        };
                    }
                }
                if (isAsync) {
                    auto task = std::make_shared<AsyncExportTask>();
                    task->jobId = snap.jobId;
                    task->outputPath = arguments.at("outputPath").get<std::string>();
                    task->frozenRevision = snap.revision;
                    task->startFrame = snap.startFrame;
                    task->endFrame = snap.endFrame;
                    task->totalFrames.store(std::max<int64_t>(0, snap.endFrame - snap.startFrame));
                    state.asyncExports[jobKey(store,snap.jobId)] = task;
                    auto snapCopy = std::move(snap);
                    auto reqCopy = req;
                    reqCopy.progressCallback = [task](int64_t cur, int64_t tot, double pct) {
                        task->currentFrame.store(cur);
                        task->totalFrames.store(tot);
                        task->progressPct.store(pct);
                    };
                    task->worker = std::thread([task, owner, snapCopy = std::move(snapCopy), reqCopy = std::move(reqCopy)]() mutable {
                        std::string status="failed";
                        Json body;
                        try {
                            auto outcome=manduo::application::runFrozenExportJob(snapCopy,reqCopy,&task->cancelFlag);
                            body=manduo::application::toJson(outcome);
                            status=outcome.state;
                        } catch(const std::exception& e) {
                            body={{"ok",false},{"code","export_failed"},{"message",e.what()}};
                        }
                        try {
                            recordJob(*owner,"export",status,task->frozenRevision,Json::object(),body,task->jobId);
                        } catch(const std::exception& e) {
                            status="failed";
                            body={{"ok",false},{"code","job_persistence_failed"},{"message",e.what()}};
                        }
                        owner.reset();
                        {
                            std::lock_guard<std::mutex> lk(task->mu);
                            task->state=status;
                            task->outcome=std::move(body);
                        }
                        if(status=="completed") {
                            task->currentFrame.store(task->totalFrames.load());
                            task->progressPct.store(100.0);
                        }
                        task->done.store(true);
                    });
                    result = okCall({{"ok", true},
                                     {"async", true},
                                     {"jobId", task->jobId},
                                     {"state", "running"},
                                     {"frozenRevision", task->frozenRevision},
                                     {"startFrame", task->startFrame},
                                     {"endFrame", task->endFrame},
                                     {"totalFrames", task->totalFrames.load()},
                                     {"hwAccelRequested", req.hwAccel},
                                     {"outputPath", task->outputPath}});
                } else {
                    manduo::application::ExportJobOutcome outcome;
                    try {
                        auto render = [&]{return manduo::application::runFrozenExportJob(snap, req, &cancelFlag);};
                        if (state.exportStatusPump) {
                            // Only the frozen renderer leaves the owner thread. Never re-enter
                            // project mutations or switch the current session during this wait.
                            auto pending = std::async(std::launch::async, render);
                            while (pending.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready)
                                state.exportStatusPump();
                            outcome = pending.get();
                        } else outcome=render();
                    } catch(const std::exception& e) {
                        outcome.jobId=snap.jobId;
                        outcome.state="failed";
                        outcome.frozenRevision=snap.revision;
                        outcome.errorCode="export_failed";
                        outcome.errorMessage=e.what();
                    }
                    const auto jOut = manduo::application::toJson(outcome);
                    recordJob(store, "export", outcome.state, snap.revision,
                              {{"outputPath", arguments.at("outputPath")}, {"rangeStart", snap.startFrame}, {"rangeEnd", snap.endFrame}, {"hwAccel", req.hwAccel}},
                              jOut, snap.jobId);
                    if (std::getenv("MANDUO_TEST_EXPORT_FAULT")) cancelFlag.store(false);
                    result = okCall(jOut);
                }
            } else if (name == "manduo_verify_delivery") {
                if (!arguments.contains("filePath") || !arguments["filePath"].is_string() ||
                    arguments["filePath"].get<std::string>().empty()) {
                    result = okCall(withNext({{"ok", false}, {"code", "invalid_arguments"},
                                              {"message", "missing or invalid required field: filePath"},
                                              {"nextAction", "Pass filePath pointing to the delivered MP4 or MOV file."}}));
                } else {
                auto sess = requireSession(state);
                auto& store = sess->store();
                manduo::application::DeliveryExpectation exp;
                exp.expectedWidth = arguments.value("expectedWidth", 0);
                exp.expectedHeight = arguments.value("expectedHeight", 0);
                exp.expectedFrames = arguments.value("expectedFrames", int64_t{0});
                exp.expectAudio = arguments.value("expectAudio", true);
                exp.expectedSampleRate = arguments.value("expectedSampleRate", 48000);
                const auto fpath = manduo::pathFromUtf8(arguments.at("filePath").get<std::string>());
                const auto seqId = targetId();
                auto seq = store.renderSequence(seqId);
                exp.requireFps=arguments.contains("expectedFps");
                exp.expectedFps = exp.requireFps?
                    manduo::Rational::reduced(arguments.value("expectedFps",0),arguments.value("expectedFpsDen",1)):seq.frameRate;
                exp.expectedChannels=arguments.value("expectedChannels",0);
                exp.videoCodec=arguments.value("videoCodec","");
                exp.audioCodec=arguments.value("audioCodec","");
                auto check = manduo::application::verifyDeliveredFile(fpath, exp);
                manduo::project::SearchQuery aq; aq.limit = 100000;
                std::vector<manduo::project::AssetVersionRecord> assets;
                for (const auto& item : store.binPage(aq, Json::object())) assets.push_back(item.asset);
                auto manifest = manduo::application::buildDeliveryManifest(store.root(), seq, assets, check);
                auto j = manduo::application::toJson(check);
                j["manifest"] = manifest;
                result = okCall(j);
                }
            } else if (name == "manduo_quality_check") {
                auto& store = requireSession(state)->store();
                const auto seqId = targetId();
                auto seq = store.renderSequence(seqId);
                manduo::project::SearchQuery aq; aq.limit = 100000;
                std::vector<manduo::project::AssetVersionRecord> assets;
                for (const auto& item : store.binPage(aq, Json::object())) assets.push_back(item.asset);
                manduo::media::QualityCheckOptions opts;
                opts.projectDir = store.root();
                opts.rangeStart = arguments.value("rangeStart", int64_t{0});
                opts.rangeEnd = arguments.value("rangeEnd", int64_t{0});
                opts.sampleStepFrames = std::max(1, arguments.value("sampleStepFrames", 4));
                const auto rpath = arguments.value("renderedMediaPath", "");
                if (!rpath.empty()) opts.renderedMediaPath = manduo::pathFromUtf8(rpath);
                if (arguments.contains("intentionalIds") && arguments["intentionalIds"].is_array()) {
                    for (const auto& item : arguments["intentionalIds"]) {
                        if (item.is_string()) opts.intentionalIds.insert(item.get<std::string>());
                    }
                }
                if (arguments.contains("intentionalStills") && arguments["intentionalStills"].is_array()) {
                    for (const auto& item : arguments["intentionalStills"]) {
                        if (!item.is_object()) continue;
                        manduo::media::QualityCheckOptions::IntentionalStillRange sr;
                        sr.begin = item.value("begin", item.value("startFrame", int64_t{0}));
                        sr.end = item.value("end", item.value("endFrame", int64_t{0}));
                        sr.reason = item.value("reason", "");
                        if (sr.end > sr.begin) opts.intentionalStills.push_back(std::move(sr));
                    }
                }
                auto report = manduo::media::runQualityCheck(seq, assets, opts);
                result = okCall(manduo::media::toJson(report));
            } else if (name == "manduo_read_source_frames") {
                const std::string reqFmt = arguments.value("format", std::string{"jpeg"});
                const bool labelTiles = arguments.value("labelTiles", arguments.value("view", std::string{"frames"}) == "board");
                const bool returnInline = arguments.value("returnInline", false);
                std::string previewLut = arguments.value("previewLut", std::string{"none"});
                if (!arguments.contains("previewLut") && arguments.contains("skillId") && arguments["skillId"].is_string()) {
                    const auto sk = manduo::application::resolveEditingSkillJson(arguments["skillId"].get<std::string>(), 0.0, executableDirectory());
                    if (sk.value("ok", false) && sk.contains("profile") && sk["profile"].contains("camera")) {
                        const std::string l = sk["profile"]["camera"].value("logPreviewLut", std::string{"none"});
                        if (l != "suggest_only") previewLut = l;
                    }
                }
                auto attachInlineImage = [&](Json& callResp, const std::filesystem::path& imgPath, const std::string& mime) {
                    if (!returnInline || imgPath.empty() || !std::filesystem::is_regular_file(imgPath)) return;
                    std::ifstream in(imgPath, std::ios::binary);
                    if (!in) return;
                    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    if (bytes.empty() || bytes.size() > 4 * 1024 * 1024) return;
                    callResp["content"].push_back({{"type", "image"}, {"mimeType", mime}, {"data", base64Encode(bytes)}});
                };
                if (arguments.value("view", std::string{"frames"}) == "board" &&
                    arguments.contains("paths") && arguments["paths"].is_array()) {
                    const std::string normFmt = manduo::media::normalizeImageFormat(reqFmt);
                    if (normFmt.empty()) {
                        result = okCall({{"ok", false}, {"code", "invalid_arguments"}, {"message", "use format 'jpeg' or 'png'"}});
                    } else if (!manduo::media::isNoopLutPreset(previewLut) &&
                               !manduo::media::isAutoLutPreset(previewLut) &&
                               !manduo::media::findBuiltinLut(previewLut)) {
                        result = okCall({{"ok", false}, {"code", "invalid_arguments"}, {"message", "unknown previewLut preset: " + previewLut}});
                    } else {
                        const int maxDim = std::clamp(arguments.value("maxDimension", 480), 64, 1920);
                        const int perClip = std::clamp(arguments.value("samplesPerClip", 1), 1, 6);
                        const int maxTiles = std::clamp(arguments.value("maxTiles", 16), 1, 32);
                        const std::string samplingStrategy = arguments.value("samplingStrategy", std::string{"stratified_chronological"});
                        static const std::unordered_set<std::string> strategies{"stratified_chronological","sequential","uniform","timeline_spread","speech_anchor","motion_sharpness","audio_peak"};
                        if (!strategies.count(samplingStrategy)) return rejectCall({{"ok",false},{"code","invalid_arguments"},{"message","Unknown samplingStrategy"}});
                        // Collect valid authorized paths first so we can sample evenly across the full list.
                        std::vector<std::filesystem::path> rawPaths;
                        bool denied = false;
                        for (const auto& pv : arguments["paths"]) {
                            if (!pv.is_string()) continue;
                            const auto fp = manduo::pathFromUtf8(pv.get<std::string>());
                            if (!isPathWithinAllowedDirs(fp, state.allowedDirs)) { denied = true; break; }
                            if (std::filesystem::is_regular_file(fp)) rawPaths.push_back(fp);
                        }
                        if (!denied && samplingStrategy != "uniform" && samplingStrategy != "sequential") {
                            std::sort(rawPaths.begin(), rawPaths.end());
                        }
                        const size_t clipBudget = static_cast<size_t>(std::max(1, (maxTiles + perClip - 1) / perClip));
                        std::vector<std::filesystem::path> pickedPaths;
                        if (rawPaths.size() <= clipBudget || samplingStrategy == "sequential") {
                            pickedPaths.assign(rawPaths.begin(), rawPaths.begin() + std::min(rawPaths.size(), clipBudget));
                        } else {
                            // Stratified chronological selection across early/mid/late buckets.
                            for (size_t i = 0; i < clipBudget; ++i) {
                                const size_t pick = (i * (rawPaths.size() - 1)) / std::max<size_t>(1, clipBudget - 1);
                                pickedPaths.push_back(rawPaths[pick]);
                            }
                        }
                        manduo::media::Engine eng;
                        std::vector<manduo::media::BoardTile> tiles;
                        Json tileMeta = Json::array();
                        int idxNum = 0;
                        for (const auto& fp : pickedPaths) {
                            if (static_cast<int>(tiles.size()) >= maxTiles) break;
                            const auto info = manduo::media::probeLocal(fp);
                            if (!info.video && !info.still) continue;
                            const double fpsVal = (info.fps.num > 0 && info.fps.den > 0) ? info.fps.toDouble() : 25.0;
                            const int64_t totalF = std::max<int64_t>(1, info.frames);
                            const manduo::media::BuiltinLutSpec* tileLut = nullptr;
                            if (!manduo::media::isNoopLutPreset(previewLut)) {
                                if (manduo::media::isAutoLutPreset(previewLut)) {
                                    if (info.logSuspected) {
                                        const std::string rec = !info.recommendedLut.empty() ? info.recommendedLut : std::string("auto_rec709");
                                        tileLut = manduo::media::findBuiltinLut(rec);
                                    }
                                } else {
                                    tileLut = manduo::media::findBuiltinLut(previewLut);
                                }
                            }
                            for (int s = 0; s < perClip && static_cast<int>(tiles.size()) < maxTiles; ++s) {
                                const double frac = (perClip == 1) ? 0.35 : (0.15 + 0.70 * s / (perClip - 1));
                                int64_t f = std::clamp<int64_t>(static_cast<int64_t>(totalF * frac), 0, totalF - 1);
                                // Bound work per time stratum. Score low-res frames or local audio only.
                                const bool visual = samplingStrategy == "motion_sharpness";
                                const bool speech = samplingStrategy == "speech_anchor";
                                if ((visual || ((speech || samplingStrategy == "audio_peak") && info.audio)) && totalF > 1) {
                                    double best = -1e9;
                                    std::vector<uint8_t> prev;
                                    for (int k = 0; k < 3; ++k) {
                                        const auto candidate = std::min<int64_t>(totalF-1, static_cast<int64_t>(totalF * (s + (k+0.5)/3.0) / perClip));
                                        double score = 0;
                                        if (visual) {
                                            int tw=0, th=0;
                                            std::vector<uint8_t> pixels;
                                            if (!eng.getMediaFrameRgb(fp,candidate,tw,th,pixels,160,90,info.fps,true) || pixels.empty()) continue;
                                            double edges=0, motion=0;
                                            for (size_t j=3; j<pixels.size(); j+=3) {
                                                if ((j/3)%tw) edges += std::abs(int(pixels[j])-pixels[j-3]);
                                                if (prev.size()==pixels.size()) motion += std::abs(int(pixels[j])-prev[j]);
                                            }
                                            score = (edges + 0.08 * motion) / pixels.size();
                                            prev = std::move(pixels);
                                        } else {
                                            double rms=-96, band=0;
                                            if (!manduo::media::probeAudioWindowSpeech(fp,candidate/fpsVal,0.45,rms,band)) continue;
                                            score = rms + (speech ? 36.0 * band : 0.0);
                                        }
                                        if (score > best) { best=score; f=candidate; }
                                    }
                                }
                                int w = 0, h = 0;
                                std::vector<uint8_t> rgb;
                                if (!eng.ok() || !eng.getMediaFrameRgb(fp, f, w, h, rgb, maxDim, maxDim, info.fps, true, tileLut != nullptr)) continue;
                                if (tileLut) manduo::media::applyCubeLutRgb24(tileLut->parsed, rgb, 1.0);
                                ++idxNum;
                                std::string tag = "#" + (idxNum < 10 ? std::string("0") : std::string("")) + std::to_string(idxNum);
                                const double tSec = static_cast<double>(f) / fpsVal;
                                double localRmsDb = -96.0;
                                double localSpeechRatio = 0.0;
                                bool hasActiveSpeech = false;
                                if (info.audio && info.video) {
                                    if (manduo::media::probeAudioWindowSpeech(fp, tSec, 0.4, localRmsDb, localSpeechRatio)) {
                                        hasActiveSpeech = (localRmsDb > -38.0 && localSpeechRatio >= 0.35);
                                    }
                                }
                                char tb[32]{};
                                std::snprintf(tb, sizeof(tb), " %04.1fS", tSec);
                                std::string lbl = tag + tb;
                                const int fpsRound = static_cast<int>(std::llround(fpsVal));
                                if (info.width >= 3840) lbl += " 4K";
                                else if (info.height >= 1080) lbl += " HD";
                                if (fpsRound >= 45) lbl += std::to_string(fpsRound) + "P";
                                if (info.logSuspected) lbl += " LOG";
                                if (hasActiveSpeech) lbl += " SPK";
                                tiles.push_back({w, h, std::move(rgb), lbl});
                                tileMeta.push_back({{"tileId", tag}, {"path", manduo::pathToUtf8(fp)}, {"name", manduo::pathToUtf8(fp.filename())},
                                                    {"frame", f}, {"timeSec", std::round(tSec * 100.0) / 100.0},
                                                    {"durationSec", std::round((totalF / fpsVal) * 100.0) / 100.0},
                                                    {"width", info.width}, {"height", info.height},
                                                    {"fps", fpsRound},
                                                    {"logSuspected", info.logSuspected},
                                                    {"recommendedLut", info.recommendedLut},
                                                    {"lutApplied", tileLut ? tileLut->id : std::string{}},
                                                    {"hasAudio", info.audio},
                                                    {"activeSpeech", hasActiveSpeech},
                                                    {"audioRmsDb", std::round(localRmsDb * 10.0) / 10.0}});
                            }
                        }
                        if (denied) {
                            result = okCall({{"ok", false}, {"code", "directory_not_authorized"}, {"message", "path is outside authorized directories"}});
                        } else if (tiles.empty()) {
                            result = okCall({{"ok", false}, {"code", "no_readable_frames"}, {"message", "could not decode any frames from paths"}});
                        } else {
                            std::filesystem::path cacheBase;
                            if (state.session) cacheBase = state.session->store().root() / "cache" / "board";
                            else cacheBase = std::filesystem::temp_directory_path() / "manduo-board";
                            std::error_code ec;
                            std::filesystem::create_directories(cacheBase, ec);
                            const std::string key = manduo::project::sha256Bytes(arguments.dump()).substr(0, 14);
                            const auto outPath = cacheBase / ("board-" + key + manduo::media::imageExtension(normFmt));
                            int sw = 0, sh = 0;
                            const bool wrote = manduo::media::writeContactBoard(outPath, tiles, 4, labelTiles, normFmt, 80, &sw, &sh);
                            const std::string mime = manduo::media::imageMimeType(normFmt);
                            Json out = {{"ok", wrote}, {"kind", "source_frames_board"}, {"format", normFmt},
                                        {"previewLut", previewLut}, {"samplingStrategy", samplingStrategy},
                                        {"outputPath", manduo::pathToUtf8(outPath)}, {"contactSheetPath", manduo::pathToUtf8(outPath)},
                                        {"mimeType", mime}, {"width", sw}, {"height", sh},
                                        {"tileCount", tileMeta.size()}, {"tiles", std::move(tileMeta)},
                                        {"artifacts", Json::array({{{"path", manduo::pathToUtf8(outPath)}, {"mimeType", mime}, {"width", sw}, {"height", sh}}})}};
                            result = okCall(out);
                            if (wrote) attachInlineImage(result, outPath, mime);
                        }
                    }
                } else {
                auto& store = requireSession(state)->store();
                if (arguments.contains("items") && arguments["items"].is_array()) {
                    const int defaultMaxDim = arguments.value("maxDimension", 640);
                    const bool defaultSheet = arguments.value("contactSheet", false);
                    manduo::media::Engine sharedEngine;
                    manduo::media::Engine* engPtr = sharedEngine.ok() ? &sharedEngine : nullptr;
                    Json outItems = Json::array();
                    size_t succeeded = 0, failed = 0;
                    for (const auto& item : arguments["items"]) {
#ifdef MANDUO_CAPTIONS
                        activity.readItem(item,outItems.size(),arguments["items"].size());
#endif
                        if (!item.is_object() || !item.contains("assetVersionId") || !item.contains("frames")) {
                            ++failed;
                            outItems.push_back({{"ok", false}, {"code", "invalid_item"}, {"message", "item requires assetVersionId and frames"}});
                            continue;
                        }
                        const auto assetId = item.at("assetVersionId").get<std::string>();
                        const auto rec = store.getAsset(assetId);
                        if (!rec) {
                            ++failed;
                            outItems.push_back({{"ok", false}, {"assetVersionId", assetId}, {"code", "asset_not_found"}, {"message", "assetVersionId not found"}});
                            continue;
                        }
                        std::vector<int64_t> frames;
                        for (const auto& f : item.at("frames")) frames.push_back(f.get<int64_t>());
                        const int maxDim = item.value("maxDimension", defaultMaxDim);
                        const bool sheet = item.value("contactSheet", defaultSheet);
                        auto itemRes = manduo::media::readSourceFrames(resolveAssetPath(store, *rec),
                                                                         store.root() / "cache" / "review",
                                                                         assetId, frames, maxDim, sheet, engPtr,
                                                                         reqFmt, labelTiles, "", previewLut);
                        if (itemRes.value("ok", false)) ++succeeded; else ++failed;
                        outItems.push_back(std::move(itemRes));
                    }
                    Json batchRes = {{"ok", failed == 0},
                                     {"kind", "source_frames_batch"},
                                     {"format", manduo::media::normalizeImageFormat(reqFmt)},
                                     {"totalCount", outItems.size()},
                                     {"succeededCount", succeeded},
                                     {"failedCount", failed},
                                     {"items", std::move(outItems)}};
                    const auto jid = recordJob(store, "source_frames_batch", failed == 0 ? "succeeded" : "failed",
                                               store.currentRevision(), arguments, batchRes);
                    batchRes["jobId"] = jid;
                    result = okCall(batchRes);
                } else {
                    const auto assetId = arguments.at("assetVersionId").get<std::string>();
                    const auto rec = store.getAsset(assetId);
                    if (!rec) {
                        result = okCall(withNext({{"ok", false}, {"code", "asset_not_found"}, {"message", "assetVersionId not found"}}));
                    } else {
                        std::vector<int64_t> frames;
                        for (const auto& f : arguments.at("frames")) frames.push_back(f.get<int64_t>());
                        const int maxDim = arguments.value("maxDimension", 640);
                        const bool sheet = arguments.value("contactSheet", false);
                        auto res = manduo::media::readSourceFrames(resolveAssetPath(store, *rec),
                                                                     store.root() / "cache" / "review",
                                                                     assetId, frames, maxDim, sheet, nullptr,
                                                                     reqFmt, labelTiles, "", previewLut);
                        const auto jid = recordJob(store, "source_frames", res.value("ok", false) ? "succeeded" : "failed",
                                                   store.currentRevision(), arguments, res);
                        res["jobId"] = jid;
                        result = okCall(res);
                        if (res.value("ok", false) && res.contains("outputPath")) {
                            attachInlineImage(result, manduo::pathFromUtf8(res["outputPath"].get<std::string>()),
                                              manduo::media::imageMimeType(manduo::media::normalizeImageFormat(reqFmt)));
                        }
                    }
                }
                }
            } else if (name == "manduo_read_source_audio") {
                auto& store = requireSession(state)->store();
                const auto assetId = arguments.at("assetVersionId").get<std::string>();
                const auto rec = store.getAsset(assetId);
                if (!rec) {
                    result = okCall(withNext({{"ok", false}, {"code", "asset_not_found"}, {"message", "assetVersionId not found"}}));
                } else {
                    const double startSec = arguments.value("startSec", 0.0);
                    const double durSec = arguments.value("durationSec", 5.0);
                    const int streamIdx = arguments.value("audioStreamIndex", -1);
                    const auto channel=arguments.value("channel",std::string{"stereo"});
                    const auto key = manduo::project::sha256Bytes(assetId + "|" + std::to_string(startSec) + "|" +
                                                                  std::to_string(durSec) + "|" + std::to_string(streamIdx)+"|"+channel).substr(0, 12);
                    const auto wavPath = store.root() / "cache" / "review" / ("src-audio-" + key + ".wav");
                    auto res = manduo::media::readSourceAudioWav(resolveAssetPath(store, *rec), wavPath,
                                                                   assetId, startSec, durSec, streamIdx,channel);
                    const auto jid = recordJob(store, "source_audio", res.value("ok", false) ? "succeeded" : "failed",
                                               store.currentRevision(), arguments, res);
                    res["jobId"] = jid;
                    result = okCall(res);
                }
            } else if (name == "manduo_analyze_source_audio") {
                const bool includeBeats = arguments.value("includeBeats", false);
                const int topWindows = std::clamp(arguments.value("topWindows", 0), 0, 20);
                const double windowSec = std::clamp(arguments.value("windowSec", 20.0), 5.0, 120.0);
                std::filesystem::path targetFile;
                std::string assetId = arguments.value("assetVersionId", std::string{});
                if (arguments.contains("filePath") && arguments["filePath"].is_string()) {
                    targetFile = manduo::pathFromUtf8(arguments["filePath"].get<std::string>());
                    if (!isPathWithinAllowedDirs(targetFile, state.allowedDirs)) {
                        result = okCall({{"ok", false}, {"code", "directory_not_authorized"}, {"message", "filePath is outside authorized directories"}});
                    } else if (assetId.empty()) {
                        assetId = manduo::pathToUtf8(targetFile.filename());
                    }
                } else {
                    auto& store = requireSession(state)->store();
                    const auto rec = store.getAsset(assetId);
                    if (!rec) {
                        result = okCall(withNext({{"ok", false}, {"code", "asset_not_found"}, {"message", "assetVersionId not found"}}));
                    } else {
                        targetFile = resolveAssetPath(store, *rec);
                    }
                }
                if (result.is_null()) {
                    const std::string scanMode = arguments.value("scanMode", std::string{"auto"});
                    auto res = manduo::media::analyzeSourceAudio(targetFile, assetId,
                                                                   arguments.value("startSec", 0.0),
                                                                   arguments.value("durationSec", 0.0),
                                                                   arguments.value("buckets", includeBeats ? 256 : 64),
                                                                   arguments.value("audioStreamIndex", -1),
                                                                   arguments.value("channel", std::string{"stereo"}),
                                                                   includeBeats,
                                                                   scanMode,
                                                                   topWindows,
                                                                   windowSec);
                    if (res.value("ok", false) && topWindows > 0 && !res.contains("topWindows") &&
                        res.contains("waveform") && res["waveform"].is_array()) {
                        struct WinScore { double start; double dur; double rmsDb; double speechRatio; double score; };
                        std::vector<WinScore> wins;
                        const auto& wf = res["waveform"];
                        const auto& sp = res.value("speechActivityIntervals", Json::array());
                        double totalDur = 0.0;
                        if (!wf.empty()) totalDur = wf.back().value("endSec", 0.0) - wf.front().value("startSec", 0.0);
                        for (double ws = 0.0; ws + 1.0 < totalDur; ws += windowSec) {
                            const double we = std::min(totalDur, ws + windowSec);
                            double sumLin = 0.0; int cnt = 0;
                            for (const auto& b : wf) {
                                const double bs = b.value("startSec", 0.0), be = b.value("endSec", 0.0);
                                if (be <= ws || bs >= we) continue;
                                sumLin += std::pow(10.0, b.value("rmsDb", -96.0) / 20.0);
                                ++cnt;
                            }
                            if (cnt == 0) continue;
                            double spOverlap = 0.0;
                            for (const auto& iv : sp) {
                                const double ov = std::min(we, iv.value("endSec", 0.0)) - std::max(ws, iv.value("startSec", 0.0));
                                if (ov > 0.0) spOverlap += ov;
                            }
                            const double spRatio = std::clamp(spOverlap / std::max(1.0, we - ws), 0.0, 1.0);
                            const double avgDb = 20.0 * std::log10(std::max(1e-9, sumLin / cnt));
                            const double normEnergy = std::clamp((avgDb + 45.0) / 35.0, 0.0, 1.0);
                            wins.push_back({ws, we - ws, avgDb, spRatio, spRatio * 0.65 + normEnergy * 0.35});
                        }
                        std::sort(wins.begin(), wins.end(), [](const WinScore& a, const WinScore& b) { return a.score > b.score; });
                        Json topArr = Json::array();
                        double covered = 0.0;
                        for (size_t i = 0; i < std::min<size_t>(static_cast<size_t>(topWindows), wins.size()); ++i) {
                            covered += wins[i].dur;
                            topArr.push_back({{"startSec", std::round(wins[i].start * 100.0) / 100.0},
                                              {"durationSec", std::round(wins[i].dur * 100.0) / 100.0},
                                              {"rmsDb", std::round(wins[i].rmsDb * 10.0) / 10.0},
                                              {"speechRatio", std::round(wins[i].speechRatio * 100.0) / 100.0},
                                              {"score", std::round(wins[i].score * 1000.0) / 1000.0},
                                              {"peakKind", wins[i].speechRatio >= 0.35 ? "speech" : (wins[i].rmsDb >= -18.0 ? "energy_peak" : "ambient")}});
                        }
                        res["topWindows"] = std::move(topArr);
                        res["coverageRatio"] = totalDur > 0.0 ? std::round(std::min(1.0, covered / totalDur) * 1000.0) / 1000.0 : 0.0;
                        res["skippedRatio"] = totalDur > 0.0 ? std::round(std::max(0.0, 1.0 - covered / totalDur) * 1000.0) / 1000.0 : 0.0;
                    }
                    if (state.session && !arguments.contains("filePath")) {
                        const auto jid = recordJob(state.session->store(), "source_audio_analysis", res.value("ok", false) ? "succeeded" : "failed",
                                                   state.session->store().currentRevision(), arguments, res);
                        res["jobId"] = jid;
                    }
                    result = okCall(res);
                }
            } else if (name == "manduo_review_program_frames" &&
                       (!arguments.contains("frames") || !arguments["frames"].is_array() || arguments["frames"].empty())) {
                result = okCall({{"ok", false}, {"code", "invalid_arguments"},
                                 {"message", "frames must contain at least one program frame number."}});
            } else if (name == "manduo_review_program_frames") {
                auto& store = requireSession(state)->store();
                const auto seqId = targetId();
                const auto seq = store.renderSequence(seqId);
                std::vector<int64_t> frames;
                for (const auto& f : arguments.at("frames")) frames.push_back(f.get<int64_t>());
                ensureGuiForCaptions(seq);
                const auto inputs = collectMediaInputs(store);
                const auto digest = manduo::media::mediaInputsDigest(inputs);
                const auto projRoot = manduo::pathToUtf8(store.root());
                bool wasHit = (state.programCache.engine && state.programCache.engine->ok() &&
                               state.programCache.projectRoot == projRoot &&
                               state.programCache.sequenceId == seqId &&
                               state.programCache.revision == seq.revision &&
                               state.programCache.inputsDigest == digest);
                if (!wasHit) {
                    state.clearProgramCache();
                    auto eng = std::make_unique<manduo::media::Engine>();
                    if (eng->ok()) {
                        eng->setMediaInputs(inputs);
                        if (eng->buildGraph(seq)) {
                            state.programCache.projectRoot = projRoot;
                            state.programCache.sequenceId = seqId;
                            state.programCache.revision = seq.revision;
                            state.programCache.inputsDigest = digest;
                            state.programCache.engine = std::move(eng);
                        }
                    }
                }
                const std::string reqFmt = arguments.value("format", std::string{"jpeg"});
                const bool labelTiles = arguments.value("labelTiles", false);
                const std::string previewLut = arguments.value("previewLut", std::string{"none"});
                auto res = manduo::media::reviewProgramFrames(seq, inputs,
                                                                store.root() / "cache" / "review", frames,
                                                                arguments.value("maxDimension", 640),
                                                                arguments.value("contactSheet", false),
                                                                state.programCache.engine.get(),
                                                                reqFmt, labelTiles, previewLut);
                res["engineCacheHit"] = wasHit;
                const auto jid = recordJob(store, "program_frames", res.value("ok", false) ? "succeeded" : "failed",
                                           seq.revision, arguments, res);
                res["jobId"] = jid;
                result = okCall(res);
                if (arguments.value("returnInline", false) && res.value("ok", false) && res.contains("outputPath")) {
                    const auto imgPath = manduo::pathFromUtf8(res["outputPath"].get<std::string>());
                    std::ifstream in(imgPath, std::ios::binary);
                    if (in) {
                        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                        if (!bytes.empty() && bytes.size() <= 4 * 1024 * 1024) {
                            result["content"].push_back({{"type", "image"},
                                                         {"mimeType", manduo::media::imageMimeType(manduo::media::normalizeImageFormat(reqFmt))},
                                                         {"data", base64Encode(bytes)}});
                        }
                    }
                }
            } else if (name == "manduo_review_program_range") {
                auto& store = requireSession(state)->store();
                const auto seqId = targetId();
                const auto seq = store.renderSequence(seqId);
                const int64_t beginFrame = arguments.at("beginFrame").get<int64_t>();
                const int64_t endFrame = arguments.at("endFrame").get<int64_t>();
                const auto outMp4 = store.root() / "cache" / "review" /
                                    ("prog-" + seqId + "-r" + std::to_string(seq.revision) + "-" +
                                     std::to_string(beginFrame) + "_" + std::to_string(endFrame) + ".mp4");
                ensureGuiForCaptions(seq);
                const auto inputs = collectMediaInputs(store);
                const auto digest = manduo::media::mediaInputsDigest(inputs);
                const auto projRoot = manduo::pathToUtf8(store.root());
                bool wasHit = (state.programCache.engine && state.programCache.engine->ok() &&
                               state.programCache.projectRoot == projRoot &&
                               state.programCache.sequenceId == seqId &&
                               state.programCache.revision == seq.revision &&
                               state.programCache.inputsDigest == digest);
                if (!wasHit) {
                    state.clearProgramCache();
                    auto eng = std::make_unique<manduo::media::Engine>();
                    if (eng->ok()) {
                        eng->setMediaInputs(inputs);
                        if (eng->buildGraph(seq)) {
                            state.programCache.projectRoot = projRoot;
                            state.programCache.sequenceId = seqId;
                            state.programCache.revision = seq.revision;
                            state.programCache.inputsDigest = digest;
                            state.programCache.engine = std::move(eng);
                        }
                    }
                }
                auto res = manduo::media::reviewProgramRange(seq, inputs, outMp4, beginFrame, endFrame,
                                                               state.programCache.engine.get());
                res["engineCacheHit"] = wasHit;
                const auto jid = recordJob(store, "program_range", res.value("ok", false) ? "succeeded" : "failed",
                                           seq.revision, arguments, res);
                res["jobId"] = jid;
                result = okCall(res);
            } else if (name == "manduo_asr_models") {
                result = okCall(manduo::application::listSpeechModels());
            } else if (name == "manduo_transcribe_source") {
                auto& store = requireSession(state)->store();
                manduo::application::SpeechAnalysisOptions opts;
                opts.assetVersionId = arguments.value("assetVersionId","");
                opts.audioStreamIndex = arguments.value("audioStreamIndex", 0);
                opts.channel = arguments.value("channel","stereo");
                opts.startSec = arguments.value("startSec", 0.0);
                opts.durationSec = arguments.value("durationSec", 0.0);
                opts.language = arguments.value("language", "zh");
                opts.modelId = arguments.value("modelId", "");
                opts.asrCommand = arguments.value("asrCommand", "");
                if (arguments.contains("asrArgs") && arguments["asrArgs"].is_array()) {
                    for (const auto& a : arguments["asrArgs"]) opts.asrArgs.push_back(a.get<std::string>());
                }
                opts.saveToAnalysis = arguments.value("saveToAnalysis", true);
                opts.cancelBeforeWrite = arguments.value("cancelBeforeWrite", false);
                if (arguments.contains("scope")) {
                    if (arguments.contains("assetVersionId") || arguments.contains("channel") ||
                        arguments.contains("audioStreamIndex") || arguments.contains("startSec") ||
                        arguments.contains("durationSec") || (arguments.contains("retryClipIds") && arguments.at("retryClipIds").empty()))
                        throw std::invalid_argument("timeline transcription uses the clip route, frame range and nonempty retry IDs");
                    result=okCall(manduo::application::timelineSpeech(store,arguments,opts,&state.cancelled));
                } else if (arguments.contains("windows") && arguments["windows"].is_array() && !arguments["windows"].empty()) {
                    Json winResults = Json::array();
                    int succeeded = 0;
                    for (const auto& w : arguments["windows"]) {
                        auto wopts = opts;
                        wopts.startSec = w.at("startSec").get<double>();
                        wopts.durationSec = w.at("durationSec").get<double>();
                        auto wr = manduo::application::runSpeechAnalysis(store, wopts, &state.cancelled);
                        if (wr.value("ok", false)) ++succeeded;
                        winResults.push_back(std::move(wr));
                        if (state.cancelled.load()) break;
                    }
                    result = okCall({{"ok", succeeded > 0},
                                     {"windowed", true},
                                     {"totalWindows", arguments["windows"].size()},
                                     {"succeededCount", succeeded},
                                     {"windows", std::move(winResults)}});
                } else result = okCall(manduo::application::runSpeechAnalysis(store, opts, &state.cancelled));
            } else if (name == "manduo_revise_transcript") {
                auto& store = requireSession(state)->store();
                result = okCall(manduo::application::reviseSpeechSegment(
                    store,
                    arguments.at("analysisId").get<std::string>(),
                    arguments.at("segmentIndex").get<int>(),
                    arguments.value("revisedText", ""),
                    arguments.value("speaker", ""),
                    arguments.value("note", "")));
            } else if (name == "manduo_index_events") {
                auto& store = requireSession(state)->store();
                manduo::application::EventIndexOptions opts;
                opts.assetVersionId = arguments.at("assetVersionId").get<std::string>();
                opts.startSec = arguments.value("startSec", 0.0);
                opts.endSec = arguments.value("endSec", 0.0);
                opts.sampleFps = arguments.value("sampleFps", 2.0);
                opts.motionThreshold = arguments.value("motionThreshold", 12.0);
                opts.analyzerVersion = arguments.value("analyzerVersion", "manduo-event-v1");
                opts.forceRecompute = arguments.value("forceRecompute", false);
                if (arguments.contains("annotations")) opts.annotations = arguments["annotations"];
                result = okCall(manduo::application::indexAssetEvents(store, opts));
            } else if (name == "manduo_search_events") {
                auto& store = requireSession(state)->store();
                manduo::application::EventSearchQuery q;
                q.query = arguments.value("query", "");
                q.assetVersionId = arguments.value("assetVersionId", "");
                q.kind = arguments.value("kind", "");
                q.similarityGroup = arguments.value("similarityGroup", "");
                q.minConfidence = arguments.value("minConfidence", 0.0);
                q.limit = arguments.value("limit", 50);
                result = okCall(manduo::application::searchIndexedEvents(store, q));
            } else if (name == "manduo_precision_edit") {
                auto& store = requireSession(state)->store();
                manduo::application::PrecisionEditRequest req;
                req.sequenceId = targetId();
                req.clipId = arguments.at("clipId").get<std::string>();
                req.mode = arguments.at("mode").get<std::string>();
                req.deltaFrames = arguments.at("deltaFrames").get<int64_t>();
                req.edge = arguments.value("edge", req.mode=="ripple"?"end":"start");
                req.tracks=arguments.value("tracks",std::vector<manduo::Id>{});
                req.previewOnly = arguments.value("previewOnly", false);
                req.expectedRevision = arguments.value("expectedRevision", int64_t{-1});
                req.requestId = arguments.value("requestId", "");
                result = okCall(manduo::application::applyPrecisionEdit(store, req));
            } else if (name == "manduo_process_clip") {
                auto& store = requireSession(state)->store();
                manduo::application::ClipProcessRequest req;
                req.sequenceId = targetId();
                req.clipId = arguments.at("clipId").get<std::string>();
                req.action = arguments.at("action").get<std::string>();
                req.parameter = arguments.value("parameter", 1.0);
                req.preservePitch = arguments.value("preservePitch", true);
                req.expectedRevision = arguments.value("expectedRevision", int64_t{-1});
                req.requestId = arguments.value("requestId", "");
                result = okCall(manduo::application::processClipHeadless(store, req));
            } else if (name == "manduo_add_transition") {
                auto& store = requireSession(state)->store();
                manduo::application::TransitionRequest req;
                req.sequenceId = targetId();
                req.outgoingClipId = arguments.at("outgoingClipId").get<std::string>();
                req.type=arguments.value("type","dissolve");
                req.durationFrames = arguments.at("durationFrames").get<int64_t>();
                req.expectedRevision = arguments.value("expectedRevision", int64_t{-1});
                req.requestId = arguments.value("requestId", "");
                result = okCall(manduo::application::addTransitionHeadless(store, req));
            } else if (name == "manduo_music_budget") {
                auto& store = requireSession(state)->store();
                const auto act = arguments.at("action").get<std::string>();
                if (act == "status" || act == "reconcile") {
                    result = okCall(manduo::application::MusicBudgetLedger::status(store.raw()));
                } else if (act == "set_budget") {
                    result = okCall(manduo::application::MusicBudgetLedger::setBudget(
                        store.raw(), arguments.value("currency", "CNY"), arguments.value("limitCents", int64_t{0})));
                } else if (act == "reserve") {
                    result = okCall(manduo::application::MusicBudgetLedger::reserve(
                        store.raw(),
                        arguments.value("reservationId", ""),
                        arguments.value("provider", "local"),
                        arguments.value("currency", ""),
                        arguments.value("quoteCents", int64_t{0}),
                        arguments.value("runId", "")));
                } else if (act == "settle") {
                    result = okCall(manduo::application::MusicBudgetLedger::transition(
                        store.raw(), arguments.at("reservationId").get<std::string>(), "settled",
                        arguments.value("settledCents", int64_t{0}), arguments.value("note", "")));
                } else if (act == "release") {
                    result = okCall(manduo::application::MusicBudgetLedger::transition(
                        store.raw(), arguments.at("reservationId").get<std::string>(), "released",
                        0, arguments.value("note", "")));
                } else if (act == "mark_unknown") {
                    result = okCall(manduo::application::MusicBudgetLedger::transition(
                        store.raw(), arguments.at("reservationId").get<std::string>(), "unknown",
                        0, arguments.value("note", "")));
                } else {
                    result = okCall({{"ok", false}, {"code", "invalid_action"}, {"message", "unknown music_budget action"}});
                }
            } else if (name == "manduo_duck_audio") {
                auto session=requireSession(state);
                auto& store=session->store();
                manduo::application::AudioDuckRequest req;
                req.runId = arguments.value("runId", "");
                req.previewRef = arguments.value("previewRef", "");
                req.sequenceId = targetId();
                // Copied/new sequences receive fresh physical IDs. Preserve
                // legacy A1/A2 when present, otherwise use their lane order.
                if (!arguments.contains("dialogueTrackId") || !arguments.contains("musicTrackId")) {
                    const auto seq=store.loadSequence(req.sequenceId);
                    if (!manduo::findTrack(seq,"A1") && !manduo::findTrack(seq,"A2") && seq.audioTracks.size()>=2) {
                        req.dialogueTrackId=seq.audioTracks[0].trackId;
                        req.musicTrackId=seq.audioTracks[1].trackId;
                    }
                }
                req.dialogueTrackId = arguments.value("dialogueTrackId", req.dialogueTrackId);
                req.musicTrackId = arguments.value("musicTrackId", req.musicTrackId);
                req.duckGainDb = arguments.value("duckGainDb", -12.0);
                req.musicClipId = arguments.value("musicClipId", "");
                req.bypass = arguments.value("bypass",false);
                req.fadeFrames = arguments.value("fadeFrames", int64_t{6});
                req.previewOnly = arguments.value("previewOnly", false);
                req.expectedRevision = arguments.value("expectedRevision", int64_t{-1});
                req.requestId = arguments.value("requestId", "");
                if(session->boundRunId().value_or("")!=req.runId ||
                   session->boundSequenceId().value_or(req.sequenceId)!=req.sequenceId ||
                   (!req.runId.empty() && !req.previewOnly && (req.previewRef.empty() || session->duckPreview!=req.previewRef))) {
                    result=okCall({{"ok",false},{"code","managed_write_refused"}});
                } else {
                    auto out=manduo::application::duckMusicUnderDialogue(store,req);
                    session->duckPreview=req.previewOnly?out.value("previewRef",""):"";
                    result=okCall(out);
                }
            } else if (name == "manduo_export_captions") {
                auto& store = requireSession(state)->store();
                manduo::application::CaptionExportRequest req;
                req.sequenceId = targetId();
                req.format = arguments.at("format").get<std::string>();
                req.outputPath = arguments.at("outputPath").get<std::string>();
                req.rangeBeginFrame = arguments.value("rangeBeginFrame", int64_t{0});
                req.rangeEndFrame = arguments.value("rangeEndFrame", int64_t{0});
                req.languageFilter = arguments.value("languageFilter", "");
                result = okCall(manduo::application::exportCaptionsSidecar(store, req));
            } else if (name == "manduo_set_speed_curve") {
                auto& store = requireSession(state)->store();
                const std::string seqId = targetId();
                const auto seq = store.loadSequence(seqId);
                const std::string clipId = arguments.at("clipId").get<std::string>();
                const auto* clip = manduo::findClip(seq, clipId);
                if (!clip) {
                    result = okCall({{"ok", false}, {"code", "clip_not_found"}, {"message", "clip not found: " + clipId}});
                } else {
                    const int64_t beforeDur = clip->timeline.duration();
                    const std::string mode = arguments.value("durationMode", clip->speed ? clip->speed->durationMode : std::string{"ripple"});
                    const bool defaultPitch = clip->speed ? clip->speed->preservePitch : true;
                    const bool preservePitch = arguments.value("preservePitch", defaultPitch);
                    std::optional<manduo::SpeedCurve> curve;
                    if (!arguments.value("clear", false)) {
                        if (arguments.contains("template") && arguments["template"].is_string()) {
                            const double u0 = manduo::ticksToProjectFrameDouble(clip->sourceStart.pts, clip->sourceStart.timeBase, seq.frameRate);
                            const double u1 = manduo::ticksToProjectFrameDouble(clip->sourceEnd.pts, clip->sourceEnd.timeBase, seq.frameRate);
                            const double slowSpd = arguments.value("slowSpeed", 0.25);
                            curve = manduo::makeSlowMoTemplate(u0, u1, slowSpd, arguments["template"].get<std::string>(), mode, preservePitch);
                        } else if (arguments.contains("keys") && arguments["keys"].is_array()) {
                            manduo::SpeedCurve sc;
                            sc.durationMode = mode;
                            sc.preservePitch = preservePitch;
                            sc.keys = arguments["keys"].get<std::vector<manduo::SpeedKey>>();
                            for (size_t i = 0; i + 1 < sc.keys.size(); ++i) {
                                if (sc.keys[i].preset != "custom") {
                                    manduo::applySegmentPreset(sc, i, sc.keys[i].preset);
                                }
                            }
                            curve = std::move(sc);
                        } else if (clip->speed) {
                            manduo::SpeedCurve sc = *clip->speed;
                            sc.durationMode = mode;
                            sc.preservePitch = preservePitch;
                            curve = std::move(sc);
                        }
                    }
                    manduo::EditBatch batch;
                    batch.projectId = store.projectId();
                    batch.sequenceId = seqId;
                    batch.expectedRevision = seq.revision;
                    batch.requestId = arguments.value("requestId", "mcp-speed-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
                    batch.operations.emplace_back(manduo::SetSpeedCurve{clipId, curve, mode});
                    const auto committed = store.commit(batch);
                    if (!committed.ok) {
                        result = okCall({{"ok", false},
                                         {"code", committed.error ? committed.error->code : "commit_failed"},
                                         {"message", committed.error ? committed.error->message : "failed to set speed curve"}});
                    } else {
                        const auto afterSeq = store.loadSequence(seqId);
                        const auto* afterClip = manduo::findClip(afterSeq, clipId);
                        Json changesJson = Json::array();
                        for (const auto& ch : committed.changes) changesJson.push_back(manduo::changeToJson(ch));
                        result = okCall({{"ok", true},
                                         {"clipId", clipId},
                                         {"revision", committed.newRevision},
                                         {"beforeDurationFrames", beforeDur},
                                         {"afterDurationFrames", afterClip ? afterClip->timeline.duration() : int64_t{0}},
                                         {"durationMode", mode},
                                         {"preservePitch", afterClip && afterClip->speed ? afterClip->speed->preservePitch : preservePitch},
                                         {"changes", changesJson}});
                    }
                }
            } else if (name == "manduo_inspect_visual") {
                auto& store = requireSession(state)->store();
                result = okCall(manduo::application::inspectVisualPackaging(
                    store, targetId()));
#endif
            } else if (name == "manduo_update_status") {
                auto query = arguments;
                if (!query.contains("currentVersion") || query.value("currentVersion", "").empty()) {
                    const auto receiptPath = executableDirectory() / "manduo.build.json";
                    if (std::filesystem::exists(receiptPath)) {
                        std::ifstream in(receiptPath);
                        Json receipt = Json::parse(in, nullptr, false);
                        if (!receipt.is_discarded()) {
                            if (!query.contains("batch")) query["batch"] = receipt.value("sourceCommit", "");
                            query["buildReceipt"] = receiptPath.string();
                        }
                    }
                }
                auto status = manduo::application::ProgramUpdate::queryStatus(query);
                result = okCall(status);
            } else {
                return failure(id, -32602, "Unknown tool or unsupported arguments");
            }
            if(supportsView(name) && arguments.value("view",compactDefault(name)?"summary":"full")=="summary" && result.contains("content")) {
                auto full=Json::parse(result.at("content").at(0).at("text").get<std::string>());
                result=okCall(deliveryView(state,name,full));
            }
        } catch (const std::exception& ex) {
            const std::string message = ex.what();
            std::string code = "exception";
            if (name=="manduo_preview_edit" || name=="manduo_commit_edit") {
                try { state.closeAutomatic(); } catch (...) {}
            }
            if (message.starts_with("workspace_") || message=="run_not_writable" || message=="managed_write_refused" ||
                message=="presentation_timeout" || message=="run_conflict" || message=="partial_snapshot_cannot_refresh") code=message;
            result = encodeToolResult(withNext({{"ok", false}, {"code", code}, {"message", message}}));
        }

        return result;
}

Json handle(const Json& request, ServerState& state) {
    if (!request.is_object() || !request.contains("method") || !request["method"].is_string() ||
        request.value("jsonrpc", "") != "2.0")
        return failure(nullptr, -32600, "Invalid Request");
    if (!request.contains("id")) return nullptr;
    const auto& id = request["id"];
    const auto method = request["method"].get<std::string>();
    const auto params = request.value("params", Json::object());
    if (!params.is_object()) return failure(id, -32602, "Expected object params");
    Json result;
    if (method == "initialize") {
        const auto version = params.value("protocolVersion", "");
        result = {{"protocolVersion", version == "2025-06-18" ? version : "2025-11-25"},
                  {"capabilities", {{"resources", Json::object()}, {"tools", Json::object()}, {"prompts", Json::object()}}},
                  {"instructions", "Use manduo_find and manduo_describe for programVersion 1. Use manduo_check before manduo_read or manduo_run."},
                  {"serverInfo", {{"name", serverId}, {"version", "0.2.0"}}}};
        state.initialized = true;
    } else if (method == "ping") {
        result = Json::object();
    } else if (!state.initialized) {
        return failure(id, -32002, "Initialize first");
    } else if (method == "tools/list") {
        result=manduo::program::tools();
    } else if (method == "tools/call") {
        const auto name=params.value("name","");
        if(name!="manduo_find" && name!="manduo_describe" && name!="manduo_check" &&
           name!="manduo_read" && name!="manduo_run")
            return failure(id,-32602,"Unknown tool or unsupported arguments");
        try {
            auto catalog=operationCatalog(state);
            auto body=manduo::program::execute(catalog,name,params.value("arguments",Json::object()));
            result=encodeToolResult(body);
            if(body.value("state","")=="failed" || body.value("state","")=="unknown") result["isError"]=true;
        } catch(const manduo::program::Error& error) {
            return failure(id,-32602,error.what());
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
            const auto detailed=operationCatalog(state).describe({{"view","schema"}});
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
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
}

} // namespace

namespace manduo::application {
ToolProfile parseToolProfile(const std::string& name) {
    if (name == "lite" || name == "LITE") return ToolProfile::Lite;
    if (name == "standard" || name == "STANDARD") return ToolProfile::Standard;
    if (name == "full" || name == "FULL") return ToolProfile::Full;
    throw std::invalid_argument("Unknown profile");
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
void ToolCatalog::setProfile(ToolProfile profile) { state_->profile = profile; }
ToolProfile ToolCatalog::profile() const noexcept { return state_->profile; }
void ToolCatalog::setExportStatusPump(std::function<void()> pump) { state_->exportStatusPump=std::move(pump); }
void ToolCatalog::setAllowedDirectories(const std::vector<std::string>& dirs) { state_->allowedDirs = dirs; }
void ToolCatalog::cancel() noexcept { state_->cancelled.store(true); }
Json ToolCatalog::rpc(const Json& request) {
    try {
        return request.is_discarded() ? failure(nullptr,-32700,"Parse error") : handle(request,*state_);
    } catch (const Json::exception&) {
        return failure(request.is_object()?request.value("id",Json(nullptr)):Json(nullptr),-32602,"Invalid parameters");
    }
}
Json ToolCatalog::list() {
    state_->initialized=true;
    return rpc({{"jsonrpc","2.0"},{"id",1},{"method","tools/list"}}).at("result");
}
Json ToolCatalog::attachProject(const std::string& path) {
#ifdef MANDUO_CAPTIONS
    QScopedValueRollback<bool> attaching(state_->attaching,true);
#endif
    return call("manduo_open_project",{{"path",path}});
}
Json ToolCatalog::call(const std::string& name,const Json& args) {
#ifdef MANDUO_CAPTIONS
    state_->shortLived=true;
#endif
    state_->initialized=true;
    if(name=="manduo_export_job" && args.value("async",false)) { auto sync=args; sync["async"]=false; return call(name,sync); }
    auto r=rpc({{"jsonrpc","2.0"},{"id",1},{"method","tools/call"},{"params",{{"name",name},{"arguments",args}}}});
    if(r.contains("error")) return {{"ok",false},{"code","invalid_arguments"},{"error",r.at("error")}};
    const auto& result=r.at("result");
    if(result.contains("structuredContent")) {
        auto out=result.at("structuredContent");
        for(auto& part:result.at("content"))if(part.value("type","")=="resource")out["resource"]=part.at("resource");
        return out;
    }
    return Json::parse(result.at("content").at(0).at("text").get<std::string>());
}
} // namespace manduo::application
