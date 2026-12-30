#pragma once

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
}

namespace manduo::media {

// One decoder session owns the device. Only requested frames are downloaded:
// all frames for boundary analysis, just the selected PTS for representatives.
class ShotHardware {
public:
    ShotHardware() = default;
    ShotHardware(const ShotHardware&) = delete;
    ShotHardware& operator=(const ShotHardware&) = delete;
    ~ShotHardware() { av_frame_free(&staging_); }

    bool attach(AVCodecContext* dec, const AVCodec* codec, const AVCodecParameters* params) {
        if (params->width < 3000 ||
            (params->codec_id != AV_CODEC_ID_HEVC && params->codec_id != AV_CODEC_ID_H264) ||
            (params->format != AV_PIX_FMT_YUV420P10LE && params->format != AV_PIX_FMT_YUV420P))
            return false;

        for (int i = 0; const auto* cfg = avcodec_get_hw_config(codec, i); ++i) {
            if (cfg->device_type != AV_HWDEVICE_TYPE_D3D11VA ||
                !(cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) continue;
            staging_ = av_frame_alloc();
            if (!staging_) return false;
            if (av_hwdevice_ctx_create(&dec->hw_device_ctx, cfg->device_type, nullptr, nullptr, 0) < 0) {
                av_frame_free(&staging_);
                return false;
            }
            dec->get_format = [](AVCodecContext*, const AVPixelFormat* formats) {
                for (; *formats != AV_PIX_FMT_NONE; ++formats)
                    if (*formats == AV_PIX_FMT_D3D11) return *formats;
                return AV_PIX_FMT_NONE;
            };
            return true;
        }
        return false;
    }

    const AVFrame* read(const AVFrame* picture) {
        if (!staging_) return picture;
        if (picture->format != AV_PIX_FMT_D3D11 ||
            av_hwframe_transfer_data(staging_, picture, 0) < 0) return nullptr;
        staging_->color_range = picture->color_range;
        staging_->colorspace = picture->colorspace;
        return staging_;
    }

private:
    AVFrame* staging_ = nullptr;
};

} // namespace manduo::media
