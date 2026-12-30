#pragma once
#include "domain/Model.h"
#include <filesystem>
#include <string>
#include <vector>

namespace manduo::media {
struct SourceInfo {
    Rational fps{24,1}, timeBase{1,24}, pixelAspect{1,1};
    int64_t start{}, duration{};
    int frames{}, width{}, height{}, rotation{}, sampleRate{}, channels{};
    bool video{}, audio{}, still{}, variable{};
    double measuredFps{};
    int64_t streamBitRate{};
    int streamIndex{-1};
    std::string timecode, reel, timecodeSource;
    int64_t timecodeFrame{-1};
    bool timecodeConflict{}, reelConflict{}, sourceRateKnown{};
    std::string creationTime, codecName, pixFmt, colorSpace, colorTransfer, colorPrimaries;
    bool logSuspected{};
    bool logHistogramChecked{};
    double lumaP05{};
    double lumaP95{};
    std::string recommendedLut;
};
std::vector<int64_t> presentationTimes(const std::filesystem::path&, const SourceInfo&);
struct AudioStreamInfo {
    int ordinal{};
    int streamIndex{};
    int sampleRate{};
    int channels{};
    std::string codec;
    std::string language;
};
std::vector<AudioStreamInfo> probeAudioStreams(const std::filesystem::path& file);
inline int streamNumber(const std::vector<AudioStreamInfo>& streams,const AudioParams& route) {
    if (route.audioStreamIndex<0 || size_t(route.audioStreamIndex)>=streams.size()) return -1;
    const auto& stream=streams[route.audioStreamIndex];
    if ((route.channel=="right" && stream.channels<2) ||
        (route.channel!="left" && route.channel!="right" && route.channel!="stereo")) return -1;
    return stream.streamIndex;
}
SourceInfo probeLocal(const std::filesystem::path& file, Rational projectRate={24,1}, bool headerOnly=false);
}
