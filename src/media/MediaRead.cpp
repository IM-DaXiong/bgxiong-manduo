#include "media/MediaRead.h"
#include "common/PathUtf8.h"
#include "media/AudioEnvelope.h"
#include "media/BuiltinLuts.h"
#include "media/ContactBoard.h"
#include "project/Sha256.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <memory>
#include <sstream>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/samplefmt.h>
}

namespace manduo::media {
namespace {

std::string formatTimeLabel(double sec) {
    if (sec < 0.0) sec = 0.0;
    const int mins = static_cast<int>(sec / 60.0);
    const double rem = sec - mins * 60.0;
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%02d:%04.1f", mins, rem);
    return buf;
}

bool resolvePreviewLut(const std::string& lutName, const SourceInfo& info, const BuiltinLutSpec*& outSpec, std::string& outErr) {
    outSpec = nullptr;
    if (isNoopLutPreset(lutName)) return true;
    std::string chosen = lutName;
    if (isAutoLutPreset(lutName)) {
        chosen = (!info.recommendedLut.empty()) ? info.recommendedLut : std::string("auto_rec709");
    }
    const auto* spec = findBuiltinLut(chosen);
    if (!spec) {
        outErr = "unknown previewLut preset: " + lutName;
        return false;
    }
    outSpec = spec;
    return true;
}

bool computeWindowRmsAndSpeech(AVFormatContext* raw,
                               int streamIdx,
                               AVCodecContext* dec,
                               AVPacket* pkt,
                               AVFrame* frm,
                               int sampleRate,
                               double tSec,
                               double windowDurSec,
                               int64_t maxSkippedVideoBytes,
                               double& outRmsDb,
                               double& outSpeechRatio) {
    outRmsDb = -96.0;
    outSpeechRatio = 0.0;
    if (!raw || !dec || streamIdx < 0 || static_cast<unsigned>(streamIdx) >= raw->nb_streams) return false;
    AVStream* st = raw->streams[streamIdx];
    const double tb = (st->time_base.num > 0 && st->time_base.den > 0) ? av_q2d(st->time_base) : (1.0 / std::max(1, sampleRate));
    const int64_t startOffset = st->start_time == AV_NOPTS_VALUE ? 0 : st->start_time;
    const int64_t seekTs = startOffset + static_cast<int64_t>(std::max(0.0, tSec) / tb);
    av_seek_frame(raw, streamIdx, seekTs, AVSEEK_FLAG_BACKWARD);
    avcodec_flush_buffers(dec);

    const int64_t wantSamples = std::max<int64_t>(1, static_cast<int64_t>(std::llround(windowDurSec * sampleRate)));
    int64_t kept = 0;
    int64_t skippedVideoBytes = 0;
    double sumSq = 0.0;
    double speechSq = 0.0;
    // Simple 1-pole high-pass (~300Hz) + low-pass (~3400Hz) speech-band energy estimator
    const double dt = 1.0 / std::max(8000, sampleRate);
    const double hpAlpha = (1.0 / (2.0 * 3.14159265358979 * 300.0)) /
                           ((1.0 / (2.0 * 3.14159265358979 * 300.0)) + dt);
    const double lpAlpha = dt / ((1.0 / (2.0 * 3.14159265358979 * 3400.0)) + dt);
    double prevIn = 0.0, hp = 0.0, lp = 0.0;

    auto readMono = [&](const AVFrame* f, int i) -> float {
        const auto fmt = static_cast<AVSampleFormat>(f->format);
        const int chs = std::max(1, f->ch_layout.nb_channels);
        auto getCh = [&](int ch) -> float {
            switch (fmt) {
                case AV_SAMPLE_FMT_FLTP: return reinterpret_cast<const float*>(f->extended_data[ch])[i];
                case AV_SAMPLE_FMT_FLT: return reinterpret_cast<const float*>(f->data[0])[i * chs + ch];
                case AV_SAMPLE_FMT_S16P: return reinterpret_cast<const int16_t*>(f->extended_data[ch])[i] / 32768.0f;
                case AV_SAMPLE_FMT_S16: return reinterpret_cast<const int16_t*>(f->data[0])[i * chs + ch] / 32768.0f;
                case AV_SAMPLE_FMT_S32P: return static_cast<float>(reinterpret_cast<const int32_t*>(f->extended_data[ch])[i] / 2147483648.0);
                case AV_SAMPLE_FMT_S32: return static_cast<float>(reinterpret_cast<const int32_t*>(f->data[0])[i * chs + ch] / 2147483648.0);
                default: return 0.0f;
            }
        };
        if (chs == 1) return getCh(0);
        return 0.5f * (getCh(0) + getCh(1));
    };

    auto drain = [&]() {
        while (avcodec_receive_frame(dec, frm) == 0) {
            for (int i = 0; i < frm->nb_samples && kept < wantSamples; ++i) {
                const double x = std::clamp(static_cast<double>(readMono(frm, i)), -1.0, 1.0);
                hp = hpAlpha * (hp + x - prevIn);
                prevIn = x;
                lp = lp + lpAlpha * (hp - lp);
                sumSq += x * x;
                speechSq += lp * lp;
                ++kept;
            }
            av_frame_unref(frm);
        }
    };

    while (kept < wantSamples && av_read_frame(raw, pkt) >= 0) {
        if (pkt->stream_index == streamIdx) {
            if (avcodec_send_packet(dec, pkt) == 0) drain();
        } else {
            skippedVideoBytes += pkt->size;
            if (maxSkippedVideoBytes > 0 && skippedVideoBytes > maxSkippedVideoBytes) {
                av_packet_unref(pkt);
                break;
            }
        }
        av_packet_unref(pkt);
    }
    if (kept == 0) return false;
    const double rms = std::sqrt(sumSq / static_cast<double>(kept));
    outRmsDb = (rms <= 1e-9) ? -96.0 : (20.0 * std::log10(rms));
    outSpeechRatio = (sumSq > 1e-12) ? std::clamp(speechSq / sumSq, 0.0, 1.0) : 0.0;
    return true;
}

bool writeWavPcm16(const std::filesystem::path& path, int sampleRate, int channels,
                   const std::vector<int16_t>& interleaved) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    const uint32_t dataBytes = static_cast<uint32_t>(interleaved.size() * sizeof(int16_t));
    const uint32_t riffSize = 36 + dataBytes;
    const uint16_t audioFormat = 1;
    const uint16_t numChannels = static_cast<uint16_t>(channels);
    const uint32_t sr = static_cast<uint32_t>(sampleRate);
    const uint16_t bitsPerSample = 16;
    const uint16_t blockAlign = static_cast<uint16_t>(numChannels * bitsPerSample / 8);
    const uint32_t byteRate = sr * blockAlign;
    out.write("RIFF", 4);
    out.write(reinterpret_cast<const char*>(&riffSize), 4);
    out.write("WAVEfmt ", 8);
    const uint32_t fmtSize = 16;
    out.write(reinterpret_cast<const char*>(&fmtSize), 4);
    out.write(reinterpret_cast<const char*>(&audioFormat), 2);
    out.write(reinterpret_cast<const char*>(&numChannels), 2);
    out.write(reinterpret_cast<const char*>(&sr), 4);
    out.write(reinterpret_cast<const char*>(&byteRate), 4);
    out.write(reinterpret_cast<const char*>(&blockAlign), 2);
    out.write(reinterpret_cast<const char*>(&bitsPerSample), 2);
    out.write("data", 4);
    out.write(reinterpret_cast<const char*>(&dataBytes), 4);
    if (!interleaved.empty()) {
        out.write(reinterpret_cast<const char*>(interleaved.data()), dataBytes);
    }
    return out.good();
}

float readSampleAsFloat(const AVFrame* frame, int ch, int i) {
    const auto fmt = static_cast<AVSampleFormat>(frame->format);
    const int nbCh = frame->ch_layout.nb_channels;
    switch (fmt) {
        case AV_SAMPLE_FMT_FLTP:
            return reinterpret_cast<const float*>(frame->extended_data[ch])[i];
        case AV_SAMPLE_FMT_FLT:
            return reinterpret_cast<const float*>(frame->data[0])[i * nbCh + ch];
        case AV_SAMPLE_FMT_S16P:
            return reinterpret_cast<const int16_t*>(frame->extended_data[ch])[i] / 32768.0f;
        case AV_SAMPLE_FMT_S16:
            return reinterpret_cast<const int16_t*>(frame->data[0])[i * nbCh + ch] / 32768.0f;
        case AV_SAMPLE_FMT_S32P:
            return static_cast<float>(reinterpret_cast<const int32_t*>(frame->extended_data[ch])[i] / 2147483648.0);
        case AV_SAMPLE_FMT_S32:
            return static_cast<float>(reinterpret_cast<const int32_t*>(frame->data[0])[i * nbCh + ch] / 2147483648.0);
        case AV_SAMPLE_FMT_DBLP:
            return static_cast<float>(reinterpret_cast<const double*>(frame->extended_data[ch])[i]);
        case AV_SAMPLE_FMT_DBL:
            return static_cast<float>(reinterpret_cast<const double*>(frame->data[0])[i * nbCh + ch]);
        case AV_SAMPLE_FMT_U8P:
            return (reinterpret_cast<const uint8_t*>(frame->extended_data[ch])[i] - 128) / 128.0f;
        case AV_SAMPLE_FMT_U8:
            return (reinterpret_cast<const uint8_t*>(frame->data[0])[i * nbCh + ch] - 128) / 128.0f;
        default:
            return 0.0f;
    }
}

double linearToDb(double v) {
    if (v <= 1e-9) return -96.0;
    return 20.0 * std::log10(v);
}

}  // namespace

