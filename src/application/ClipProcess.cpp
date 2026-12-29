#include "ClipProcess.h"
#include "RoughCutRun.h"
#include <map>
#include <set>
#include "common/PathUtf8.h"
#include "media/MediaProbe.h"
#include "media/AudioEnvelope.h"
#include "domain/SpeedMap.h"
#include "project/JsonCodec.h"
#include "project/Sha256.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace manduo::application {
namespace {

#ifdef _WIN32
std::wstring utf8ToW(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::wstring quoteArgW(const std::wstring& arg) {
    if (arg.find_first_of(L" \t\"") == std::wstring::npos && !arg.empty()) return arg;
    std::wstring out = L"\"";
    for (size_t i = 0; i < arg.size(); ++i) {
        size_t bs = 0;
        while (i < arg.size() && arg[i] == L'\\') { ++bs; ++i; }
        if (i == arg.size()) { out.append(bs * 2, L'\\'); break; }
        if (arg[i] == L'"') { out.append(bs * 2 + 1, L'\\'); out.push_back(L'"'); }
        else { out.append(bs, L'\\'); out.push_back(arg[i]); }
    }
    out.push_back(L'"');
    return out;
}

int runFfmpegWin(const std::vector<std::string>& argv, int timeoutMs = 180000) {
    std::wstring cmd;
    for (size_t i = 0; i < argv.size(); ++i) {
        if (i) cmd.push_back(L' ');
        cmd += quoteArgW(utf8ToW(argv[i]));
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &si, &pi)) {
        return -1;
    }
    DWORD w = WaitForSingleObject(pi.hProcess, static_cast<DWORD>(timeoutMs));
    DWORD rc = 1;
    if (w == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &rc);
    else { TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 2000); rc = 999; }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(rc);
}
#endif

std::string formatCaptionTime(int64_t frames, const Rational& fps, bool vtt) {
    const double msD = (fps.num > 0) ? (1000.0 * static_cast<double>(frames) * fps.den / fps.num) : 0.0;
    const int64_t totalMs = std::max<int64_t>(0, static_cast<int64_t>(std::llround(msD)));
    const int64_t h = totalMs / 3600000;
    const int64_t m = (totalMs / 60000) % 60;
    const int64_t s = (totalMs / 1000) % 60;
    const int64_t ms = totalMs % 1000;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld%c%03lld",
                  static_cast<long long>(h), static_cast<long long>(m), static_cast<long long>(s),
                  vtt ? '.' : ',', static_cast<long long>(ms));
    return std::string(buf);
}

}  // namespace

