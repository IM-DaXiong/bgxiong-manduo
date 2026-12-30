#include "MediaProbe.h"
#include "common/PathUtf8.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <memory>
#include <mutex>
#include <string_view>
#include <vector>
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/display.h>
#include <libavutil/log.h>
#include <libavutil/pixdesc.h>
#include <libavutil/timecode.h>
}

namespace manduo::media {
namespace {
void quietFfmpegLogOnce() {
    static std::once_flag flag;
    std::call_once(flag, []() { av_log_set_level(AV_LOG_FATAL); });
}

std::string toLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string inferRecommendedLut(const std::filesystem::path& file,
                                AVFormatContext* raw,
                                const SourceInfo& info) {
    if (!info.logSuspected) return {};
    const std::string ext = toLowerAscii(pathToUtf8(file.extension()));
    const std::string stem = toLowerAscii(pathToUtf8(file.stem()));
    const std::string tr = toLowerAscii(info.colorTransfer);
    std::string metaBlob;
    auto collectMeta = [&](const AVDictionary* dict) {
        AVDictionaryEntry* e = nullptr;
        while ((e = av_dict_get(dict, "", e, AV_DICT_IGNORE_SUFFIX))) {
            if (e->key) { metaBlob += toLowerAscii(e->key); metaBlob.push_back('='); }
            if (e->value) { metaBlob += toLowerAscii(e->value); metaBlob.push_back(';'); }
        }
    };
    if (raw) {
        collectMeta(raw->metadata);
        if (info.streamIndex >= 0 && static_cast<unsigned>(info.streamIndex) < raw->nb_streams) {
            collectMeta(raw->streams[info.streamIndex]->metadata);
        }
    }
    if (tr.find("s-log") != std::string::npos || tr.find("slog") != std::string::npos ||
        metaBlob.find("sony") != std::string::npos || metaBlob.find("xavc") != std::string::npos ||
        metaBlob.find("s-log") != std::string::npos) {
        return "slog3_to_709";
    }
    if (tr.find("v-log") != std::string::npos || tr.find("vlog") != std::string::npos ||
        metaBlob.find("panasonic") != std::string::npos || metaBlob.find("v-log") != std::string::npos) {
        return "vlog_to_709";
    }
    if (tr.find("c-log") != std::string::npos || tr.find("clog") != std::string::npos ||
        metaBlob.find("canon") != std::string::npos) {
        return "clog3_to_709";
    }
    if (metaBlob.find("dji") != std::string::npos || stem.rfind("dji_", 0) == 0) {
        return "dlogm_to_709";
    }
    // Panasonic Lumix S1H / S5 / GH6 MOV naming heuristic ("P1000243.MOV")
    if (ext == ".mov" && stem.size() >= 5 && stem[0] == 'p' && std::isdigit(static_cast<unsigned char>(stem[1])) &&
        std::isdigit(static_cast<unsigned char>(stem[2]))) {
        return "vlog_to_709";
    }
    // Sony A7S3 / FX3 10-bit 4:2:2 MP4 heuristic
    if (ext == ".mp4" && info.pixFmt.find("422p10") != std::string::npos) {
        return "slog3_to_709";
    }
    return "auto_rec709";
}

// Decodes a single keyframe near min(1.0s, duration * 0.2) and computes Y-plane p05/p95 in [0,1].
// Directly samples the Y plane (no swscale needed) to stay ultra-lightweight (~2-8ms).
bool checkSingleFrameLumaQuantiles(AVFormatContext* raw, int streamIdx, int64_t durationTicks,
                                   double& outP05, double& outP95) {
    if (!raw || streamIdx < 0 || static_cast<unsigned>(streamIdx) >= raw->nb_streams) return false;
    AVStream* st = raw->streams[streamIdx];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) return false;
    auto freeDec = [](AVCodecContext* c) { avcodec_free_context(&c); };
    std::unique_ptr<AVCodecContext, decltype(freeDec)> dec(avcodec_alloc_context3(codec), freeDec);
    if (!dec || avcodec_parameters_to_context(dec.get(), st->codecpar) < 0) return false;
    dec->thread_count = 2;
    if (avcodec_open2(dec.get(), codec, nullptr) < 0) return false;