std::string mediaInputsDigest(const MediaInputs& inputs) {
    std::vector<std::string> keys;
    keys.reserve(inputs.size());
    for (const auto& [k, _] : inputs) keys.push_back(k);
    std::sort(keys.begin(), keys.end());
    std::ostringstream oss;
    for (const auto& k : keys) {
        const auto& v = inputs.at(k);
        oss << k << '=' << pathToUtf8(v.path) << ':' << v.kind << ':' << (v.hasAudio ? 1 : 0) << ';';
    }
    return project::sha256Bytes(oss.str()).substr(0, 16);
}

nlohmann::json readSourceFrames(const std::filesystem::path& file,
                                const std::filesystem::path& cacheDir,
                                const std::string& assetVersionId,
                                const std::vector<int64_t>& frames,
                                int maxDimension,
                                bool makeContactSheet,
                                Engine* sharedEngine,
                                const std::string& format,
                                bool labelTiles,
                                const std::string& tilePrefix,
                                const std::string& previewLut) {
    const std::string normFmt = normalizeImageFormat(format);
    if (normFmt.empty()) {
        return {{"ok", false}, {"code", "invalid_arguments"},
                {"message", "unsupported image format (use 'jpeg' or 'png'; 'ppm' was removed)"},
                {"assetVersionId", assetVersionId}};
    }
    const std::string ext = imageExtension(normFmt);
    const std::string mime = imageMimeType(normFmt);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
        return {{"ok", false}, {"code", "media_missing"}, {"message", "source media file not found"},
                {"assetVersionId", assetVersionId}, {"path", pathToUtf8(file)}};
    }
    const auto info = probeLocal(file);
    if (!info.video && !info.still) {
        return {{"ok", false}, {"code", "no_video_stream"}, {"message", "source media has no video stream"},
                {"assetVersionId", assetVersionId}};
    }
    const BuiltinLutSpec* lutSpec = nullptr;
    std::string lutErr;
    if (!resolvePreviewLut(previewLut, info, lutSpec, lutErr)) {
        return {{"ok", false}, {"code", "invalid_arguments"}, {"message", lutErr},
                {"assetVersionId", assetVersionId}};
    }
    const auto vfrPts = info.variable ? presentationTimes(file, info) : std::vector<int64_t>{};
    std::unique_ptr<Engine> localEngine;
    Engine* engPtr = sharedEngine;
    if (!engPtr) {
        localEngine = std::make_unique<Engine>();
        engPtr = localEngine.get();
    }
    Engine& engine = *engPtr;
    if (!engine.ok()) {
        return {{"ok", false}, {"code", "media_engine_unavailable"}, {"message", engine.error()}};
    }
    const int targetW = info.width > 0 ? info.width : 1920;
    const int targetH = info.height > 0 ? info.height : 1080;
    const int maxD = std::clamp(maxDimension > 0 ? maxDimension : 640, 64, 3840);
    std::string framesSig;
    for (size_t i = 0; i < frames.size(); ++i) {
        if (i) framesSig.push_back(',');
        framesSig += std::to_string(frames[i]);
    }
    const std::string baseKeyInput = assetVersionId + "|" + pathToUtf8(file) + "|" +
                                     std::to_string(std::filesystem::file_size(file, ec)) + "|" +
                                     std::to_string(maxD) + "|" + normFmt + "|" + previewLut;
    const std::string cacheKey = project::sha256Bytes(baseKeyInput).substr(0, 16);
    const std::string sheetKey = project::sha256Bytes(baseKeyInput + "|sheet|" + framesSig + "|" + (labelTiles ? "L1" : "L0") + "|" + tilePrefix).substr(0, 16);
    const auto outDir = cacheDir / ("src-" + cacheKey);
    std::filesystem::create_directories(outDir, ec);

    nlohmann::json artifacts = nlohmann::json::array();
    std::vector<BoardTile> tiles;
    const int64_t maxFrame = std::max<int64_t>(0, info.frames - 1);
    const double fpsVal = (info.fps.num > 0 && info.fps.den > 0) ? info.fps.toDouble() : 25.0;

    for (size_t fi = 0; fi < frames.size(); ++fi) {
        const int64_t reqFrame = frames[fi];
        const int64_t clamped = std::clamp<int64_t>(reqFrame, 0, maxFrame);
        int w = 0, h = 0;
        std::vector<uint8_t> rgb;
        if (!engine.getMediaFrameRgb(file, clamped, w, h, rgb, maxD, maxD, info.fps, true, lutSpec != nullptr)) {
            return {{"ok", false}, {"code", "decode_failed"},
                    {"message", "failed to decode source frame " + std::to_string(clamped)},
                    {"assetVersionId", assetVersionId}, {"frame", clamped}};
        }
        if (lutSpec) applyCubeLutRgb24(lutSpec->parsed, rgb, 1.0);
        const auto imgPath = outDir / ("frame-" + std::to_string(clamped) + ext);
        if (!writeRgbImage(imgPath, w, h, rgb, normFmt, 80)) {
            return {{"ok", false}, {"code", "artifact_write_failed"}, {"message", "cannot write frame artifact"}};
        }
        int64_t offsetPts = clamped;
        if (info.variable && vfrPts.size() > 1) {
            const size_t idx = std::min<size_t>(static_cast<size_t>(clamped), vfrPts.size() - 2);
            offsetPts = vfrPts[idx];
        } else if (info.fps.num > 0 && info.timeBase.num > 0) {
            offsetPts = static_cast<int64_t>(std::llround(
                static_cast<double>(clamped) * info.fps.den * info.timeBase.den /
                (static_cast<double>(info.fps.num) * info.timeBase.num)));
        }
        artifacts.push_back({
            {"path", pathToUtf8(imgPath)},
            {"mimeType", mime},
            {"requestedFrame", reqFrame},
            {"frame", clamped},
            {"rawPts", info.start + offsetPts},
            {"streamStart", info.start},
            {"offsetPts", offsetPts},
            {"timeBase", {{"num", info.timeBase.num}, {"den", info.timeBase.den}}},
            {"width", w},
            {"height", h}
        });
        if (makeContactSheet) {
            std::string lbl;
            if (labelTiles) {
                if (!tilePrefix.empty()) lbl = tilePrefix + " ";
                lbl += formatTimeLabel(static_cast<double>(clamped) / fpsVal);
                double rms=-96.0, band=0.0;
                if (info.audio && probeAudioWindowSpeech(file, static_cast<double>(clamped)/fpsVal, 0.4, rms, band)
                    && rms > -38.0 && band >= 0.35) lbl += " SPK";
            }
            tiles.push_back({w, h, std::move(rgb), std::move(lbl)});
        }
    }

    nlohmann::json out = {
        {"ok", true},
        {"kind", "source_frames"},
        {"assetVersionId", assetVersionId},
        {"format", normFmt},
        {"previewLut", previewLut},
        {"cacheKey", cacheKey},
        {"source", {
            {"width", targetW}, {"height", targetH}, {"rotation", info.rotation},
            {"fps", {{"num", info.fps.num}, {"den", info.fps.den}}},
            {"timeBase", {{"num", info.timeBase.num}, {"den", info.timeBase.den}}},
            {"streamStart", info.start}, {"durationTicks", info.duration},
            {"frames", info.frames}, {"variable", info.variable},
            {"vfrFrameCount", vfrPts.size() > 1 ? static_cast<int64_t>(vfrPts.size() - 1) : 0}
        }},
        {"artifacts", artifacts}
    };
    if (makeContactSheet && !tiles.empty()) {
        const auto sheetPath = outDir / ("contact-sheet-" + sheetKey + ext);
        if (writeContactBoard(sheetPath, tiles, 4, labelTiles, normFmt, 80)) {
            out["contactSheetPath"] = pathToUtf8(sheetPath);
            out["outputPath"] = pathToUtf8(sheetPath);
            out["sheetMimeType"] = mime;
            out["sheetKey"] = sheetKey;
        }
    }
    if (!out.contains("outputPath") && !artifacts.empty()) {
        out["outputPath"] = artifacts[0]["path"];
    }
    return out;
}