nlohmann::json processClipHeadless(project::ProjectStore& store, const ClipProcessRequest& req) {
    const bool isSpeed = req.action == "speed";
    const bool isReverse = req.action == "reverse";
    const bool isFreeze = req.action == "freeze";
    const bool isDenoise = req.action == "denoise";
    const bool isNormalize = req.action == "normalize";
    if (!isSpeed && !isReverse && !isFreeze && !isDenoise && !isNormalize) {
        return {{"ok", false}, {"code", "invalid_action"},
                {"message", "action must be speed, reverse, freeze, denoise, or normalize"}};
    }
    if ((isSpeed && (req.parameter < 0.5 || req.parameter > 2.0)) ||
        (isDenoise && (req.parameter < 0.01 || req.parameter > 97.0)) ||
        (isNormalize && (req.parameter < -36.0 || req.parameter > -5.0))) {
        return {{"ok", false}, {"code", "invalid_parameter"}, {"message", "parameter out of supported range"}};
    }

    const auto seq = store.loadSequence(req.sequenceId);
    const auto* clip = findClip(seq, req.clipId);
    if (!clip) {
        return {{"ok", false}, {"code", "clip_not_found"}, {"message", "clip not found"}};
    }
    if ((isSpeed || isReverse || isFreeze) && clip->speed.has_value()) {
        return {{"ok", false}, {"code", "speed_curve_conflict"},
                {"message", "clip has a speed ramp curve; please clear the speed curve first (请先清除坡度变速)"}};
    }
    const auto* track = findTrack(seq, clip->trackId);
    if (!track || track->locked) {
        return {{"ok", false}, {"code", "track_locked"}, {"message", "clip track is locked"}};
    }
    const auto asset = store.getAsset(clip->assetVersionId);
    if (!asset || !asset->originalPath || asset->originalPath->empty()) {
        return {{"ok", false}, {"code", "asset_offline"}, {"message", "asset has no local path"}};
    }
    const auto originPath = std::filesystem::path(pathFromUtf8(*asset->originalPath));
    if (!std::filesystem::exists(originPath)) {
        return {{"ok", false}, {"code", "media_offline"}, {"message", "source media missing on disk"}};
    }

    const bool hasVideo = asset->kind == project::MediaKind::Video;
    const bool hasAudio = !hasVideo || asset->hasAudio;
    if ((isFreeze && !hasVideo) || ((isDenoise || isNormalize) && !hasAudio)) {
        return {{"ok", false}, {"code", "missing_stream"}, {"message", "source lacks required stream for action"}};
    }

    const int64_t origFrames = clip->timeline.duration();
    const double factor = isSpeed ? req.parameter : 1.0;
    const int64_t newFrames = std::max<int64_t>(1, static_cast<int64_t>(std::llround(origFrames / factor)));
    const HalfOpenRange newRange{clip->timeline.begin, clip->timeline.begin + newFrames};
    if (hasCollision(*track, newRange, clip->clipId)) {
        return {{"ok", false}, {"code", "collision"}, {"message", "insufficient timeline space after speed change"}};
    }

    const double startSec = static_cast<double>(clip->sourceStart.pts) * clip->sourceStart.timeBase.toDouble();
    const double durSec = static_cast<double>(clip->sourceEnd.pts - clip->sourceStart.pts) * clip->sourceStart.timeBase.toDouble();
    if (durSec <= 0.0) {
        return {{"ok", false}, {"code", "invalid_source_range"}, {"message", "clip source range has zero duration"}};
    }

    std::error_code ec;
    std::filesystem::create_directories(store.mediaDir(), ec);
    const std::string tag = req.action + "-" + req.clipId + "-" +
                            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const std::string derivedId = "derived-" + project::sha256Bytes(tag).substr(0, 12);
    const auto outFile = store.mediaDir() / (derivedId + (hasVideo ? ".mov" : ".wav"));

    std::vector<std::string> ff = {
        req.ffmpegExecutable.empty() ? "ffmpeg" : req.ffmpegExecutable,
        "-nostdin", "-v", "error", "-y",
        "-ss", std::to_string(startSec),
        "-t", std::to_string(durSec),
        "-i", pathToUtf8(originPath)
    };

    if (hasVideo) {
        std::string vf;
        if (isSpeed) {
            vf = "setpts=" + std::to_string(1.0 / factor) + "*PTS";
        } else if (isReverse) {
            vf = "reverse";
        } else if (isFreeze) {
            vf = "tpad=stop_mode=clone:stop_duration=" + std::to_string(durSec);
        }
        if (!vf.empty()) { ff.push_back("-vf"); ff.push_back(vf); }
        ff.insert(ff.end(), {"-c:v", "libx264", "-pix_fmt", "yuv420p", "-preset", "veryfast", "-crf", "18"});
    } else {
        ff.push_back("-vn");
    }

    if (hasAudio && !isFreeze) {
        std::string af;
        if (isSpeed) {
            af = "atempo=" + std::to_string(factor);
        } else if (isReverse) {
            af = "areverse";
        } else if (isDenoise) {
            af = "afftdn=nr=" + std::to_string(req.parameter);
        } else if (isNormalize) {
            af = "loudnorm=I=" + std::to_string(req.parameter) + ":TP=-1.5:LRA=11";
        }
        if (!af.empty()) { ff.push_back("-af"); ff.push_back(af); }
        ff.insert(ff.end(), {"-c:a", hasVideo ? "aac" : "pcm_s16le", "-ar", "48000"});
    } else if (hasVideo) {
        ff.push_back("-an");
    }
    ff.push_back(pathToUtf8(outFile));

#ifdef _WIN32
    const int rc = runFfmpegWin(ff);
    if (rc != 0 || !std::filesystem::exists(outFile)) {
        return {{"ok", false}, {"code", "ffmpeg_failed"}, {"message", "FFmpeg derived processing failed"}, {"exitCode", rc}};
    }
#else
    return {{"ok", false}, {"code", "unsupported_platform"}, {"message", "Windows only"}};
#endif

    const auto probe = media::probeLocal(outFile);
    if (probe.duration <= 0) {
        return {{"ok", false}, {"code", "probe_derived_failed"}, {"message", "cannot probe derived media"}};
    }

    project::AssetVersionRecord derived;
    derived.assetVersionId = derivedId;
    derived.mediaObjectId = "mo-" + derivedId;
    derived.alias = asset->alias + " [" + req.action + "]";
    derived.isCurrent = true;
    derived.originalPath = pathToUtf8(outFile);
    derived.relativePath = "media/" + outFile.filename().string();
    derived.sha256 = project::sha256File(outFile);
    derived.byteSize = static_cast<int64_t>(std::filesystem::file_size(outFile, ec));
    derived.kind = hasVideo ? project::MediaKind::Video : project::MediaKind::Audio;
    derived.width = probe.width > 0 ? std::optional<int>(probe.width) : asset->width;
    derived.height = probe.height > 0 ? std::optional<int>(probe.height) : asset->height;
    derived.hasAudio = probe.audio;
    derived.sampleRate = probe.sampleRate > 0 ? std::optional<int>(probe.sampleRate) : asset->sampleRate;
    derived.channels = probe.channels > 0 ? std::optional<int>(probe.channels) : asset->channels;
    derived.timeBase = probe.timeBase;
    derived.durationTicks = probe.duration;
    store.upsertAsset(derived);

    const SourceTime newSrcStart{0, probe.timeBase};
    const int64_t targetTicks = std::min(probe.duration, mulDivRound(newFrames, seq.frameRate.den * probe.timeBase.den, seq.frameRate.num * probe.timeBase.num));
    const SourceTime newSrcEnd{std::max<int64_t>(1, targetTicks), probe.timeBase};

    EditBatch batch;
    batch.projectId = store.projectId();
    batch.sequenceId = req.sequenceId;
    batch.expectedRevision = (req.expectedRevision >= 0) ? req.expectedRevision : seq.revision;
    batch.requestId = req.requestId.empty() ? ("proc-" + derivedId) : req.requestId;
    batch.operations.emplace_back(DeleteClip{clip->clipId});
    batch.operations.emplace_back(InsertClip{
        clip->trackId, clip->clipId, derivedId, newRange, newSrcStart, newSrcEnd
    });
    if (clip->transform != Transform{}) {
        batch.operations.emplace_back(SetTransform{clip->clipId, clip->transform});
    }
    if (clip->audio != AudioParams{}) {
        batch.operations.emplace_back(SetAudioParams{clip->clipId, clip->audio});
    }

    const auto comm = store.commit(batch);

    // Record derivation mapping for bypass/revert traceability
    project::AnalysisRecord trace;
    trace.analysisId = "deriv-" + derivedId;
    trace.assetVersionId = derivedId;
    trace.kind = "derived_clip";
    trace.algorithmVersion = "ffmpeg-v1";
    trace.confidence = 1.0;
    trace.timeBase = probe.timeBase;
    trace.startPts = 0;
    trace.endPts = probe.duration;
    trace.payload = nlohmann::json{
        {"clipId", clip->clipId},
        {"action", req.action},
        {"parameter", req.parameter},
        {"originalAssetVersionId", clip->assetVersionId},
        {"originalSourceStart", {{"pts", clip->sourceStart.pts}, {"timeBase", {{"num", clip->sourceStart.timeBase.num}, {"den", clip->sourceStart.timeBase.den}}}}},
        {"originalSourceEnd", {{"pts", clip->sourceEnd.pts}, {"timeBase", {{"num", clip->sourceEnd.timeBase.num}, {"den", clip->sourceEnd.timeBase.den}}}}},
        {"derivedAssetVersionId", derivedId},
        {"derivedPath", pathToUtf8(outFile)}
    }.dump();
    store.upsertAnalysis(trace);

    nlohmann::json out = {{"ok", comm.ok}, {"revision", comm.newRevision}, {"receiptId", comm.receiptId}, {"undoToken", comm.undoToken}}; if (comm.error) out["error"] = {{"code", comm.error->code}, {"message", comm.error->message}};
    out["derivedAssetVersionId"] = derivedId;
    out["derivedPath"] = pathToUtf8(outFile);
    out["originalAssetVersionId"] = clip->assetVersionId;
    out["action"] = req.action;
    out["parameter"] = req.parameter;
    out["newTimeline"] = {{"begin", newRange.begin}, {"end", newRange.end}};
    return out;
}

