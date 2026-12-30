#include "MusicAttach.h"
#include "domain/CommandApply.h"
#include "MusicBudget.h"
#include "RoughCutRun.h"
#include "common/PathUtf8.h"
#include "project/JsonCodec.h"
#include "project/Sha256.h"
#include <algorithm>
#include <cmath>
#include <filesystem>

namespace manduo::application {
namespace {

std::string clipIdFor(const std::string& requestId) {
    std::string id = "mus-";
    for (char ch : requestId) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
        id.push_back(ok ? ch : '_');
    }
    if (id.size() < 5) id += "clip";
    return id;
}

nlohmann::json timeBaseFor(const Rational& rate) {
    return {{"num", rate.den}, {"den", rate.num}};
}

}  // namespace

nlohmann::json attachMusic(project::ProjectStore& store, const nlohmann::json& args, const MusicEnvelopePlanner& planEnvelope) {
    const auto runId = args.value("runId", "");
    const auto sequenceId = args.value("sequenceId", "");
    const auto requestId = args.value("requestId", "");
    const bool standalone = runId.empty();

    if (standalone) {
        if (sequenceId.empty() || requestId.empty() || !args.contains("expectedRevision")) {
            return {{"ok", false}, {"attached", false}, {"error", {{"code", "invalid_attach"}, {"message", "sequenceId, requestId and expectedRevision are required"}}}};
        }
    } else {
        if (sequenceId.empty() || requestId.empty() || !args.contains("expectedRevision")) {
            return {{"ok", false}, {"attached", false}, {"error", {{"code", "invalid_attach"}, {"message", "runId, sequenceId, requestId and expectedRevision are required"}}}};
        }
        RoughCutRun runs(store);
        auto snap = runs.load(runId);
        if (!snap) {
            return {{"ok", false}, {"attached", false}, {"error", {{"code", "unknown_run"}, {"message", "run not found"}, {"nextAction", "Start a run or read manduo_run_status."}}}};
        }
        if (snap->sequenceId != sequenceId) {
            return {{"ok", false}, {"attached", false}, {"error", {{"code", "sequence_mismatch"}, {"message", "run is bound to " + snap->sequenceId}}}};
        }
        if (!runs.isWritable(runId)) {
            return {{"ok", true}, {"attached", false}, {"reason", "run_stopped_keep_host_history"}, {"run", RoughCutRun::toJson(*snap)}};
        }
        MusicRequest budget;
        budget.paid = args.value("paid", false);
        budget.budgetCents = args.value("budgetCents", 0);
        budget.quoteCents = args.value("quoteCents", 0);
        const auto decision = authorizeMusic(budget);
        if (!decision.ok) {
            return {{"ok", false}, {"attached", false}, {"error", {{"code", decision.code}, {"message", decision.message}}}};
        }
    }

    const auto mediaPath = args.value("mediaPath", "");
    const auto mediaFsPath = pathFromUtf8(mediaPath);
    std::error_code fsEc;
    if (mediaPath.empty() || !std::filesystem::is_regular_file(mediaFsPath, fsEc) || fsEc) {
        return {{"ok", false}, {"attached", false}, {"error", {{"code", "music_missing_file"}, {"message", "audio file is not readable"}}}};
    }
    if (!args.contains("durationSec") && !args.contains("durationFrames")) {
        return {{"ok", false}, {"attached", false}, {"error", {{"code", "duration_unknown"}, {"message", "pass durationSec or durationFrames; duration was not probed"}}}};
    }
    Sequence seq;
    try {
        seq = store.loadSequence(sequenceId);
    } catch (const std::exception& ex) {
        return {{"ok", false}, {"attached", false}, {"error", {{"code", "unknown_sequence"}, {"message", ex.what()}}}};
    }
    if (args["expectedRevision"].get<int64_t>() != seq.revision) {
        return {{"ok", false},
                {"attached", false},
                {"error", {{"code", "revision_conflict"},
                           {"message", "expected revision does not match the sequence"},
                           {"expected", args["expectedRevision"].get<int64_t>()},
                           {"actual", seq.revision},
                           {"nextAction", "Re-read the sequence revision and retry."}}}};
    }

    // Track selection: in standalone mode, pick explicit trackId, or reuse empty A_music/A2, or add A_music.
    std::string trackId = args.value("trackId", std::string{});
    if (trackId.empty()) {
        if (standalone) {
            if (const Track* am = findTrack(seq, "A_music"); am && !am->locked) {
                trackId = "A_music";
            } else if (const Track* a2 = findTrack(seq, "A2"); a2 && !a2->locked && a2->clips.empty()) {
                trackId = "A2";
            } else {
                trackId = "A_music";
            }
        } else {
            trackId = "A_music";
        }
    }
    const Track* existing = findTrack(seq, trackId);
    if (existing && existing->locked) {
        return {{"ok", false}, {"attached", false}, {"error", {{"code", "track_locked"}, {"message", "music track is locked"}}}};
    }
    int64_t timelineEnd = 0;
    for (const auto& track : seq.videoTracks) {
        for (const auto& clip : track.clips) timelineEnd = std::max(timelineEnd, clip.timeline.end);
    }
    int64_t frames = args.value("durationFrames", 0);
    if (frames <= 0) frames = static_cast<int64_t>(std::llround(args.value("durationSec", 0.0) * seq.frameRate.toDouble()));
    if (frames <= 0 || seq.frameRate.den == 0 || seq.frameRate.num <= 0) {
        return {{"ok", false}, {"attached", false}, {"error", {{"code", "duration_unknown"}, {"message", "could not map the audio duration onto the sequence frame rate"}}}};
    }
    const int64_t covered = timelineEnd > 0 ? std::min(frames, timelineEnd) : frames;
    const auto assetId = args.value("assetVersionId", "music-" + requestId);
    const auto existingAsset = store.getAsset(assetId);
    project::SoundInsertion sound;
    if (existingAsset) sound.asset = *existingAsset;
    if (!existingAsset || !existingAsset->hasAudio || !existingAsset->kind || existingAsset->durationTicks < frames) {
        project::AssetVersionRecord rec = existingAsset ? *existingAsset : project::AssetVersionRecord{};
        rec.assetVersionId = assetId;
        if (rec.alias.empty()) rec.alias = args.value("alias", assetId);
        rec.originalPath = pathToUtf8(std::filesystem::absolute(mediaFsPath));
        if (!rec.mediaObjectId || rec.mediaObjectId->empty()) rec.mediaObjectId = "media-" + assetId;
        rec.kind = project::MediaKind::Audio;
        rec.hasAudio = true;
        if (args.value("_probedSampleRate", 0) > 0) rec.sampleRate = args.value("_probedSampleRate", 0);
        if (args.value("_probedChannels", 0) > 0) rec.channels = args.value("_probedChannels", 0);
        if (args.value("_probedDurationTicks", int64_t{0}) > 0) {
            rec.durationTicks = args.value("_probedDurationTicks", int64_t{0});
            const int64_t tbNum = args.value("_probedTimeBaseNum", int64_t{0});
            const int64_t tbDen = args.value("_probedTimeBaseDen", int64_t{0});
            if (tbNum > 0 && tbDen > 0) rec.timeBase = Rational{tbNum, tbDen};
        } else if (rec.durationTicks < frames) {
            rec.timeBase = Rational{seq.frameRate.den, seq.frameRate.num};
            rec.durationTicks = frames;
        }
        sound.asset = std::move(rec);
    }

    const auto clipId = clipIdFor(requestId);
    nlohmann::json ops = nlohmann::json::array();
    if (!existing) ops.push_back({{"op", "addTrack"}, {"trackId", trackId}, {"kind", "audio"}});
    const bool replaceExisting = args.value("replaceExisting", standalone);
    if (args.contains("replaceClipId") && args["replaceClipId"].is_string()) {
        const auto replaceId = args["replaceClipId"].get<std::string>();
        if (!existing || existing->kind != TrackKind::Audio ||
            std::none_of(existing->clips.begin(), existing->clips.end(), [&](const auto& c) { return c.clipId == replaceId; })) {
            return {{"ok", false}, {"attached", false}, {"error", {{"code", "replace_target_missing"}, {"message", "replaceClipId is not on the sequence"}}}};
        }
        ops.push_back({{"op", "deleteClip"}, {"clipId", replaceId}});
    } else if (existing && !existing->clips.empty()) {
        if (standalone && replaceExisting) {
            for (const auto& c : existing->clips) {
                if (c.timeline.begin < covered && c.timeline.end > 0) {
                    ops.push_back({{"op", "deleteClip"}, {"clipId", c.clipId}});
                }
            }
        } else {
            return {{"ok", false},
                    {"attached", false},
                    {"error", {{"code", "music_track_occupied"},
                               {"message", trackId + " already has a clip"},
                               {"nextAction", "Pass replaceClipId to replace that music clip."}}}};
        }
    }

    const double fpsD = seq.frameRate.toDouble();
    const int64_t defaultFadeOut = standalone ? std::min<int64_t>(covered / 2, std::max<int64_t>(0, static_cast<int64_t>(std::llround(args.value("fadeOutSec", 1.5) * fpsD)))) : 0;
    const int64_t fadeInFrames = std::max<int64_t>(0, args.value("fadeInFrames", standalone ? std::min<int64_t>(covered / 4, static_cast<int64_t>(std::llround(args.value("fadeInSec", 0.3) * fpsD))) : int64_t{0}));
    const int64_t fadeOutFrames = std::max<int64_t>(0, args.value("fadeOutFrames", defaultFadeOut));

    const auto tb = timeBaseFor(seq.frameRate);
    ops.push_back({{"op", "insertClip"},
                   {"trackId", trackId},
                   {"clipId", clipId},
                   {"assetVersionId", assetId},
                   {"timeline", {{"begin", 0}, {"end", covered}}},
                   {"sourceStart", {{"pts", 0}, {"timeBase", tb}}},
                   {"sourceEnd", {{"pts", covered}, {"timeBase", tb}}}});
    ops.push_back({{"op", "setAudioParams"},
                   {"clipId", clipId},
                   {"audio", {{"gainDb", args.value("gainDb", -6.0)}, {"fadeInFrames", fadeInFrames}, {"fadeOutFrames", fadeOutFrames}, {"muted", false}}}});
    nlohmann::json batch = {{"projectId", store.projectId()},
                            {"sequenceId", sequenceId},
                            {"requestId", requestId},
                            {"expectedRevision", seq.revision},
                            {"operations", ops}};
    if (!standalone) batch["runId"] = runId;

    sound.proof = project::sha256Bytes(args.dump());
    sound.stage = [](sqlite3*) {};
    sound.checkBeforeCommit = [&] {
        if (!std::filesystem::is_regular_file(mediaFsPath)) throw std::runtime_error("music_missing_file");
    };
    auto command = manduo::batchFromJson(batch);
    nlohmann::json duck;
    if (standalone && planEnvelope) {
        // Measure against the proposed placement before persisting either operation.
        auto placement = applyBatch(seq, command.operations);
        if (!placement.ok) return {{"ok",false},{"attached",false},{"code",placement.error.code}};
        duck = planEnvelope(placement.sequence, trackId, clipId, command.operations);
        if (!duck.value("ok",false)) return {{"ok",false},{"attached",false},{"error",duck}};
    }
    const auto committed = store.commit(command, &sound);
    if (!committed.ok) {
        nlohmann::json error = {{"code", committed.error ? committed.error->code : "commit_failed"},
                                {"message", committed.error ? committed.error->message : "commit failed"}};
        if (committed.error && committed.error->expected) error["expected"] = *committed.error->expected;
        if (committed.error && committed.error->actual) error["actual"] = *committed.error->actual;
        return {{"ok", false}, {"attached", false}, {"error", error}};
    }

    nlohmann::json out = {
        {"ok", true},
        {"attached", true},
        {"standalone", standalone},
        {"revision", committed.newRevision},
        {"receiptId", committed.receiptId},
        {"clipId", clipId},
        {"trackId", trackId},
        {"coveredFrames", covered},
        {"fadeInFrames", fadeInFrames},
        {"fadeOutFrames", fadeOutFrames},
        {"trimmed", timelineEnd > 0 && frames > timelineEnd},
        {"shortfall", timelineEnd > 0 && frames < timelineEnd},
        {"coverage", {{"timelineEnd", timelineEnd}, {"musicFrames", frames}, {"coveredFrames", covered}}},
        {"frameRate", {{"num", seq.frameRate.num}, {"den", seq.frameRate.den}}},
    };
    out["undoToken"] = committed.undoToken;
    if (!duck.is_null()) {
        duck.erase("unchangedRevision");
        duck["revision"] = committed.newRevision;
        out["ducking"] = std::move(duck);
    }
    return out;
}

}  // namespace manduo::application