nlohmann::json readSourceAudioWav(const std::filesystem::path& file,
                                  const std::filesystem::path& outputWav,
                                  const std::string& assetVersionId,
                                  double startSec,
                                  double durationSec,
                                  int audioStreamIndex,const std::string& channel) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
        return {{"ok", false}, {"code", "media_missing"}, {"message", "source media file not found"},
                {"assetVersionId", assetVersionId}};
    }
    AVFormatContext* raw = nullptr;
    AVDictionary* options = nullptr;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    if (avformat_open_input(&raw, pathToUtf8(file).c_str(), nullptr, &options) < 0) {
        av_dict_free(&options);
        return {{"ok", false}, {"code", "open_failed"}, {"message", "cannot open source media"}};
    }
    av_dict_free(&options);
    auto close = [](AVFormatContext* c) { avformat_close_input(&c); };
    std::unique_ptr<AVFormatContext, decltype(close)> ctx(raw, close);
    if (avformat_find_stream_info(raw, nullptr) < 0) {
        return {{"ok", false}, {"code", "probe_failed"}, {"message", "cannot inspect media streams"}};
    }
    int streamIdx = audioStreamIndex;
    if (streamIdx < 0) {
        streamIdx = av_find_best_stream(raw, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    }
    if (streamIdx < 0 || static_cast<unsigned>(streamIdx) >= raw->nb_streams ||
        raw->streams[streamIdx]->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) {
        return {{"ok", false}, {"code", "no_audio_stream"},
                {"message", "requested audio stream not found"}, {"requestedStreamIndex", audioStreamIndex}};
    }
    auto* st = raw->streams[streamIdx];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) {
        return {{"ok", false}, {"code", "codec_unavailable"}, {"message", "audio decoder not found"}};
    }
    auto freeDec = [](AVCodecContext* c) { avcodec_free_context(&c); };
    std::unique_ptr<AVCodecContext, decltype(freeDec)> dec(avcodec_alloc_context3(codec), freeDec);
    if (!dec || avcodec_parameters_to_context(dec.get(), st->codecpar) < 0 ||
        avcodec_open2(dec.get(), codec, nullptr) < 0) {
        return {{"ok", false}, {"code", "decoder_open_failed"}, {"message", "cannot open audio decoder"}};
    }

    const int sampleRate = dec->sample_rate > 0 ? dec->sample_rate : 48000;
    const int inputChannels=std::max(1,dec->ch_layout.nb_channels);
    if ((channel!="stereo" && channel!="left" && channel!="right") || (channel=="right" && inputChannels<2))
        return {{"ok",false},{"code","invalid_audio_channel"},{"message","请重新选择声道"}};
    const int channels=channel=="stereo"?inputChannels:1;
    const double s0 = std::max(0.0, startSec);
    const double dur = durationSec > 0.0 ? durationSec : 5.0;
    const int64_t skipSamples = static_cast<int64_t>(std::llround(s0 * sampleRate));
    const int64_t wantSamples = static_cast<int64_t>(std::llround(dur * sampleRate));

    auto freePkt = [](AVPacket* p) { av_packet_free(&p); };
    auto freeFrm = [](AVFrame* f) { av_frame_free(&f); };
    std::unique_ptr<AVPacket, decltype(freePkt)> pkt(av_packet_alloc(), freePkt);
    std::unique_ptr<AVFrame, decltype(freeFrm)> frm(av_frame_alloc(), freeFrm);

    std::vector<int16_t> pcm;
    pcm.reserve(static_cast<size_t>(wantSamples) * channels);
    int64_t seenSamples = 0;
    double peakAbs = 0.0;
    double sumSq = 0.0;
    int64_t keptCount = 0;

    auto drain = [&]() {
        while (avcodec_receive_frame(dec.get(), frm.get()) == 0) {
            for (int i = 0; i < frm->nb_samples; ++i) {
                if (seenSamples >= skipSamples && static_cast<int64_t>(pcm.size() / channels) < wantSamples) {
                    for (int ch = 0; ch < channels; ++ch) {
                        const float v = std::clamp(readSampleAsFloat(frm.get(), channel=="right"?1:ch, i), -1.0f, 1.0f);
                        peakAbs = std::max(peakAbs, static_cast<double>(std::abs(v)));
                        sumSq += static_cast<double>(v) * v;
                        ++keptCount;
                        pcm.push_back(static_cast<int16_t>(std::llround(v * 32767.0f)));
                    }
                }
                ++seenSamples;
            }
            av_frame_unref(frm.get());
        }
    };

    while (av_read_frame(raw, pkt.get()) >= 0) {
        if (pkt->stream_index == streamIdx) {
            if (avcodec_send_packet(dec.get(), pkt.get()) == 0) drain();
        }
        av_packet_unref(pkt.get());
        if (static_cast<int64_t>(pcm.size() / channels) >= wantSamples) break;
    }
    avcodec_send_packet(dec.get(), nullptr);
    drain();

    if (!writeWavPcm16(outputWav, sampleRate, channels, pcm)) {
        return {{"ok", false}, {"code", "artifact_write_failed"}, {"message", "cannot write WAV clip"}};
    }
    const double actualDur = static_cast<double>(pcm.size() / channels) / sampleRate;
    const double rms = keptCount > 0 ? std::sqrt(sumSq / keptCount) : 0.0;
    return {
        {"ok", true},
        {"kind", "source_audio"},
        {"assetVersionId", assetVersionId},
        {"streamIndex", streamIdx},{"channel",channel},
        {"sampleRate", sampleRate},
        {"channels", channels},
        {"startSec", s0},
        {"durationSec", actualDur},
        {"peakDb", linearToDb(peakAbs)},
        {"rmsDb", linearToDb(rms)},
        {"outputPath", pathToUtf8(outputWav)},
        {"artifacts", nlohmann::json::array({{
            {"path", pathToUtf8(outputWav)},
            {"mimeType", "audio/wav"},
            {"bytes", std::filesystem::file_size(outputWav, ec)}
        }})}
    };
}

