#pragma once
#include "domain/Model.h"
#include <algorithm>
#include <filesystem>

// Everything already baked into the first mixed samples. The output device
// and monitor volume are deliberately read only when opening the device.
struct MonitorStart {
    struct Range {
        int begin, end;
        int forward(int at) const { return at<begin || at>=end-1 ? begin : at; }
        bool operator==(const Range&) const = default;
    };
    static Range range(int duration,int first,int last,int loop) {
        return loop==2 && last>first && first<duration
            ? Range{first,std::min(last,duration)} : Range{0,duration};
    }
    Range bounds;
    int frame;
    bool program,loop;
    int64_t revision;
    std::string asset;
    std::filesystem::path path;
    manduo::Rational rate;
    manduo::AudioParams route;
    bool operator==(const MonitorStart&) const = default;
};