nlohmann::json planDucking(project::ProjectStore& store,const Sequence& seq,const AudioDuckRequest& req,
                           std::vector<Command>& commands,const std::atomic_bool* cancel) try {
    const auto* dlgTrack = findTrack(seq, req.dialogueTrackId);
    const auto* musTrack = findTrack(seq, req.musicTrackId);
    if (!musTrack || musTrack->kind!=TrackKind::Audio || (!req.bypass &&
        (!dlgTrack || dlgTrack==musTrack || dlgTrack->kind!=TrackKind::Audio))) {
        return {{"ok", false}, {"code", "track_not_found"}, {"message", "dialogue or music track not found"}};
    }
    if (musTrack->locked) {
        return {{"ok", false}, {"code", "track_locked"}, {"message", "music track is locked"}};
    }
    if (req.expectedRevision>=0 && seq.revision!=req.expectedRevision)
        return {{"ok",false},{"code","revision_conflict"},{"message","工程已变更，请重新预演"}};
    if (!std::isfinite(req.duckGainDb) || req.duckGainDb< -48 || req.duckGainDb>0 ||
        req.fadeFrames<1 || req.fadeFrames>300)
        return {{"ok",false},{"code","invalid_duck"},{"message","请检查避让深度和缓变帧数"}};
    auto target=[&](const Clip& c){return req.musicClipId.empty() || c.clipId==req.musicClipId;};
    if (std::none_of(musTrack->clips.begin(),musTrack->clips.end(),target) && !req.musicClipId.empty())
        return {{"ok",false},{"code","clip_not_found"},{"message","请选择配乐片段"}};
    bool solo=false;
    for (const auto* tracks:{&seq.audioTracks,&seq.videoTracks}) for(const auto& t:*tracks) solo|=t.solo;
    std::vector<HalfOpenRange> active;
    if (!req.bypass && !dlgTrack->muted && (!solo || dlgTrack->solo)) for (const auto& c:dlgTrack->clips) {
        if (!c.enabled || c.audio.muted || c.pictureOnly || std::none_of(musTrack->clips.begin(),musTrack->clips.end(),
            [&](const Clip& m){return target(m) && c.timeline.overlaps(m.timeline);})) continue;
        const auto rec=store.getAsset(c.assetVersionId);
        if (!rec || !rec->originalPath) return {{"ok",false},{"code","media_offline"},{"message","请重连对白原件"}};
        const auto file=pathFromUtf8(*rec->originalPath);
        const auto streams=media::probeAudioStreams(file);
        const auto stream=std::find_if(streams.begin(),streams.end(),[&](const auto& s){return s.ordinal==c.audio.audioStreamIndex;});
        if (stream==streams.end()) return {{"ok",false},{"code","audio_stream_unavailable"},{"message","请检查对白音流"}};
        const int channel=c.audio.channel=="left"?0:c.audio.channel=="right"?1:-1;
        const auto levels=media::dialogueLevels(file,c.sourceStart,c.sourceEnd,seq.frameRate,stream->streamIndex,channel,cancel);
        if (levels.empty()) return {{"ok",false},{"code","audio_decode_failed"},{"message","未能读取对白音频"}};
        const auto start=ticksToProjectFrameDouble(c.sourceStart.pts,c.sourceStart.timeBase,seq.frameRate);
        const auto end=ticksToProjectFrameDouble(c.sourceEnd.pts,c.sourceEnd.timeBase,seq.frameRate);
        const SpeedMap map(c.speed,start,end);
        for (int64_t i=0;i<c.timeline.duration();++i) {
            if (cancel && cancel->load()) return {{"ok",false},{"code","cancelled"}};
            // The audio renderer emits silence for a hold. Its source sample
            // can still contain speech and must not open the sidechain.
            if (map.isHoldAtTimeline(i+.5)) continue;
            const auto source=map.sourceAtTimeline(i+.5);
            const auto pos=int64_t(std::floor(source-start));
            if (pos<0 || size_t(pos)>=levels.size()) continue;
            const auto gain=dlgTrack->gainDb+c.audio.gainDb+motionAt(c.transform,source).gainDb;
            // -48 dBFS frame RMS gate on the user's dialogue channel.
            if (levels[size_t(pos)]*std::pow(10.,gain/20.)<.0039810717) continue;
            const auto t=c.timeline.begin+i;
            if (!active.empty() && t<=active.back().end+2*req.fadeFrames) active.back().end=t+1;
            else active.push_back({t,t+1});
        }
    }
    auto bypassParams=nlohmann::json::array(),affected=nlohmann::json::array();
    auto envelopes=nlohmann::json::object(),spans=nlohmann::json::array();
    for (const auto& r:active) spans.push_back(toJson(r));
    for (const auto& mc:musTrack->clips) {
        if (!target(mc)) continue;
        auto next=mc.audio;
        auto& points=next.duck;
        points.clear();
        const auto length=mc.timeline.duration();
        auto add=[&](int64_t frame,double db) {
            if (points.empty() || points.back().frame<frame) points.push_back({frame,db});
        };
        for (const auto& span:active) if (auto overlap=mc.timeline.intersection(span)) {
            const auto a=overlap->begin-mc.timeline.begin,b=overlap->end-mc.timeline.begin;
            if (a>0) {add(0,0);add(std::max<int64_t>(0,a-req.fadeFrames),0);}
            add(a,req.duckGainDb);
            add(b,req.duckGainDb);
            if (b<length) add(std::min(length,b+req.fadeFrames),0);
        }
        if (!points.empty()) add(length,0);
        if (points.empty() && mc.audio.duck.empty()) continue;
        envelopes[mc.clipId]=points;
        bypassParams.push_back({
            {"clipId", mc.clipId},
            {"previousDuck",mc.audio.duck},
            {"previousGainDb", mc.audio.gainDb},
            {"previousFadeInFrames", mc.audio.fadeInFrames},
            {"previousFadeOutFrames", mc.audio.fadeOutFrames}
        });
        if (next!=mc.audio) commands.emplace_back(SetAudioParams{mc.clipId,next});
        affected.push_back(mc.clipId);
    }
    return {{"ok",true},{"duckedClips",affected},{"envelopes",envelopes},{"activeRanges",spans},
            {"bypassParams",bypassParams},{"previewOnly",req.previewOnly},{"revision",seq.revision},
            {"unchangedRevision",seq.revision}};
} catch(const std::exception& e) {
    return {{"ok",false},{"code","dialogue_analysis_failed"},{"message",e.what()}};
}