    const double tb = (st->time_base.num > 0 && st->time_base.den > 0) ? av_q2d(st->time_base) : 1.0 / 25.0;
    const double durSec = durationTicks > 0 ? durationTicks * tb : 0.0;
    const double targetSec = durSec > 0.0 ? std::min(1.0, durSec * 0.20) : 0.0;
    if (targetSec > 0.05) {
        const int64_t seekTs = (st->start_time == AV_NOPTS_VALUE ? 0 : st->start_time) +
                               static_cast<int64_t>(targetSec / tb);
        av_seek_frame(raw, streamIdx, seekTs, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(dec.get());
    }

    auto freePkt = [](AVPacket* p) { av_packet_free(&p); };
    auto freeFrm = [](AVFrame* f) { av_frame_free(&f); };
    std::unique_ptr<AVPacket, decltype(freePkt)> pkt(av_packet_alloc(), freePkt);
    std::unique_ptr<AVFrame, decltype(freeFrm)> frm(av_frame_alloc(), freeFrm);
    if (!pkt || !frm) return false;

    bool gotFrame = false;
    for (int tries = 0; tries < 90 && !gotFrame && av_read_frame(raw, pkt.get()) >= 0; ++tries) {
        if (pkt->stream_index == streamIdx && avcodec_send_packet(dec.get(), pkt.get()) >= 0) {
            if (avcodec_receive_frame(dec.get(), frm.get()) == 0) {
                gotFrame = true;
            }
        }
        av_packet_unref(pkt.get());
    }
    if (!gotFrame) {
        avcodec_send_packet(dec.get(), nullptr);
        gotFrame = (avcodec_receive_frame(dec.get(), frm.get()) == 0);
    }
    if (!gotFrame || !frm->data[0] || frm->width <= 0 || frm->height <= 0) return false;

    const auto* desc = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frm->format));
    if (!desc || desc->nb_components < 1) return false;
    const int depth = desc->comp[0].depth;
    const int stepBytes = desc->comp[0].step > 0 ? desc->comp[0].step : (depth > 8 ? 2 : 1);
    const bool is16bitWord = (depth > 8 && stepBytes >= 2);
    const double normMax = is16bitWord ? static_cast<double>((1 << depth) - 1) : 255.0;
    const int w = frm->width;
    const int h = frm->height;
    const int sx = std::max(1, w / 160);
    const int sy = std::max(1, h / 90);
    const bool fullRange = (frm->color_range == AVCOL_RANGE_JPEG);