bool probeAudioWindowSpeech(const std::filesystem::path& file,
                            double tSec,
                            double windowDurSec,
                            double& outRmsDb,
                            double& outSpeechRatio) {
    outRmsDb = -96.0;
    outSpeechRatio = 0.0;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) return false;
    AVFormatContext* raw = nullptr;
    AVDictionary* options = nullptr;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    if (avformat_open_input(&raw, pathToUtf8(file).c_str(), nullptr, &options) < 0) {
        av_dict_free(&options);
        return false;
    }
    av_dict_free(&options);
    auto close = [](AVFormatContext* c) { avformat_close_input(&c); };
    std::unique_ptr<AVFormatContext, decltype(close)> ctx(raw, close);
    if (avformat_find_stream_info(raw, nullptr) < 0) return false;
    const int aIdx = av_find_best_stream(raw, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (aIdx < 0) return false;
    auto* st = raw->streams[aIdx];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) return false;
    auto freeDec = [](AVCodecContext* c) { avcodec_free_context(&c); };
    std::unique_ptr<AVCodecContext, decltype(freeDec)> dec(avcodec_alloc_context3(codec), freeDec);
    if (!dec || avcodec_parameters_to_context(dec.get(), st->codecpar) < 0 ||
        avcodec_open2(dec.get(), codec, nullptr) < 0) return false;
    auto freePkt = [](AVPacket* p) { av_packet_free(&p); };
    auto freeFrm = [](AVFrame* f) { av_frame_free(&f); };
    std::unique_ptr<AVPacket, decltype(freePkt)> pkt(av_packet_alloc(), freePkt);
    std::unique_ptr<AVFrame, decltype(freeFrm)> frm(av_frame_alloc(), freeFrm);
    if (!pkt || !frm) return false;
    const int sr = dec->sample_rate > 0 ? dec->sample_rate : 48000;
    return computeWindowRmsAndSpeech(raw, aIdx, dec.get(), pkt.get(), frm.get(), sr,
                                     tSec, std::clamp(windowDurSec, 0.1, 2.0),
                                     12 * 1024 * 1024, outRmsDb, outSpeechRatio);
}

