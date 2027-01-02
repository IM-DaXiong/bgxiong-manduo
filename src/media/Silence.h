#pragma once

#include "domain/Model.h"
#include <atomic>
#include <filesystem>
#include <vector>

namespace manduo::media {

struct SilenceOptions {
    int track = 1;
    int thresholdDb = -40;
    int headFrames = 3;
    int tailFrames = 5;
    int minFrames = 12;
};

// Absolute half-open timeline ranges to remove. Run on a worker with a frozen clip.
std::vector<HalfOpenRange> detectSilence(const std::filesystem::path& path, const Clip& clip,
                                         Rational fps, SilenceOptions options,
                                         const std::atomic_bool* cancel);
}
