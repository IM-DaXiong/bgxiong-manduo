#include "media/FrameConvert.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

namespace manduo::media {
namespace {

AVPixelFormat normalizeDeprecatedYuvJ(AVPixelFormat fmt, bool& fullRange) {
    switch (fmt) {
        case AV_PIX_FMT_YUVJ420P: fullRange = true; return AV_PIX_FMT_YUV420P;
        case AV_PIX_FMT_YUVJ422P: fullRange = true; return AV_PIX_FMT_YUV422P;
        case AV_PIX_FMT_YUVJ444P: fullRange = true; return AV_PIX_FMT_YUV444P;
        case AV_PIX_FMT_YUVJ440P: fullRange = true; return AV_PIX_FMT_YUV440P;
        case AV_PIX_FMT_YUVJ411P: fullRange = true; return AV_PIX_FMT_YUV411P;
        default: return fmt;
    }
}

int colorspaceForFrame(const AVFrame* fr) {
    if (!fr) return SWS_CS_ITU709;
    switch (fr->colorspace) {
        case AVCOL_SPC_BT709: return SWS_CS_ITU709;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M: return SWS_CS_ITU601;
        case AVCOL_SPC_SMPTE240M: return SWS_CS_SMPTE240M;
        case AVCOL_SPC_BT2020_NCL:
        case AVCOL_SPC_BT2020_CL: return SWS_CS_BT2020;
        default:
            return (fr->height >= 720) ? SWS_CS_ITU709 : SWS_CS_ITU601;
    }
}

}  // namespace

bool convertAvFrameToRgbScaled(const AVFrame* fr, int maxW, int maxH,
                               std::vector<uint8_t>& outRgb, int& outW, int& outH,
                               bool exactSize) {
    return FrameScaler{}.convert(fr, maxW, maxH, outRgb, outW, outH, exactSize);
}

FrameScaler::~FrameScaler() {
    sws_freeContext(context_);
}

bool FrameScaler::convert(const AVFrame* fr, int maxW, int maxH,
                          std::vector<uint8_t>& outRgb, int& outW, int& outH, bool exactSize) {
    if (!fr || fr->width <= 0 || fr->height <= 0 || !fr->data[0]) return false;
    const int sw = fr->width;
    const int sh = fr->height;
    int tw = sw;
    int th = sh;
    if (exactSize && maxW > 0 && maxH > 0) {
        tw = std::max(2, maxW);
        th = std::max(2, maxH);
    } else if ((maxW > 0 && sw > maxW) || (maxH > 0 && sh > maxH)) {
        const double sx = (maxW > 0) ? static_cast<double>(maxW) / static_cast<double>(sw) : 1.0;
        const double sy = (maxH > 0) ? static_cast<double>(maxH) / static_cast<double>(sh) : 1.0;
        const double s = std::min(sx, sy);
        tw = std::max(2, static_cast<int>(std::floor(sw * s)) & ~1);
        th = std::max(2, static_cast<int>(std::floor(sh * s)) & ~1);
    }

    const auto rawFmt = static_cast<AVPixelFormat>(fr->format);
    if (rawFmt == AV_PIX_FMT_NONE) return false;
    bool fullRange = (fr->color_range == AVCOL_RANGE_JPEG);
    const AVPixelFormat srcFmt = normalizeDeprecatedYuvJ(rawFmt, fullRange);

    context_ = sws_getCachedContext(context_, sw, sh, srcFmt, tw, th, AV_PIX_FMT_RGB24,
                                     exactSize ? SWS_FAST_BILINEAR : SWS_BILINEAR,
                                     nullptr, nullptr, nullptr);
    if (!context_) return false;

    const int* srcCoeffs = sws_getCoefficients(colorspaceForFrame(fr));
    const int* dstCoeffs = sws_getCoefficients(SWS_CS_ITU709);
    const int srcRange = fullRange ? 1 : 0;
    const int dstRange = 1;
    sws_setColorspaceDetails(context_, srcCoeffs, srcRange, dstCoeffs, dstRange, 0, 1 << 16, 1 << 16);

    outW = tw;
    outH = th;
    outRgb.assign(static_cast<size_t>(tw) * static_cast<size_t>(th) * 3, 0);
    uint8_t* dstData[4] = { outRgb.data(), nullptr, nullptr, nullptr };
    int dstStride[4] = { tw * 3, 0, 0, 0 };

    const int rows = sws_scale(context_, fr->data, fr->linesize, 0, sh, dstData, dstStride);
    return rows > 0;
}

double estimateHorizontalSaliencyCenter(const std::vector<uint8_t>& rgb, int w, int h) {
    if (w < 4 || h < 4 || rgb.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 3) {
        return 0.5;
    }
    const int stepY = std::max(1, h / 64);
    const int stepX = std::max(1, w / 96);
    double weightedSum = 0.0;
    double totalWeight = 0.0;
    for (int y = stepY; y + stepY < h; y += stepY) {
        for (int x = stepX; x + stepX < w; x += stepX) {
            const size_t o = (static_cast<size_t>(y) * w + x) * 3;
            const size_t oL = (static_cast<size_t>(y) * w + (x - stepX)) * 3;
            const size_t oR = (static_cast<size_t>(y) * w + (x + stepX)) * 3;
            const size_t oU = (static_cast<size_t>(y - stepY) * w + x) * 3;
            const size_t oD = (static_cast<size_t>(y + stepY) * w + x) * 3;
            const int lL = (rgb[oL] * 3 + rgb[oL + 1] * 6 + rgb[oL + 2]) / 10;
            const int lR = (rgb[oR] * 3 + rgb[oR + 1] * 6 + rgb[oR + 2]) / 10;
            const int lU = (rgb[oU] * 3 + rgb[oU + 1] * 6 + rgb[oU + 2]) / 10;
            const int lD = (rgb[oD] * 3 + rgb[oD + 1] * 6 + rgb[oD + 2]) / 10;
            const int lC = (rgb[o] * 3 + rgb[o + 1] * 6 + rgb[o + 2]) / 10;
            (void)lC;
            const double gx = std::abs(lR - lL);
            const double gy = std::abs(lD - lU);
            const double nx = static_cast<double>(x) / static_cast<double>(w);
            // Mild center bias avoids jumping to noisy edges.
            const double centerBias = 1.0 - 0.35 * std::abs(nx - 0.5) * 2.0;
            const double weight = (gx + gy) * centerBias;
            weightedSum += nx * weight;
            totalWeight += weight;
        }
    }
    if (totalWeight <= 1e-6) return 0.5;
    return std::clamp(weightedSum / totalWeight, 0.0, 1.0);
}

}  // namespace manduo::media
