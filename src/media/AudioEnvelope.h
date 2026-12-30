#pragma once
#include "domain/Range.h"
#include <filesystem>
#include <vector>
#include <string>
#include <cmath>
#include <atomic>
#include <functional>

namespace manduo::media {
// Fast monitor input for the default stereo track of a self-contained
// 48 kHz AAC or PCM MP4 clip. The consumer controls backpressure and cancellation.
bool streamMonitorStereo(const std::filesystem::path&, SourceTime end,
                         const std::function<bool(const float*,int)>& consume);
// Centred 16 kHz mono RMS envelope for alignment. One value per time window.
std::vector<float> alignmentEnvelope(const std::filesystem::path& path, int windowMs,
                                     const std::atomic_bool* cancel, int* audioStream = nullptr);
struct Envelope {
    float low{}, high{};
    double squares{};
    int64_t count{}, clipped{};
    double rms() const {return count ? std::sqrt(squares/count) : 0;}
    void add(float v) {
        if (!count) low=high=v;
        else { low=std::min(low,v); high=std::max(high,v); }
        squares+=double(v)*v; ++count;
        if (std::abs(v)>=32767.f/32768) ++clipped;
    }
    void merge(const Envelope& other) {
        if (!other.count) return;
        if (!count) { *this=other; return; }
        low=std::min(low,other.low); high=std::max(high,other.high);
        squares+=other.squares; count+=other.count; clipped+=other.clipped;
    }
};
// Local-file decoder. Call on the thumbnail worker, never the playback clock.
// The editor can request [offset, offset+width) of fullWidth display columns.
// A zero fullWidth requests the whole envelope, as in source analysis.
// A retimed page supplies width+1 absolute source seconds. Equal adjacent
// boundaries are silent timeline holds, not repeated source samples.
std::vector<Envelope> audioEnvelope(const std::filesystem::path& path,const std::string& identity,
                                    int width,SourceTime start={},SourceTime end={},int requestedStream=-1,
                                    int offset=0,int fullWidth=0,int channel=-1,
                                    const std::vector<double>& columnSeconds={});
// One RMS value per source frame at project rate. Stream is an absolute AVStream index.
std::vector<float> dialogueLevels(const std::filesystem::path&,SourceTime start,SourceTime end,
                                  Rational fps,int stream,int channel,const std::atomic_bool* cancel=nullptr);
}
