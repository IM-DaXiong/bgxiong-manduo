#pragma once
#include "project/ProjectStore.h"
#include <atomic>
#include <filesystem>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace manduo::application {

// Read-only model discovery. Does not open a project, extract audio or start inference.
nlohmann::json listSpeechModels();
nlohmann::json listSubtitleModels();
std::string discoverAny2Text();
std::string readDesktopSubtitleGrant();

struct SpeechAnalysisOptions {
    std::string assetVersionId;
    int audioStreamIndex{0};       // H02: explicit audio stream selection (0:a:<index>)
    double startSec{0.0};
    double durationSec{0.0};       // 0 = to end of media
    std::string language{"zh"};
    std::string modelId;           // Optional installed Any2Text configuration ID
    std::string sourceId;          // empty/bigbear uses Any2Text; otherwise a custom source id
    std::string configRevision;    // Frozen catalog revision for this batch
    bool desktopSubtitle{false};   // Desktop timeline recognition; CLI/MCP stay local-only
    std::string asrCommand;        // executable path for Any2Text stdio JSON-RPC service
    std::vector<std::string> asrArgs;
    std::string ffmpegExecutable{"ffmpeg"};
    bool saveToAnalysis{true};
    bool cancelBeforeWrite{false}; // for late-write refusal testing
    std::string channel{"stereo"};
};

// Read-only draft. An explicit setCaptions commit is the only write.
using SpeechProgress = std::function<void(int done, int total, const std::string& stage)>;
nlohmann::json timelineSpeech(project::ProjectStore&, const nlohmann::json& selection,
                              SpeechAnalysisOptions, const std::atomic_bool* cancel,
                              const SpeechProgress& progress = {});

/** T10 / A04 / H02: Headless speech extraction + Any2Text JSON-RPC stdio client.
    Only sends the selected audio stream & range; preserves language, transcript,
    sentence/word segments, speaker, manual overrides, unknowns & capabilityGaps.
    Cleans up temporary WAV after release; never writes empty captions. */
nlohmann::json runSpeechAnalysis(project::ProjectStore& store,
                                 const SpeechAnalysisOptions& opts,
                                 const std::atomic_bool* externalCancel = nullptr);

/** Apply a manual revision to a stored speech transcript analysis record without losing original text. */
nlohmann::json reviseSpeechSegment(project::ProjectStore& store,
                                   const std::string& analysisId,
                                   int segmentIndex,
                                   const std::string& revisedText,
                                   const std::string& speaker = {},
                                   const std::string& note = {});

}  // namespace manduo::application