nlohmann::json analyzeSourceAudio(const std::filesystem::path& file,
                                  const std::string& assetVersionId,
                                  double startSec,
                                  double durationSec,
                                  int buckets,
                                  int streamIndex,const std::string& channel,
                                  bool includeBeats,
                                  const std::string& scanMode,
                                  int topWindows,
                                  double windowSec) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
        return {{"ok", false}, {"code", "media_missing"}, {"message", "source media file not found"},
                {"assetVersionId", assetVersionId}};
    }
    const auto info = probeLocal(file);
    if (!info.audio) {
        return {{"ok", false}, {"code", "no_audio_stream"}, {"message", "source media has no audio stream"},
                {"assetVersionId", assetVersionId}};
    }
    const double fileDur = (info.duration > 0 && info.timeBase.den > 0)
        ? (static_cast<double>(info.duration) * info.timeBase.num / info.timeBase.den)
        : 0.0;
    const uintmax_t fileBytes = std::filesystem::file_size(file, ec);
    const double spanDur = durationSec > 0.0 ? durationSec : std::max(0.0, fileDur - startSec);
    const bool useStrided = !includeBeats && (
        scanMode == "strided" ||
        ((scanMode.empty() || scanMode == "auto") &&
         fileBytes > 800ULL * 1024ULL * 1024ULL &&
         (durationSec <= 0.0 || spanDur > 300.0)));

    if (useStrided && spanDur > 5.0) {
        AVFormatContext* raw = nullptr;
        AVDictionary* options = nullptr;
        av_dict_set(&options, "protocol_whitelist", "file", 0);
        if (avformat_open_input(&raw, pathToUtf8(file).c_str(), nullptr, &options) >= 0) {
            av_dict_free(&options);
            auto close = [](AVFormatContext* c) { avformat_close_input(&c); };
            std::unique_ptr<AVFormatContext, decltype(close)> ctx(raw, close);
            if (avformat_find_stream_info(raw, nullptr) >= 0) {
                int aIdx = streamIndex;
                if (aIdx < 0) aIdx = av_find_best_stream(raw, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
                if (aIdx >= 0 && static_cast<unsigned>(aIdx) < raw->nb_streams &&
                    raw->streams[aIdx]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
                    auto* st = raw->streams[aIdx];
                    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
                    auto freeDec = [](AVCodecContext* c) { avcodec_free_context(&c); };
                    std::unique_ptr<AVCodecContext, decltype(freeDec)> dec(codec ? avcodec_alloc_context3(codec) : nullptr, freeDec);
                    auto freePkt = [](AVPacket* p) { av_packet_free(&p); };
                    auto freeFrm = [](AVFrame* f) { av_frame_free(&f); };
                    std::unique_ptr<AVPacket, decltype(freePkt)> pkt(av_packet_alloc(), freePkt);
                    std::unique_ptr<AVFrame, decltype(freeFrm)> frm(av_frame_alloc(), freeFrm);
                    if (dec && pkt && frm && avcodec_parameters_to_context(dec.get(), st->codecpar) >= 0 &&
                        avcodec_open2(dec.get(), codec, nullptr) >= 0) {
                        const int sr = dec->sample_rate > 0 ? dec->sample_rate : 48000;
                        // Cap seek count to ~36 anchors on huge HDD files to finish <= 5-6s while covering the full timeline.
                        const double strideSec = std::clamp(spanDur / 36.0, 5.0, 60.0);
                        const double probeDur = 1.5;
                        const double tBegin = std::max(0.0, startSec);
                        const double tEnd = tBegin + spanDur;
                        struct SampleWin { double start; double dur; double rmsDb; double speechRatio; double score; };
                        std::vector<SampleWin> samples;
                        nlohmann::json waveform = nlohmann::json::array();
                        double globalPeakDb = -96.0;
                        double sumRmsLin = 0.0;
                        for (double t = tBegin; t + 0.5 < tEnd; t += strideSec) {
                            double rmsDb = -96.0, spRatio = 0.0;
                            if (!computeWindowRmsAndSpeech(raw, aIdx, dec.get(), pkt.get(), frm.get(), sr,
                                                           t, probeDur, 20 * 1024 * 1024, rmsDb, spRatio)) {
                                continue;
                            }
                            const double wDur = std::min(windowSec > 0.0 ? windowSec : strideSec, tEnd - t);
                            const double normEnergy = std::clamp((rmsDb + 45.0) / 35.0, 0.0, 1.0);
                            const double score = spRatio * 0.65 + normEnergy * 0.35;
                            globalPeakDb = std::max(globalPeakDb, rmsDb);
                            sumRmsLin += std::pow(10.0, rmsDb / 20.0);
                            samples.push_back({t, wDur, rmsDb, spRatio, score});
                            waveform.push_back({
                                {"index", samples.size() - 1},
                                {"startSec", std::round(t * 100.0) / 100.0},
                                {"endSec", std::round(std::min(tEnd, t + strideSec) * 100.0) / 100.0},
                                {"peakDb", std::round(rmsDb * 10.0) / 10.0},
                                {"rmsDb", std::round(rmsDb * 10.0) / 10.0},
                                {"speechRatio", std::round(spRatio * 100.0) / 100.0},
                                {"clipped", 0},
                            });
                        }
                        if (!samples.empty()) {
                            std::vector<double> dbs;
                            dbs.reserve(samples.size());
                            for (const auto& sw : samples) dbs.push_back(sw.rmsDb);
                            std::sort(dbs.begin(), dbs.end());
                            const double noiseFloorDb = dbs[dbs.size() / 5];
                            const double avgRms = sumRmsLin / static_cast<double>(samples.size());
                            nlohmann::json res = {
                                {"ok", true},
                                {"kind", "source_audio_analysis"},
                                {"assetVersionId", assetVersionId},
                                {"analyzer", "audio-strided-v1"},
                                {"scanModeUsed", "strided"},
                                {"windowsScanned", samples.size()},
                                {"strideSec", std::round(strideSec * 100.0) / 100.0},
                                {"durationSec", std::round(spanDur * 100.0) / 100.0},
                                {"capabilities", {{"waveform", true}, {"peaks", true}, {"silence", true},
                                                  {"energySpeechActivity", true}, {"beats", false}, {"mlVad", false}}},
                                {"streamIndex", aIdx},
                                {"channel", channel},
                                {"sampleRate", sr},
                                {"channels", channel == "stereo" ? std::max(1, dec->ch_layout.nb_channels) : 1},
                                {"peakDb", std::round(globalPeakDb * 10.0) / 10.0},
                                {"rmsDb", std::round(linearToDb(avgRms) * 10.0) / 10.0},
                                {"noiseFloorDb", std::round(noiseFloorDb * 10.0) / 10.0},
                                {"clippedSamples", 0},
                                {"silenceIntervals", nlohmann::json::array()},
                                {"speechActivityIntervals", nlohmann::json::array()},
                                {"waveform", std::move(waveform)},
                            };
                            if (topWindows > 0) {
                                std::sort(samples.begin(), samples.end(), [](const SampleWin& a, const SampleWin& b) {
                                    return a.score > b.score;
                                });
                                nlohmann::json topArr = nlohmann::json::array();
                                double covered = 0.0;
                                const size_t take = std::min<size_t>(static_cast<size_t>(topWindows), samples.size());
                                for (size_t i = 0; i < take; ++i) {
                                    covered += samples[i].dur;
                                    topArr.push_back({
                                        {"startSec", std::round(samples[i].start * 100.0) / 100.0},
                                        {"durationSec", std::round(samples[i].dur * 100.0) / 100.0},
                                        {"rmsDb", std::round(samples[i].rmsDb * 10.0) / 10.0},
                                        {"speechRatio", std::round(samples[i].speechRatio * 100.0) / 100.0},
                                        {"score", std::round(samples[i].score * 1000.0) / 1000.0},
                                        {"peakKind", samples[i].speechRatio >= 0.35 ? "speech" : (samples[i].rmsDb >= -18.0 ? "energy_peak" : "ambient")},
                                    });
                                }
                                res["topWindows"] = std::move(topArr);
                                res["coverageRatio"] = std::round(std::min(1.0, covered / spanDur) * 1000.0) / 1000.0;
                                res["skippedRatio"] = std::round(std::max(0.0, 1.0 - covered / spanDur) * 1000.0) / 1000.0;
                            }
                            return res;
                        }
                    }
                }
            }
        } else {
            av_dict_free(&options);
        }
    }

    const int nBuckets = includeBeats ? std::clamp(buckets > 0 ? buckets : 256, 64, 4096)
                                      : std::clamp(buckets > 0 ? buckets : 64, 8, 2048);
    SourceTime st{}, en{};
    if (startSec > 0.0) st = SourceTime{static_cast<int64_t>(std::llround(startSec * 1000.0)), {1, 1000}};
    if (durationSec > 0.0) en = SourceTime{static_cast<int64_t>(std::llround((startSec + durationSec) * 1000.0)), {1, 1000}};
    const auto streams=probeAudioStreams(file);
    const auto selected=std::find_if(streams.begin(),streams.end(),[&](const auto& s){return streamIndex<0 || s.streamIndex==streamIndex;});
    if (selected==streams.end() || (channel=="right" && selected->channels<2) ||
        (channel!="stereo" && channel!="left" && channel!="right"))
        return {{"ok",false},{"code","invalid_audio_route"},{"message","请重新选择音流或声道"}};
    const double totalDur = durationSec > 0.0
        ? durationSec
        : (info.duration > 0 && info.timeBase.den > 0
               ? static_cast<double>(info.duration) * info.timeBase.num / info.timeBase.den - startSec
               : 0.0);
    // UI waveform resolution must not quantize a 30 s beat to 117 ms or
    // completely erase onsets from longer clips. Decode once at ~10 ms
    // resolution and merge exact sample statistics for the requested view.
    const int scale = includeBeats && totalDur > 0
        ? static_cast<int>(std::clamp(std::ceil(totalDur * 100.0 / nBuckets), 1.0, double(16384 / nBuckets)))
        : 1;
    const auto fine = audioEnvelope(file,assetVersionId,nBuckets*scale,st,en,selected->streamIndex,0,0,
                                   channel=="stereo"?-1:channel=="left"?0:1);
    std::vector<Envelope> display;
    if (scale > 1) {
        display.resize((fine.size()+scale-1)/scale);
        for (size_t i=0; i<fine.size(); ++i) display[i/scale].merge(fine[i]);
    }
    const auto& env = scale > 1 ? display : fine;
    if (env.empty()) {
        return {{"ok", false}, {"code", "audio_decode_failed"}, {"message", "unable to compute audio envelope"}};
    }

    const double bucketDur = env.empty() ? 0.0 : (totalDur / static_cast<double>(env.size()));

    double globalPeak = 0.0;
    double globalSq = 0.0;
    int64_t globalSamples = 0;
    int64_t totalClipped = 0;
    std::vector<double> bucketDb;
    bucketDb.reserve(env.size());
    nlohmann::json waveform = nlohmann::json::array();

    for (size_t i = 0; i < env.size(); ++i) {
        const auto& e = env[i];
        const double pk = std::max(std::abs(static_cast<double>(e.low)), std::abs(static_cast<double>(e.high)));
        const double rms = e.rms();
        globalPeak = std::max(globalPeak, pk);
        globalSq += e.squares;
        globalSamples += e.count;
        totalClipped += e.clipped;
        const double db = linearToDb(rms);
        bucketDb.push_back(db);
        waveform.push_back({
            {"index", i},
            {"startSec", startSec + i * bucketDur},
            {"endSec", startSec + (i + 1) * bucketDur},
            {"peakDb", linearToDb(pk)},
            {"rmsDb", db},
            {"clipped", e.clipped}
        });
    }

    auto sortedDb = bucketDb;
    std::sort(sortedDb.begin(), sortedDb.end());
    const double noiseFloorDb = sortedDb.empty() ? -96.0 : sortedDb[sortedDb.size() / 5];
    const double silenceThreshDb = -45.0;
    const double speechThreshDb = std::max(-35.0, noiseFloorDb + 8.0);

    auto collectIntervals = [&](auto pred) {
        nlohmann::json arr = nlohmann::json::array();
        bool active = false;
        size_t sIdx = 0;
        for (size_t i = 0; i < bucketDb.size(); ++i) {
            const bool hit = pred(bucketDb[i]);
            if (hit && !active) { active = true; sIdx = i; }
            else if (!hit && active) {
                arr.push_back({{"startSec", startSec + sIdx * bucketDur}, {"endSec", startSec + i * bucketDur}});
                active = false;
            }
        }
        if (active) {
            arr.push_back({{"startSec", startSec + sIdx * bucketDur}, {"endSec", startSec + bucketDb.size() * bucketDur}});
        }
        return arr;
    };

    const double globalRms = globalSamples > 0 ? std::sqrt(globalSq / globalSamples) : 0.0;
    nlohmann::json result = {
        {"ok", true},
        {"kind", "source_audio_analysis"},
        {"assetVersionId", assetVersionId},
        {"analyzer", "audio-envelope-v1"},
        {"scanModeUsed", "full"},
        {"capabilities", {{"waveform", true}, {"peaks", true}, {"silence", true},
                          {"energySpeechActivity", true}, {"beats", includeBeats}, {"mlVad", false}}},
        {"streamIndex",selected->streamIndex},{"channel",channel},
        {"sampleRate", selected->sampleRate},
        {"channels", channel=="stereo"?selected->channels:1},
        {"peakDb", linearToDb(globalPeak)},
        {"rmsDb", linearToDb(globalRms)},
        {"noiseFloorDb", noiseFloorDb},
        {"clippedSamples", totalClipped},
        {"silenceIntervals", collectIntervals([&](double db) { return db <= silenceThreshDb; })},
        {"speechActivityIntervals", collectIntervals([&](double db) { return db >= speechThreshDb; })},
        {"waveform", waveform}
    };
    if (includeBeats) {
        const double beatStep = totalDur / fine.size();
        std::vector<double> rms(fine.size(), 0.0);
        double maxRms = 0.0, sumRms = 0.0;
        for (size_t i = 0; i < fine.size(); ++i) {
            rms[i] = fine[i].rms();
            maxRms = std::max(maxRms, rms[i]);
            sumRms += rms[i];
        }
        const double meanRms = fine.empty() ? 0.0 : sumRms / static_cast<double>(fine.size());
        nlohmann::json beats = nlohmann::json::array();
        std::string bStatus = "no_beats_detected";
        double bpm = 0.0, conf = 0.0;
        if (fine.size() >= 16 && beatStep > 0.0 && maxRms >= 0.015 && meanRms >= 0.002) {
            std::vector<double> flux(fine.size(), 0.0);
            double maxFlux = 0.0, sumFlux = 0.0, zeroLag = 0.0;
            for (size_t i = 1; i < fine.size(); ++i) {
                const double d = rms[i] - rms[i - 1];
                if (d > 0.0) { flux[i] = d; maxFlux = std::max(maxFlux, d); sumFlux += d; zeroLag += d * d; }
            }
            const int minLag = std::max(2, static_cast<int>(std::floor((60.0 / 180.0) / beatStep)));
            const int maxLag = std::min<int>(static_cast<int>(flux.size()) / 2, static_cast<int>(std::ceil((60.0 / 60.0) / beatStep)));
            if (zeroLag > 1e-9 && maxFlux >= 0.01 && minLag < maxLag) {
                int bestLag = minLag;
                double bestScore = -1.0;
                for (int lag = minLag; lag <= maxLag; ++lag) {
                    double corr = 0.0;
                    for (size_t i = 0; i + static_cast<size_t>(lag) < flux.size(); ++i) corr += flux[i] * flux[i + static_cast<size_t>(lag)];
                    if (corr / zeroLag > bestScore) { bestScore = corr / zeroLag; bestLag = lag; }
                }
                bpm = std::round((60.0 / (static_cast<double>(bestLag) * beatStep)) * 10.0) / 10.0;
                conf = std::clamp(std::round(bestScore * 1000.0) / 1000.0, 0.0, 1.0);
                const int minGap = std::max(2, static_cast<int>(std::floor(0.22 / beatStep)));
                const double thresh = std::max((sumFlux / flux.size()) * 1.45, maxFlux * 0.22);
                int lastIdx = -minGap, bNum = 0;
                for (size_t i = 1; i + 1 < flux.size(); ++i) {
                    if (flux[i] >= thresh && flux[i] >= flux[i - 1] && flux[i] >= flux[i + 1] && static_cast<int>(i) - lastIdx >= minGap) {
                        beats.push_back({{"timeSec", std::round((startSec + i * beatStep) * 1000.0) / 1000.0},
                                         {"strength", std::round((flux[i] / maxFlux) * 1000.0) / 1000.0},
                                         {"downbeat", (bNum % 4) == 0}});
                        lastIdx = static_cast<int>(i);
                        if (++bNum >= 512) break;
                    }
                }
                if (beats.size() >= 2) bStatus = (conf >= 0.22) ? "detected" : "weak_rhythm";
                else { bpm = 0.0; conf = 0.0; beats = nlohmann::json::array(); }
            }
        }
        result["beatsStatus"] = bStatus;
        result["bpm"] = bpm;
        result["beatConfidence"] = conf;
        result["beats"] = std::move(beats);
    }
    return result;
}