nlohmann::json duckMusicUnderDialogue(project::ProjectStore& store, const AudioDuckRequest& req) {
    using J=nlohmann::json;
    auto refuse=[](const std::string& code){ return J{{"ok",false},{"code",code}}; };
    const auto seq=store.loadSequence(req.sequenceId);
    RoughCutRun runs(store);
    const auto active=runs.activeForSequence(seq.sequenceId);
    if (active ? active->runId!=req.runId || !runs.isWritable(req.runId) : !req.runId.empty())
        return refuse("managed_write_refused");
    if (active && (req.expectedRevision<0 || req.requestId.empty() ||
        (!runs.workspaceId(req.runId).empty() && !runs.confirmed(req.runId))))
        return refuse("managed_write_refused");
    if (req.expectedRevision>=0 && req.expectedRevision!=seq.revision)
        return refuse("revision_conflict");

    const auto* music=findTrack(seq,req.musicTrackId);
    const auto* dialogue=findTrack(seq,req.dialogueTrackId);
    if (active) {
        if (!music || music->kind!=TrackKind::Audio || (!req.bypass &&
            (!dialogue || dialogue==music || dialogue->kind!=TrackKind::Audio)))
            return refuse("track_not_found");
        // Restrict both the edited clips and the level detector to this run's
        // committed placements. A copied clip or a replacement is not a grant.
        std::map<Id,J> beds,voices;
        auto links=project::prepare(store.raw(),"SELECT kind,placement FROM roughcut_audio_link "
            "WHERE run_id=? AND state='committed' AND placement IS NOT NULL");
        project::bindText(links.get(),1,req.runId);
        while (sqlite3_step(links.get())==SQLITE_ROW) {
            const auto kind=project::columnText(links.get(),0);
            if (kind!="music" && kind!="speech") continue;
            const auto placement=J::parse(project::columnText(links.get(),1));
            (kind=="music"?beds:voices).emplace(placement.at("clipId").get<Id>(),placement);
        }
        auto matches=[&](const std::map<Id,J>& placements,const Track& track,const Clip& clip) {
            const auto it=placements.find(clip.clipId);
            if (it==placements.end()) return false;
            const auto& row=it->second;
            if (row.at("assetVersionId")!=clip.assetVersionId || row.at("trackId")!=track.trackId ||
                row.at("begin")!=clip.timeline.begin || row.at("end")!=clip.timeline.end) return false;
            const auto rec=store.getAsset(clip.assetVersionId);
            return rec && rec->originalPath && rec->sha256 && row.at("source").at("sha256")==*rec->sha256 &&
                   project::sha256File(pathFromUtf8(*rec->originalPath))==*rec->sha256;
        };
        bool targeted=false;
        for (const auto& bed:music->clips) {
            if (!req.musicClipId.empty() && bed.clipId!=req.musicClipId) continue;
            if (!matches(beds,*music,bed)) return refuse("duck_target_mismatch");
            targeted=true;
        }
        if (!targeted) return refuse("clip_not_found");
        if (!req.bypass) for (const auto& voice:dialogue->clips) {
            if (!voice.enabled || voice.audio.muted || voice.pictureOnly) continue;
            const bool overlaps=std::any_of(music->clips.begin(),music->clips.end(),[&](const Clip& bed) {
                return (req.musicClipId.empty() || bed.clipId==req.musicClipId) &&
                       bed.timeline.overlaps(voice.timeline);
            });
            if (overlaps && !matches(voices,*dialogue,voice)) return refuse("duck_target_mismatch");
        }
    }

    EditBatch batch;
    batch.projectId=store.projectId();
    batch.sequenceId=seq.sequenceId;
    if (active) batch.runId=req.runId;
    batch.expectedRevision=seq.revision;
    batch.requestId=req.requestId.empty()?("duck-"+req.musicTrackId+"-r"+std::to_string(seq.revision)):req.requestId;
    auto out=planDucking(store,seq,req,batch.operations);
    if (!out.at("ok").get<bool>()) return out;
    J regions=J::array();
    for (const auto& bed:music->clips) {
        if (!out.at("envelopes").contains(bed.clipId)) continue;
        for (const auto& interval:out.at("activeRanges")) {
            const auto left=std::max(bed.timeline.begin,interval.at("begin").get<int64_t>());
            const auto right=std::min(bed.timeline.end,interval.at("end").get<int64_t>());
            if (left<right) regions.push_back({{"clipId",bed.clipId},{"begin",left},{"end",right}});
        }
    }
    out["regions"]=regions;
    const auto proof="duck-"+project::sha256Bytes(J::array({
        pathToUtf8(store.root()),batch.projectId,batch.sequenceId,batch.expectedRevision,
        req.runId,batch.requestId,req.musicTrackId,req.musicClipId,req.dialogueTrackId,
        req.duckGainDb,req.fadeFrames,req.bypass,regions,out.at("activeRanges"),out.at("envelopes"),
        out.at("bypassParams"),toJson(*music),dialogue?toJson(*dialogue):J(nullptr)}).dump());
    if (active && !req.previewOnly && proof!=req.previewRef) return refuse("stale_preview");
    if (batch.operations.empty()) {
        if (req.previewOnly) out["previewRef"]=proof;
        return out;
    }
    if (req.previewOnly) {
        J changes=J::array();
        const auto pr=store.preview(batch,nullptr,nullptr,&changes);
        out["ok"]=pr.ok;
        if (pr.error) out["error"]={{"code",pr.error->code},{"message",pr.error->message}};
        if (pr.ok) {
            if (active && !runs.preview(req.runId,batch.requestId,seq.revision,changes,true).value("ok",false))
                return refuse("managed_write_refused");
            out["previewRef"]=proof;
        }
        return out;
    }
    auto comm=store.commit(batch);
    if (comm.ok && !active && !music->clips.empty()) {
        project::AnalysisRecord rec;
        rec.analysisId = "duck-" + batch.requestId;
        rec.assetVersionId = music->clips.front().assetVersionId;
        rec.kind = "audio_duck_bypass";
        rec.algorithmVersion = "manduo-duck-v2";
        rec.confidence = 1.0;
        rec.payload = J{{"bypassParams", out.at("bypassParams")}, {"duckGainDb", req.duckGainDb}}.dump();
        store.upsertAnalysis(rec);
    }
    out.erase("unchangedRevision");
    out.update({{"ok",comm.ok},{"revision",comm.newRevision},{"receiptId",comm.receiptId},{"undoToken",comm.undoToken}});
    if (comm.error) out["error"]={{"code",comm.error->code},{"message",comm.error->message}};
    return out;
}