    std::vector<double> vals;
    vals.reserve((w / sx + 1) * (h / sy + 1));
    for (int y = 0; y < h; y += sy) {
        const uint8_t* row = frm->data[0] + y * frm->linesize[0];
        for (int x = 0; x < w; x += sx) {
            double rawVal = 0.0;
            if (is16bitWord) {
                const uint16_t* p16 = reinterpret_cast<const uint16_t*>(row + x * stepBytes);
                rawVal = static_cast<double>(*p16);
                if (depth > 8 && rawVal > normMax) rawVal = normMax;
            } else {
                rawVal = static_cast<double>(row[x * stepBytes]);
            }
            double v = rawVal / normMax;
            if (!fullRange) {
                // Convert limited range (16..235 / 64..940) to 0..1
                v = std::clamp((v - (16.0 / 255.0)) / ((235.0 - 16.0) / 255.0), 0.0, 1.0);
            }
            vals.push_back(v);
        }
    }
    if (vals.size() < 64) return false;
    std::sort(vals.begin(), vals.end());
    outP05 = vals[vals.size() * 5 / 100];
    outP95 = vals[vals.size() * 95 / 100];
    return true;
}
}  // namespace
std::vector<int64_t> presentationTimes(const std::filesystem::path& file, const SourceInfo& info) {
    if (!info.variable || info.duration<=0) return {};
    AVFormatContext* raw=nullptr;
    AVDictionary* options=nullptr;
    av_dict_set(&options,"protocol_whitelist","file",0);
    int rc=avformat_open_input(&raw,pathToUtf8(file).c_str(),nullptr,&options);
    av_dict_free(&options);
    if (rc<0) return {};
    auto close=[](AVFormatContext* c){avformat_close_input(&c);};
    std::unique_ptr<AVFormatContext,decltype(close)> context(raw,close);
    if (avformat_find_stream_info(raw,nullptr)<0) return {};
    const AVCodec* codec=nullptr;
    int stream=av_find_best_stream(raw,AVMEDIA_TYPE_VIDEO,-1,-1,&codec,0);
    if (stream<0 || !codec) return {};
    auto release=[](AVCodecContext* c){avcodec_free_context(&c);};
    std::unique_ptr<AVCodecContext,decltype(release)> decoder(avcodec_alloc_context3(codec),release);
    if (!decoder || avcodec_parameters_to_context(decoder.get(),raw->streams[stream]->codecpar)<0) return {};
    decoder->thread_count=2;
    if (avcodec_open2(decoder.get(),codec,nullptr)<0) return {};
    auto drop=[](AVPacket* p){av_packet_free(&p);};
    auto freeFrame=[](AVFrame* f){av_frame_free(&f);};
    std::unique_ptr<AVPacket,decltype(drop)> packet(av_packet_alloc(),drop);
    std::unique_ptr<AVFrame,decltype(freeFrame)> frame(av_frame_alloc(),freeFrame);
    if (!packet || !frame) return {};
    std::vector<int64_t> result;
    auto receive=[&](AVPacket* input){
        if (avcodec_send_packet(decoder.get(),input)<0) return false;
        for (;;) {
            int r=avcodec_receive_frame(decoder.get(),frame.get());
            if (r==AVERROR(EAGAIN) || r==AVERROR_EOF) return true;
            if (r<0 || frame->best_effort_timestamp==AV_NOPTS_VALUE) return false;
            const auto pts=frame->best_effort_timestamp-info.start;
            av_frame_unref(frame.get());
            if (pts<0) continue;
            if (pts>=info.duration || (!result.empty() && pts<=result.back())) return false;
            result.push_back(pts);
        }
    };
    while ((rc=av_read_frame(raw,packet.get()))>=0) {
        if (packet->stream_index==stream && !receive(packet.get())) return {};
        av_packet_unref(packet.get());
    }
    if (rc!=AVERROR_EOF || !receive(nullptr) || result.empty() || result.front()!=0) return {};
    result.push_back(info.duration);
    return result;
}
SourceInfo probeLocal(const std::filesystem::path& file, Rational projectRate, bool headerOnly) {
    quietFfmpegLogOnce();
    SourceInfo out;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file,ec)) return out;
    AVFormatContext* raw = nullptr;
    AVDictionary* options = nullptr;
    av_dict_set(&options,"protocol_whitelist","file",0);
    const int rc = avformat_open_input(&raw,pathToUtf8(file).c_str(),nullptr,&options);
    av_dict_free(&options);
    if (rc<0) return out;
    auto close = [](AVFormatContext* ctx){ avformat_close_input(&ctx); };
    std::unique_ptr<AVFormatContext,decltype(close)> context(raw,close);
    // For directory triage MOV/MP4 already carries timing in the sample tables.
    // Avoid packet scans and 4K histogram decoding across a whole directory.
    const bool fast = headerOnly && raw->iformat && std::string_view(raw->iformat->name).starts_with("mov");
    if (fast) {
        raw->probesize = 65536;
        raw->max_analyze_duration = 1;
        raw->fps_probe_size = 0;
    }
    if (avformat_find_stream_info(raw,nullptr)<0) return out;
    const int a = av_find_best_stream(raw,AVMEDIA_TYPE_AUDIO,-1,-1,nullptr,0);
    const int v = av_find_best_stream(raw,AVMEDIA_TYPE_VIDEO,-1,-1,nullptr,0);
    out.audio = a>=0;
    out.video = v>=0 && !(raw->streams[v]->disposition & AV_DISPOSITION_ATTACHED_PIC);
    if (!out.video && !out.audio) return out;
    if (out.audio) {
        const auto* codec = raw->streams[a]->codecpar;
        out.sampleRate = codec->sample_rate;
        out.channels = codec->ch_layout.nb_channels;
    }
    auto* stream = raw->streams[out.video ? v : a];
    out.streamIndex = stream->index;
    out.streamBitRate = stream->codecpar->bit_rate;
    out.fps = projectRate;
    if (out.video) {
        const auto* codec = stream->codecpar;
        out.width = codec->width;
        out.height = codec->height;
        auto sar = av_guess_sample_aspect_ratio(raw,stream,nullptr);
        if (sar.num>0 && sar.den>0) out.pixelAspect = Rational::reduced(sar.num,sar.den);
        if (auto* sd = av_packet_side_data_get(codec->coded_side_data,codec->nb_coded_side_data,AV_PKT_DATA_DISPLAYMATRIX);
            sd && sd->size >= sizeof(int32_t)*9) {
            double angle = av_display_rotation_get(reinterpret_cast<const int32_t*>(sd->data));
            if (std::isfinite(angle)) out.rotation = int(std::round(angle));
        }
        const std::string_view format = raw->iformat->name;
        out.still = !out.audio && (format=="png_pipe" || format=="jpeg_pipe" || format=="webp_pipe" ||
                                    format=="bmp_pipe" || format=="image2");
        if (out.still) {
            out.video=false;
            out.frames=std::max(1,int(std::round(projectRate.toDouble()*3)));
            return out;
        }
        AVRational rate = av_guess_frame_rate(raw,stream,nullptr);
        const auto average = stream->avg_frame_rate;
        if (average.num>0 && average.den>0) out.measuredFps=av_q2d(average);
        else if (rate.num>0 && rate.den>0) out.measuredFps=av_q2d(rate);
        if (rate.num>0 && rate.den>0 && av_q2d(rate)>=1 && av_q2d(rate)<=240) {
            out.fps=Rational::reduced(rate.num,rate.den);
            out.sourceRateKnown=true;
        }
        // A valid zero timecode differs from an absent tag. Never synthesize one from stream PTS.
        auto readTags = [&](const AVDictionary* tags,const std::string& origin) {
            if (const auto* tag=av_dict_get(tags,"timecode",nullptr,0);tag && tag->value && *tag->value) {
                if (!out.timecode.empty() && out.timecode!=tag->value) out.timecodeConflict=true;
                if (out.timecode.empty()) {
                    out.timecode=tag->value;
                    out.timecodeSource=origin;
                }
            }
            for (const char* key : {"reel_name","reel","com.apple.quicktime.reel"}) {
                if (auto* tag=av_dict_get(tags,key,nullptr,0);tag && tag->value && *tag->value) {
                    if (!out.reel.empty() && out.reel!=tag->value) out.reelConflict=true;
                    if (out.reel.empty()) out.reel=tag->value;
                }
            }
        };
        readTags(stream->metadata,"video");
        readTags(raw->metadata,"container");
        for (unsigned i=0;i<raw->nb_streams;++i) {
            const auto* st=raw->streams[i];
            if (st!=stream && (st->codecpar->codec_type==AVMEDIA_TYPE_DATA ||
                               st->codecpar->codec_type==AVMEDIA_TYPE_VIDEO))
                readTags(st->metadata,"stream-"+std::to_string(i));
        }
        if (!out.timecodeConflict && !out.timecode.empty() && out.sourceRateKnown) {
            AVTimecode tc{};
            char canonical[AV_TIMECODE_STR_SIZE]{};
            if (av_timecode_init_from_string(&tc,rate,out.timecode.c_str(),nullptr)>=0 &&
                out.timecode==av_timecode_make_string(&tc,canonical,0)) out.timecodeFrame=tc.start;
        }
        out.variable = stream->avg_frame_rate.num>0 && stream->r_frame_rate.num>0 &&
                       av_cmp_q(stream->avg_frame_rate,stream->r_frame_rate)!=0;
    }
    out.start = stream->start_time==AV_NOPTS_VALUE ? 0 : stream->start_time;
    out.timeBase=Rational::reduced(stream->time_base.num,stream->time_base.den);
    if (const auto* ct = av_dict_get(raw->metadata, "creation_time", nullptr, 0); ct && ct->value && *ct->value) {
        out.creationTime = ct->value;
    } else if (const auto* stCt = av_dict_get(stream->metadata, "creation_time", nullptr, 0); stCt && stCt->value && *stCt->value) {
        out.creationTime = stCt->value;
    }
    if (out.video) {
        const auto* codec = stream->codecpar;
        if (const char* cname = avcodec_get_name(codec->codec_id); cname && *cname) out.codecName = cname;
        if (const char* pfmt = av_get_pix_fmt_name(static_cast<AVPixelFormat>(codec->format)); pfmt && *pfmt) out.pixFmt = pfmt;
        if (const char* cs = av_color_space_name(codec->color_space); cs && *cs) out.colorSpace = cs;
        if (const char* tr = av_color_transfer_name(codec->color_trc); tr && *tr) out.colorTransfer = tr;
        if (const char* pr = av_color_primaries_name(codec->color_primaries); pr && *pr) out.colorPrimaries = pr;
        const bool isHighBit = (out.pixFmt.find("p10") != std::string::npos ||
                                out.pixFmt.find("p12") != std::string::npos ||
                                out.pixFmt.find("p010") != std::string::npos);
        const bool unknownOrLogTransfer = (out.colorTransfer.empty() ||
                                           out.colorTransfer == "unknown" ||
                                           out.colorTransfer == "unspecified" ||
                                           out.colorTransfer == "arib-std-b67" ||
                                           out.colorTransfer == "smpte2084" ||
                                           out.colorTransfer.find("log") != std::string::npos);
        out.logSuspected = isHighBit && unknownOrLogTransfer;
        if (!fast && isHighBit && !out.logSuspected && (out.colorTransfer == "bt709" || out.colorTransfer == "bt2020-10")) {
            // Catch cameras like Panasonic S1H/S5 that stamp color_transfer=bt709 onto 10-bit V-Log MOVs.
            double p05 = 0.0, p95 = 1.0;
            const int64_t approxDur = stream->duration > 0
                ? stream->duration
                : (raw->duration > 0 ? av_rescale_q(raw->duration, AV_TIME_BASE_Q, stream->time_base) : 0);
            if (checkSingleFrameLumaQuantiles(raw, stream->index, approxDur, p05, p95)) {
                out.logHistogramChecked = true;
                out.lumaP05 = p05;
                out.lumaP95 = p95;
                if (p05 >= 0.07 && (p95 - p05) <= 0.62) {
                    out.logSuspected = true;
                }
            }
        }
        out.recommendedLut = inferRecommendedLut(file, raw, out);
    }
    out.duration = stream->duration;
    if (out.duration<=0 && raw->duration>0)
        out.duration=av_rescale_q(raw->duration,AV_TIME_BASE_Q,stream->time_base);
    if (out.duration>0) {
        const auto n = av_rescale_q_rnd(out.duration,stream->time_base,
            AVRational{int(out.fps.den),int(out.fps.num)},AV_ROUND_UP);
        if (n>0 && n<=INT_MAX) out.frames=int(n);
    } else out.duration=0;
    return out;
}

