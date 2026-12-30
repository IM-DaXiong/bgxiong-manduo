#pragma once
#include "media/Engine.h"
#include "media/MediaProbe.h"
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace manduo::media {

std::string mediaInputsDigest(const MediaInputs& inputs);

nlohmann::json readSourceFrames(const std::filesystem::path& file,
                                const std::filesystem::path& cacheDir,
                                const std::string& assetVersionId,
                                const std::vector<int64_t>& frames,
                                int maxDimension = 640,
                                bool makeContactSheet = false,
                                Engine* sharedEngine = nullptr,
                                const std::string& format = "jpeg",
                                bool labelTiles = false,
                                const std::string& tilePrefix = "",
                                const std::string& previewLut = "none");

nlohmann::json readSourceAudioWav(const std::filesystem::path& file,
                                  const std::filesystem::path& outputWav,
                                  const std::string& assetVersionId,
                                  double startSec = 0.0,
                                  double durationSec = 5.0,
                                  int audioStreamIndex = -1, const std::string& channel = "stereo");

nlohmann::json analyzeSourceAudio(const std::filesystem::path& file,
                                  const std::string& assetVersionId,
                                  double startSec = 0.0,
                                  double durationSec = 0.0,
                                  int buckets = 64,
                                  int audioStreamIndex = -1, const std::string& channel = "stereo",
                                  bool includeBeats = false);

nlohmann::json reviewProgramFrames(const Sequence& sequence,
                                   const MediaInputs& mediaInputs,
                                   const std::filesystem::path& cacheDir,
                                   const std::vector<int64_t>& frames,
                                   int maxDimension = 640,
                                   bool makeContactSheet = false,
                                   Engine* cachedEngine = nullptr,
                                   const std::string& format = "jpeg",
                                   bool labelTiles = false,
                                   const std::string& previewLut = "none");

nlohmann::json reviewProgramRange(const Sequence& sequence,
                                  const MediaInputs& mediaInputs,
                                  const std::filesystem::path& outputMp4,
                                  int64_t beginFrame,
                                  int64_t endFrame,
                                  Engine* cachedEngine = nullptr);

}  // namespace manduo::media
