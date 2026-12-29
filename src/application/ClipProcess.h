#pragma once
#include "project/ProjectStore.h"
#include <filesystem>
#include <atomic>
#include <nlohmann/json.hpp>
#include <string>

namespace manduo::application {

struct ClipProcessRequest {
    std::string sequenceId{};
    std::string clipId;
    std::string action;       // "speed" | "reverse" | "freeze" | "denoise" | "normalize"
    double parameter{1.0};    // speed: 0.5..2.0, denoise: 0.01..97, normalize: -36..-5 LUFS
    bool preservePitch{true};
    int64_t expectedRevision{-1};
    std::string requestId;
    std::string ffmpegExecutable{"ffmpeg"};
};

/** T14 / B03 & T16 / C02: Headless FFmpeg derived clip processing (speed, reverse, freeze,
    denoise, normalize). Preserves original asset & records derivation mapping in analysis
    so bypass/revert is always possible. */
nlohmann::json processClipHeadless(project::ProjectStore& store, const ClipProcessRequest& req);

struct TransitionRequest {
    std::string sequenceId{};
    std::string outgoingClipId;
    int64_t durationFrames{12};
    int64_t expectedRevision{-1};
    std::string requestId;
    std::string type{"dissolve"};
};
nlohmann::json planTransition(project::ProjectStore&,const Sequence&,const TransitionRequest&,std::vector<Command>&);

/** T14 / B03: Headless dissolve/crossfade transition reusing Backend::transitionFrames
    headroom validation. Refuses insufficient headroom on either side without substituting a hard cut. */
nlohmann::json addTransitionHeadless(project::ProjectStore& store, const TransitionRequest& req);

struct AudioDuckRequest {
    std::string sequenceId{};
    std::string dialogueTrackId{"A1"};
    std::string musicTrackId{"A2"};
    double duckGainDb{-12.0};
    int64_t fadeFrames{6};
    bool previewOnly{false};
    int64_t expectedRevision{-1};
    std::string requestId;
    std::string musicClipId;
    bool bypass{false};
    std::string runId;
    std::string previewRef;
};

nlohmann::json planDucking(project::ProjectStore&,const Sequence&,const AudioDuckRequest&,
                           std::vector<Command>&,const std::atomic_bool* cancel=nullptr);

/** T16 / C02: Dialogue-over-music ducking & stem loudness inspection. Preserves prior
    parameters in analysis so bypass comparison and revert are exact. */
nlohmann::json duckMusicUnderDialogue(project::ProjectStore& store, const AudioDuckRequest& req);

struct CaptionExportRequest {
    std::string sequenceId{};
    std::string format{"srt"};   // "srt" | "vtt"
    std::string outputPath;
    int64_t rangeBeginFrame{0};  // optional range export offset
    int64_t rangeEndFrame{0};    // 0 = full sequence
    std::string languageFilter;  // empty = all non-title visible captions
};

/** T17 / C03: Export sidecar SRT/VTT captions excluding title cues, with exact range timecode offset. */
nlohmann::json exportCaptionsSidecar(const project::ProjectStore& store, const CaptionExportRequest& req);
nlohmann::json exportCaptionsSidecar(const Sequence& seq, const CaptionExportRequest& req);

/** T18 / C04: Inspect per-clip visual parameters (rotation, reframe/crop, color, keyframes)
    and check font/LUT/effect dependencies, explicitly reporting any missing dependencies per clip. */
nlohmann::json inspectVisualPackaging(const project::ProjectStore& store, const std::string& sequenceId = {});

}  // namespace manduo::application