std::vector<AudioStreamInfo> probeAudioStreams(const std::filesystem::path& file) {
    std::vector<AudioStreamInfo> out;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) return out;
    AVFormatContext* raw = nullptr;
    AVDictionary* options = nullptr;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    const int rc = avformat_open_input(&raw, pathToUtf8(file).c_str(), nullptr, &options);
    av_dict_free(&options);
    if (rc < 0) return out;
    auto close = [](AVFormatContext* ctx) { avformat_close_input(&ctx); };
    std::unique_ptr<AVFormatContext, decltype(close)> context(raw, close);
    if (avformat_find_stream_info(raw, nullptr) < 0) return out;
    int ord = 0;
    for (unsigned i = 0; i < raw->nb_streams; ++i) {
        const auto* st = raw->streams[i];
        if (!st || !st->codecpar || st->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) continue;
        AudioStreamInfo info;
        info.ordinal = ord++;
        info.streamIndex = static_cast<int>(i);
        info.sampleRate = st->codecpar->sample_rate;
        info.channels = st->codecpar->ch_layout.nb_channels;
        if (const auto* desc = avcodec_descriptor_get(st->codecpar->codec_id); desc && desc->name)
            info.codec = desc->name;
        if (const auto* lang = av_dict_get(st->metadata, "language", nullptr, 0); lang && lang->value)
            info.language = lang->value;
        out.push_back(std::move(info));
    }
    return out;
}
}