nlohmann::json exportCaptionsSidecar(const project::ProjectStore& store, const CaptionExportRequest& req) {
    return exportCaptionsSidecar(store.renderSequence(req.sequenceId),req);
}

nlohmann::json exportCaptionsSidecar(const Sequence& seq, const CaptionExportRequest& req) {
    if (req.format != "srt" && req.format != "vtt") {
        return {{"ok", false}, {"code", "invalid_format"}, {"message", "format must be srt or vtt"}};
    }
    if (req.outputPath.empty()) {
        return {{"ok", false}, {"code", "missing_output_path"}, {"message", "outputPath is required"}};
    }
    auto cues = seq.captions;
    std::stable_sort(cues.begin(), cues.end(), [](const Cue& a, const Cue& b) { return a.begin < b.begin; });

    const bool useRange = req.rangeEndFrame > req.rangeBeginFrame;
    const bool isVtt = req.format == "vtt";
    std::ostringstream oss;
    if (isVtt) oss << "WEBVTT\n\n";
    int exported = 0;
    int skippedTitles = 0;

    for (const auto& c : cues) {
        if (!c.isSubtitle()) { ++skippedTitles; continue; }
        if (c.text.empty() || c.end <= c.begin) continue;
        if (!req.languageFilter.empty() && c.language != req.languageFilter) continue;
        int64_t b = c.begin;
        int64_t e = c.end;
        if (useRange) {
            if (e <= req.rangeBeginFrame || b >= req.rangeEndFrame) continue;
            b = std::max(b, req.rangeBeginFrame) - req.rangeBeginFrame;
            e = std::min(e, req.rangeEndFrame) - req.rangeBeginFrame;
            if (e <= b) continue;
        }
        std::string txt = c.text;
        for (size_t pos = 0; (pos = txt.find("\n\n", pos)) != std::string::npos; pos += 2) {
            txt.replace(pos, 2, "\n \n");
        }
        oss << (++exported) << "\n"
            << formatCaptionTime(b, seq.frameRate, isVtt) << " --> "
            << formatCaptionTime(e, seq.frameRate, isVtt) << "\n"
            << txt << "\n\n";
    }

    if (exported == 0) {
        return {{"ok", false}, {"code", "no_captions"}, {"message", "no exportable non-title captions in range"},
                {"skippedTitles", skippedTitles}};
    }

    const auto outPath = std::filesystem::path(pathFromUtf8(req.outputPath));
    std::error_code ec;
    if (outPath.has_parent_path()) std::filesystem::create_directories(outPath.parent_path(), ec);
    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        return {{"ok", false}, {"code", "write_failed"}, {"message", "cannot open caption output file"}};
    }
    const auto body = oss.str();
    out.write(body.data(), static_cast<std::streamsize>(body.size()));
    out.close();

    return {
        {"ok", true},
        {"format", req.format},
        {"outputPath", pathToUtf8(outPath)},
        {"exportedCount", exported},
        {"skippedTitles", skippedTitles},
        {"rangeOffsetFrames", useRange ? req.rangeBeginFrame : 0},
        {"bytes", static_cast<int64_t>(body.size())}
    };
}

