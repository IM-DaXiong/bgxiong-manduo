#include "Silence.h"
#include "MediaProbe.h"
#include "domain/SpeedMap.h"
#include <numbers>
#include <stdexcept>

namespace manduo::media {
namespace {
// Original-rate 50 Hz high-pass, with independent history for each channel.
// Keep only the boundaries, even when the clip spans hours of PCM.
struct QuietDetector {
    struct Delay { double x1{}, x2{}, y1{}, y2{}; } state[2];
    double b{}, a1{}, a2{}, limit{};
    int64_t minimum{}, samples{}, quiet{};
    bool below = true;
    std::vector<HalfOpenRange> spans;

    QuietDetector(int rate, int db, int64_t minMs, bool pcm16) {
        const double w = 2 * std::numbers::pi * 50 / rate;
        const double alpha = std::sin(w) / (2 * .707);
        const double norm = 1 / (1 + alpha);
        b = (1 + std::cos(w)) * .5 * norm;
        a1 = -2 * std::cos(w) * norm;
        a2 = (1 - alpha) * norm;
        limit = std::pow(10., db / 20.);
        if (pcm16) limit = std::floor(limit * 32767.) / 32768.;
        minimum = mulDivRound(std::max<int64_t>(1, minMs), rate, 1000);
    }
    void flush() {
        if (quiet >= minimum) spans.push_back({samples - quiet, samples});
        quiet = 0;
    }
    void push(double x, int channel, int count) {
        auto& z = state[channel];
        const double y = b * (x - 2 * z.x1 + z.x2) - a1 * z.y1 - a2 * z.y2;
        z = {x, z.x1, y, z.y1};
        below &= std::abs(y) < limit;
        if (channel + 1 < count) return;
        if (below) ++quiet;
        else flush();
        ++samples;
        below = true;
    }
};

// Quantize retained spans on the source grid. Carry the cumulative duration
// error across cuts, bounding each end correction to one frame.
std::vector<HalfOpenRange> retainedFrames(const std::vector<HalfOpenRange>& keep,
                                          Rational rate, int64_t length) {
    const auto frame = [&](int64_t ms) {
        return std::min(length, mulDivRound(ms, rate.num, 1000 * rate.den));
    };
    std::vector<HalfOpenRange> result;
    int64_t requested = 0, used = 0;
    for (size_t i = 0; i < keep.size(); ++i) {
        const auto start = std::min(length - 1, frame(keep[i].begin));
        const auto nearest = std::max(start + 1, frame(keep[i].end));
        const auto next = i + 1 < keep.size() ? frame(keep[i+1].begin) : length;
        requested += keep[i].duration();
        const auto end = std::clamp(start + std::max<int64_t>(1, frame(requested) - used),
            std::max(start + 1, nearest - 1), std::min({length, nearest + 1, std::max(next, nearest)}));
        if (!result.empty() && start <= result.back().end) {
            used += std::max<int64_t>(0, end - result.back().end);
            result.back().end = std::max(result.back().end, end);
        } else {
            used += end - start;
            result.push_back({start, end});
        }
    }
    return result;
}
}

std::vector<HalfOpenRange> detectSilence(const std::filesystem::path& path, const Clip& clip,
                                         Rational fps, SilenceOptions opt, const std::atomic_bool* cancel) {
    const auto cancelled = [&] { return cancel && cancel->load(std::memory_order_relaxed); };
    if (cancelled()) throw std::runtime_error("已取消去静音分析");
    if (opt.track < 1 || opt.track > 128 || opt.thresholdDb < -90 || opt.thresholdDb > 0 ||
        opt.headFrames < 0 || opt.headFrames > 30 || opt.tailFrames < 0 || opt.tailFrames > 30 ||
        opt.minFrames < 1 || opt.minFrames > 120 || fps.num <= 0 || fps.den <= 0)
        throw std::runtime_error("请检查去静音参数与工程帧率");
    const double first = ticksToProjectFrameDouble(clip.sourceStart.pts, clip.sourceStart.timeBase, fps);
    const double last = ticksToProjectFrameDouble(clip.sourceEnd.pts, clip.sourceEnd.timeBase, fps);
    if (clip.timeline.empty() || first < 0 || last <= first ||
        clip.sourceStart.timeBase.num <= 0 || clip.sourceStart.timeBase.den <= 0)
        throw std::runtime_error("片段的源入出点无效");
    const auto streams = probeAudioStreams(path);
    if (size_t(opt.track) > streams.size())
        throw std::runtime_error("无法读取所选音轨，请检查素材和音轨序号");
    const auto& track = streams[opt.track - 1];
    if (track.sampleRate < 8000 || track.sampleRate > 192000 || track.channels < 1 || track.channels > 2)
        throw std::runtime_error("请选择采样率为 8–192 kHz 的单声道或双声道音轨");
    const auto info = probeLocal(path, fps, true);
    if (!info.audio) throw std::runtime_error("无法读取素材音轨");
    if (info.video && info.variable) throw std::runtime_error("暂不支持可变帧率素材，请先转换为固定帧率");
    const auto sourceFps = info.video ? info.fps : fps;
    const auto ms = [&](int frames) { return mulDivRound(frames, 1000 * fps.den, fps.num); };
    const auto head = ms(opt.headFrames), tail = ms(opt.tailFrames), minimum = ms(opt.minFrames);
    const auto rate = track.sampleRate;
    // The reference uses a truncated integer cutoff only for PCM in
    // movie containers. Standalone WAV/AIFF readers compare floats.
    auto ext = path.extension().u8string();
    for (auto& c : ext) if (c >= u8'A' && c <= u8'Z') c += u8'a' - u8'A';
    const bool embedded = ext != u8".wav" && ext != u8".wave" && ext != u8".aiff" && ext != u8".aif";
    QuietDetector detector(rate, opt.thresholdDb, minimum,
        embedded && (track.codec == "pcm_s16le" || track.codec == "pcm_s16be"));
    const bool ok = decode(path, [&](float x, int hz, int n, int channel) {
        if (cancelled() || hz != rate || n != track.channels) return false;
        detector.push(x, channel, n);
        return true;
    }, nullptr, track.streamIndex, clip.sourceStart, clip.sourceEnd);
    if (cancelled()) throw std::runtime_error("已取消去静音分析");
    if (!ok || !detector.samples) throw std::runtime_error("无法解码所选音轨，请检查原片和片段范围");
    if (detector.samples == detector.quiet)
        throw std::runtime_error("当前音轨没有可保留的片段，请检查音轨或静音阈值");
    detector.flush();
    const auto duration = int64_t(std::llround((last - first) * 1000 / fps.toDouble()));
    const auto sampleMs = [&](int64_t sample) {
        return std::min(duration, mulDivRound(mulDivRound(sample, 1000000, rate), 1, 1000));
    };
    // No audio past the end of the selected stream. Keep it separate from
    // any short pause in the final packet, as in the source detector.
    const auto decoded = sampleMs(detector.samples);
    std::vector<HalfOpenRange> keep;
    const auto retain = [&](int64_t begin, int64_t end) {
        if (begin >= end) return;
        begin = std::max<int64_t>(0, begin - head);
        end = std::min(duration, end + tail);
        if (!keep.empty() && begin <= keep.back().end) keep.back().end = std::max(keep.back().end, end);
        else keep.push_back({begin, end});
    };
    int64_t cursor = 0;
    for (const auto& quiet : detector.spans) {
        const auto a = sampleMs(quiet.begin), b = sampleMs(quiet.end);
        if (b - a < minimum) continue;
        retain(cursor, a);
        cursor = b;
    }
    // A fractional final timeline frame may extend beyond EOF. Do not
    // turn a missing sub-frame after detected silence into a new utterance.
    if (cursor < decoded) retain(cursor, duration - decoded >= minimum ? decoded : duration);
    if (keep.empty()) throw std::runtime_error("当前音轨没有可保留的片段，请检查音轨或静音阈值");
    const auto length = std::max<int64_t>(1, std::llround((last - first) * sourceFps.toDouble() / fps.toDouble()));
    const SpeedMap speed(clip.speed, first, last);
    const auto toTimeline = [&](int64_t frame) -> int64_t {
        if (!frame) return clip.timeline.begin;
        if (frame >= length) return clip.timeline.end;
        const double u = first + frame * fps.toDouble() / sourceFps.toDouble();
        return clip.timeline.begin + std::clamp<int64_t>(std::llround(speed.timelineAtSource(u)),
                                                          0, clip.timeline.duration());
    };
    std::vector<HalfOpenRange> cuts;
    cursor = clip.timeline.begin;
    for (const auto& part : retainedFrames(keep, sourceFps, length)) {
        const auto a = std::min(clip.timeline.end - 1, toTimeline(part.begin));
        const auto b = std::min(clip.timeline.end, std::max(a + 1, toTimeline(part.end)));
        if (cursor < a) cuts.push_back({cursor, a});
        cursor = std::max(cursor, b);
    }
    if (cursor < clip.timeline.end) cuts.push_back({cursor, clip.timeline.end});
    return cuts;
}
}