nlohmann::json reviewProgramFrames(const Sequence& sequence,
                                   const MediaInputs& mediaInputs,
                                   const std::filesystem::path& cacheDir,
                                   const std::vector<int64_t>& frames,
                                   int maxDimension,
                                   bool makeContactSheet,
                                   Engine* cachedEngine,
                                   const std::string& format,
                                   bool labelTiles,
                                   const std::string& previewLut) {
    const std::string normFmt = normalizeImageFormat(format);
    if (normFmt.empty()) {
        return {{"ok", false}, {"code", "invalid_arguments"},
                {"message", "unsupported image format (use 'jpeg' or 'png'; 'ppm' was removed)"}};
    }
    const std::string ext = imageExtension(normFmt);
    const std::string mime = imageMimeType(normFmt);
    std::unique_ptr<Engine> localEngine;
    const bool cacheHit = (cachedEngine != nullptr && cachedEngine->ok());
    Engine* engPtr = cachedEngine;
    if (!cacheHit) {
        localEngine = std::make_unique<Engine>();
        engPtr = localEngine.get();
    }
    Engine& engine = *engPtr;
    if (!engine.ok()) {
        return {{"ok", false}, {"code", "media_engine_unavailable"}, {"message", engine.error()}};
    }
    if (!cacheHit) {
        engine.setMediaInputs(mediaInputs);
        if (!engine.buildGraph(sequence)) {
            return {{"ok", false}, {"code", "graph_build_failed"}, {"message", engine.error()}, {"graphLog", engine.graphLog()}};
        }
    }
    const int maxD = std::clamp(maxDimension > 0 ? maxDimension : 640, 64, 3840);
    std::string framesSig;
    for (size_t i = 0; i < frames.size(); ++i) {
        if (i) framesSig.push_back(',');
        framesSig += std::to_string(frames[i]);
    }
    const std::string baseKeyInput = sequence.sequenceId + "|rev" + std::to_string(sequence.revision) + "|" +
                                     mediaInputsDigest(mediaInputs) + "|" + std::to_string(maxD) + "|" +
                                     normFmt + "|" + previewLut;
    const std::string cacheKey = project::sha256Bytes(baseKeyInput).substr(0, 16);
    const std::string sheetKey = project::sha256Bytes(baseKeyInput + "|sheet|" + framesSig + (labelTiles ? "|L1" : "|L0")).substr(0, 16);
    const auto outDir = cacheDir / ("prog-" + sequence.sequenceId + "-r" + std::to_string(sequence.revision) + "-" + cacheKey);
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);

    nlohmann::json artifacts = nlohmann::json::array();
    std::vector<BoardTile> tiles;
    const BuiltinLutSpec* lutSpec = nullptr;
    if (!isNoopLutPreset(previewLut)) {
        lutSpec = findBuiltinLut(isAutoLutPreset(previewLut) ? "auto_rec709" : previewLut);
        if (!lutSpec) {
            return {{"ok", false}, {"code", "invalid_arguments"},
                    {"message", "unknown previewLut preset: " + previewLut}};
        }
    }
    const double fpsVal = (sequence.frameRate.num > 0 && sequence.frameRate.den > 0) ? sequence.frameRate.toDouble() : 25.0;
    for (int64_t f : frames) {
        const int64_t frame = std::max<int64_t>(0, f);
        int w = 0, h = 0;
        std::vector<uint8_t> rgb;
        if (!engine.getFrameRgb(frame, w, h, rgb, maxD)) {
            return {{"ok", false}, {"code", "render_frame_failed"},
                    {"message", "failed to render program frame " + std::to_string(frame)}};
        }
        if (lutSpec) applyCubeLutRgb24(lutSpec->parsed, rgb, 1.0);
        const auto imgPath = outDir / ("program-f" + std::to_string(frame) + ext);
        if (!writeRgbImage(imgPath, w, h, rgb, normFmt, 80)) {
            return {{"ok", false}, {"code", "artifact_write_failed"}, {"message", "cannot write program frame"}};
        }
        artifacts.push_back({
            {"path", pathToUtf8(imgPath)},
            {"mimeType", mime},
            {"frame", frame},
            {"width", w},
            {"height", h}
        });
        if (makeContactSheet) {
            std::string lbl = labelTiles ? ("F" + std::to_string(frame) + " " + formatTimeLabel(static_cast<double>(frame) / fpsVal)) : "";
            tiles.push_back({w, h, std::move(rgb), std::move(lbl)});
        }
    }

    nlohmann::json out = {
        {"ok", true},
        {"kind", "program_frames"},
        {"sequenceId", sequence.sequenceId},
        {"revision", sequence.revision},
        {"format", normFmt},
        {"previewLut", previewLut},
        {"cacheKey", cacheKey},
        {"engineCacheHit", cacheHit},
        {"graphLog", engine.graphLog()},
        {"artifacts", artifacts}
    };
    if (makeContactSheet && !tiles.empty()) {
        const auto sheetPath = outDir / ("program-contact-sheet-" + sheetKey + ext);
        if (writeContactBoard(sheetPath, tiles, 4, labelTiles, normFmt, 80)) {
            out["contactSheetPath"] = pathToUtf8(sheetPath);
            out["outputPath"] = pathToUtf8(sheetPath);
            out["sheetMimeType"] = mime;
            out["sheetKey"] = sheetKey;
        }
    }
    if (!out.contains("outputPath") && !artifacts.empty()) {
        out["outputPath"] = artifacts[0]["path"];
    }
    return out;
}