nlohmann::json inspectVisualPackaging(const project::ProjectStore& store, const std::string& sequenceId) {
    const auto seq = store.loadSequence(sequenceId);
    nlohmann::json clips = nlohmann::json::array();
    nlohmann::json missingDeps = nlohmann::json::array();

    for (const auto& t : seq.videoTracks) {
        for (const auto& c : t.clips) {
            const auto asset = store.getAsset(c.assetVersionId);
            bool offline = true;
            if (asset) {
                if (asset->originalPath && std::filesystem::exists(pathFromUtf8(*asset->originalPath))) offline = false;
                else if (asset->relativePath && std::filesystem::exists(store.root() / pathFromUtf8(*asset->relativePath))) offline = false;
            }
            if (offline) {
                missingDeps.push_back({{"clipId", c.clipId}, {"kind", "media"}, {"detail", "source media offline"}});
            }
            const bool hasReframe = c.transform.cropLeft > 0 || c.transform.cropTop > 0 ||
                                    c.transform.cropRight > 0 || c.transform.cropBottom > 0 ||
                                    c.transform.scale != 1.0 || c.transform.x != 0.0 || c.transform.y != 0.0;
            const bool hasColor = c.transform.brightness != 0.0 || c.transform.contrast != 1.0 ||
                                  c.transform.saturation != 1.0 || c.transform.temperature != 0.0;
            clips.push_back({
                {"clipId", c.clipId},
                {"trackId", t.trackId},
                {"assetVersionId", c.assetVersionId},
                {"rotationDeg", c.transform.rotationDeg},
                {"hasReframe", hasReframe},
                {"hasColor", hasColor},
                {"keyframeCount", static_cast<int64_t>(c.transform.keys.size())},
                {"hasSpeedCurve", bool(c.speed && !c.speed->keys.empty())},
                {"speedKeyframeCount", c.speed ? static_cast<int64_t>(c.speed->keys.size()) : int64_t{0}},
                {"speedDurationMode", c.speed ? c.speed->durationMode : std::string{"ripple"}},
                {"currentDurationFrames", c.timeline.duration()},
                {"fadeIn", c.transform.fadeIn},
                {"fadeOut", c.transform.fadeOut},
                {"background", c.transform.background},
                {"offline", offline}
            });
        }
    }

    // Check caption fonts (explicitly report if a custom font file path was specified and is missing)
    for (size_t i = 0; i < seq.captions.size(); ++i) {
        const auto& cue = seq.captions[i];
        if (!cue.font.empty() && (cue.font.find('/') != std::string::npos || cue.font.find('\\') != std::string::npos)) {
            if (!std::filesystem::exists(std::filesystem::path(pathFromUtf8(cue.font)))) {
                missingDeps.push_back({{"captionIndex", static_cast<int64_t>(i)}, {"kind", "font"}, {"detail", cue.font}});
            }
        }
    }

    return {
        {"ok", missingDeps.empty()},
        {"sequenceId", seq.sequenceId},
        {"revision", seq.revision},
        {"width", seq.width},
        {"height", seq.height},
        {"colorSpace", seq.colorSpace},
        {"clips", clips},
        {"missingDependencies", missingDeps}
    };
}


