#pragma once

#include <cstdint>
#include <vector>

struct AVFrame;
struct SwsContext;

namespace manduo::media {

// A single decode pass owns one scaler. Never share it across requests or threads.
class FrameScaler {
public:
    FrameScaler() = default;
    FrameScaler(const FrameScaler&) = delete;
    FrameScaler& operator=(const FrameScaler&) = delete;
    ~FrameScaler();
    bool convert(const AVFrame* frame, int maxW, int maxH, std::vector<uint8_t>& rgb,
                 int& width, int& height, bool exactSize);
private:
    SwsContext* context_ = nullptr;
};

// Converts any FFmpeg pixel format (including 10-bit 4:2:2/4:2:0, P010, NV12, YUVJ*, RGB/BGR)
// to tightly packed 24-bit RGB using libswscale.
bool convertAvFrameToRgbScaled(const AVFrame* fr, int maxW, int maxH,
                               std::vector<uint8_t>& outRgb, int& outW, int& outH,
                               bool exactSize = false);

// Computes a lightweight edge-gradient horizontal saliency center in [0, 1]
// for 16:9 -> 9:16 safe-frame cropping without heavy ML dependencies.
double estimateHorizontalSaliencyCenter(const std::vector<uint8_t>& rgb, int w, int h);

}  // namespace manduo::media