nlohmann::json reviewProgramRange(const Sequence& sequence,
                                  const MediaInputs& mediaInputs,
                                  const std::filesystem::path& outputMp4,
                                  int64_t beginFrame,
                                  int64_t endFrame,
                                  Engine* cachedEngine) {
    if (endFrame <= beginFrame || beginFrame < 0) {
        return {{"ok", false}, {"code", "invalid_range"}, {"message", "endFrame must be > beginFrame >= 0"}};
    }
    std::unique_ptr<Engine> localEngine;
    const bool cacheHit = (cachedEngine != nullptr && cachedEngine->ok());
    Engine* engPtr = cachedEngine;
    if (!cacheHit) {
        localEngine = std::make_unique<Engine>();
        engPtr = localEngine.get();
    }
    Engine& engine = *engPtr;
    if (!engine.ok()) {
        return {{"ok", false}, {"code", "media_engine_unavailable"}, {"message", engine.error()}};
    }
    if (!cacheHit) {
        engine.setMediaInputs(mediaInputs);
        if (!engine.buildGraph(sequence)) {
            return {{"ok", false}, {"code", "graph_build_failed"}, {"message", engine.error()}, {"graphLog", engine.graphLog()}};
        }
    }
    const int fps = std::max(1, static_cast<int>(std::llround(sequence.frameRate.toDouble())));
    std::error_code ec;
    std::filesystem::create_directories(outputMp4.parent_path(), ec);
    const auto rep = engine.exportRange(outputMp4, beginFrame, endFrame, fps);
    if (!std::filesystem::is_regular_file(outputMp4, ec) || std::filesystem::file_size(outputMp4, ec) == 0) {
        return {{"ok", false}, {"code", "export_failed"}, {"message", rep.notes.empty() ? "program range export failed" : rep.notes}};
    }
    return {
        {"ok", true},
        {"kind", "program_range"},
        {"engineCacheHit", cacheHit},
        {"sequenceId", sequence.sequenceId},
        {"revision", sequence.revision},
        {"beginFrame", beginFrame},
        {"endFrame", endFrame},
        {"fps", fps},
        {"width", rep.width},
        {"height", rep.height},
        {"frameCount", rep.frameCount},
        {"sampleRate", rep.sampleRate},
        {"outputPath", pathToUtf8(outputMp4)},
        {"artifacts", nlohmann::json::array({{
            {"path", pathToUtf8(outputMp4)},
            {"mimeType", "video/mp4"},
            {"bytes", std::filesystem::file_size(outputMp4, ec)}
        }})}
    };
}

}  // namespace manduo::media