nlohmann::json planTransition(project::ProjectStore& store,const Sequence& seq,
                              const TransitionRequest& req,std::vector<Command>& ops) {
    using J=nlohmann::json;
    const auto* focus=findClip(seq,req.outgoingClipId);
    if (!focus) return {{"ok",false},{"code","clip_not_found"}};
    const auto& type=req.type;
    if (req.durationFrames<0 || (type!="dissolve" && type!="black" && type!="white" &&
        type!="wipe" && type!="audio" && type!="remove"))
        return {{"ok",false},{"code","invalid_arguments"}};
    const auto cut=focus->timeline.end;
    auto id=focus->transform.transition.id;
    if (id.empty()) id="transition-"+focus->clipId+"-"+std::to_string(seq.revision);
    int64_t available=focus->timeline.duration();
    bool attached=false;
    for (const auto* lanes:{&seq.videoTracks,&seq.audioTracks}) for (const auto& track:*lanes)
        for (const auto& c:track.clips) {
            if (focus->clipId!=c.clipId && (!focus->linkGroupId || focus->linkGroupId!=c.linkGroupId)) continue;
            if (track.locked || !c.enabled || c.timeline.end!=cut) return {{"ok",false},{"code","track_locked"}};
            auto image=c.transform;
            if (type=="remove" || (type=="audio" && track.kind==TrackKind::Video)) {
                if (!image.transition.id.empty()) {
                    image.transition={};
                    ops.emplace_back(SetTransform{c.clipId,image});
                }
                continue;
            }
            auto it=std::find_if(track.clips.begin(),track.clips.end(),[&](const auto& n){return n.enabled && n.timeline.begin==cut;});
            if (it==track.clips.end()) return {{"ok",false},{"code","no_adjacent_clip"}};
            auto asset=store.getAsset(it->assetVersionId);
            if (!asset) return {{"ok",false},{"code","asset_not_found"}};
            const bool still=asset->kind==project::MediaKind::Image;
            available=std::min(available,c.timeline.duration());
            if (!still) available=std::min(available,ticksToProjectFrame(it->sourceStart.pts,it->sourceStart.timeBase,seq.frameRate));
            image.transition={id,it->clipId,track.kind==TrackKind::Audio?"audio":type,req.durationFrames,still};
            ops.emplace_back(SetTransform{c.clipId,image});
            attached=true;
        }
    if (ops.empty() || (!attached && type!="remove")) return {{"ok",false},{"code","no_component"}};
    if (req.durationFrames>available && type!="remove")
        return {{"ok",false},{"code","insufficient_headroom"},{"availableFrames",available},{"requestedFrames",req.durationFrames}};
    return J{{"ok",true},{"transitionId",id},{"availableFrames",available},{"cutFrame",cut},{"durationFrames",req.durationFrames}};
}

nlohmann::json addTransitionHeadless(project::ProjectStore& store,const TransitionRequest& req) {
    if (!req.durationFrames && req.type!="remove") return {{"ok",false},{"code","invalid_arguments"}};
    const auto seq=store.loadSequence(req.sequenceId);
    EditBatch batch;
    auto result=planTransition(store,seq,req,batch.operations);
    if (!result.value("ok",false)) return result;
    batch.projectId=store.projectId();
    batch.sequenceId=req.sequenceId;
    batch.expectedRevision=req.expectedRevision>=0?req.expectedRevision:seq.revision;
    batch.requestId=req.requestId.empty()?"trans-"+req.outgoingClipId+"-"+std::to_string(seq.revision):req.requestId;
    const auto comm=store.commit(batch);
    if (!comm.ok) return {{"ok",false},{"code",comm.error?comm.error->code:"commit_failed"},
                          {"message",comm.error?comm.error->message:"transition commit failed"}};
    result["revision"]=comm.newRevision;
    result["undoToken"]=comm.undoToken;
    return result;
}

}  // namespace manduo::application
