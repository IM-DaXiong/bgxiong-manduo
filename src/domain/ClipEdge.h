#pragma once
#include "Model.h"
#include "SpeedMap.h"

namespace manduo {

// Offset is on the clip's timeline, relative to its original left edge.
// Use the actual two end points to avoid a rounding jump at an untouched edge.
inline SourceTime sourceEdge(const Clip& c,int64_t offset,const Rational& rate) {
    if (!offset) return c.sourceStart;
    if (offset==c.timeline.duration()) return c.sourceEnd;
    const auto tb=c.sourceStart.timeBase;
    if (c.speed && !c.speed->keys.empty()) {
        const auto u0=ticksToProjectFrameDouble(c.sourceStart.pts,tb,rate);
        const auto u1=ticksToProjectFrameDouble(c.sourceEnd.pts,c.sourceEnd.timeBase,rate);
        const SpeedMap map(c.speed,u0,u1);
        const double t=offset>c.timeline.duration()
            ? map.totalTimelineFrames()+double(offset-c.timeline.duration()) : double(offset);
        return {projectFrameDoubleToTicks(map.sourceAtTimeline(t),tb,rate),tb};
    }
    // Keep any sub-frame source offset, including on repeated 29.97 fps edits.
    const auto origin=ticksToProjectFrame(c.sourceStart.pts,tb,rate);
    if (offset>0 && origin>INT64_MAX-offset) throw std::overflow_error("source frame overflow");
    auto tick=[&](int64_t f){return ticksToProjectFrame(f,{rate.den,rate.num},{tb.den,tb.num});};
    const auto delta=tick(origin+offset)-tick(origin);
    if (delta>0 && c.sourceStart.pts>INT64_MAX-delta) throw std::overflow_error("source tick overflow");
    return {c.sourceStart.pts+delta,tb};
}

// A hold at an exact source boundary belongs to the two pieces only for
// their respective elapsed times. Copying it whole to both would double it.
inline void sliceSpeed(Clip& c,const SourceTime& at,int64_t offset,bool left,const Rational& rate) {
    if (!c.speed || c.speed->keys.empty()) return;
    const auto u=ticksToProjectFrameDouble(at.pts,at.timeBase,rate);
    auto curves=splitSpeedCurveAtSource(*c.speed,u);
    auto& half=left ? curves.first : curves.second;
    auto& key=left ? half.keys.back() : half.keys.front();
    if (key.holdFrames>0) {
        const auto u0=ticksToProjectFrameDouble(c.sourceStart.pts,c.sourceStart.timeBase,rate);
        const double end=SpeedMap(c.speed,u0,u).totalTimelineFrames();
        const double remaining=std::clamp(end-offset,0.,key.holdFrames);
        const bool atHold=std::abs(key.source-u)<1e-8 &&
            std::any_of(c.speed->keys.begin(),c.speed->keys.end(),[&](const auto& k){return std::abs(k.source-u)<1e-8;});
        if (atHold) key.holdFrames=left ? key.holdFrames-remaining : remaining;
        else if (std::abs(key.source-u)<1e-8) key.holdFrames=0;
        if (key.speed==0) key.speed=evalSpeedCurveAtSource(*c.speed,key.source);
    }
    if (half.durationMode=="keep") half.fixedDuration=left ? offset : c.timeline.duration()-offset;
    c.speed=std::move(half);
}

inline void sliceAt(Clip& c,int64_t frame,bool left,const Rational& rate) {
    const auto offset=frame-c.timeline.begin;
    const auto at=sourceEdge(c,offset,rate);
    sliceSpeed(c,at,offset,left,rate);
    if (left) {
        c.timeline.end=frame;
        c.sourceEnd=at;
        c.transform.transition={};
        c.transform.fadeOut=0;
        c.audio.fadeOutFrames=0;
    } else {
        c.timeline.begin=frame;
        c.sourceStart=at;
        c.transform.fadeIn=0;
        c.audio.fadeInFrames=0;
    }
    const auto duration=c.timeline.duration();
    c.transform.fadeIn=int(std::min<int64_t>(c.transform.fadeIn,duration));
    c.transform.fadeOut=int(std::min<int64_t>(c.transform.fadeOut,duration));
    c.audio.fadeInFrames=std::min(c.audio.fadeInFrames,duration);
    c.audio.fadeOutFrames=std::min(c.audio.fadeOutFrames,duration);
    trimDuck(c.audio.duck,left ? 0 : offset,duration);
}

} // namespace manduo
