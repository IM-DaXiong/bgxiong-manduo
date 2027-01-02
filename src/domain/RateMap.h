#pragma once
#include "Model.h"
#include <stdexcept>
#include <unordered_set>

namespace manduo {
struct RateError : std::runtime_error {
    const char* code;
    RateError(const char* reason,const char* message):std::runtime_error(message),code(reason) {}
};

// Operates on a snapshot. Source PTS, speeds and normalized handle heights are invariant.
inline void convertRate(Sequence& seq,Rational rate,int64_t* begin=nullptr,int64_t* end=nullptr) {
    if (rate==seq.frameRate) return;
    const auto old=seq.frameRate;
    seq.frameRate=rate.reduced();
    const auto num=mulDivChecked(rate.num,old.den,1,false);
    const auto den=mulDivChecked(rate.den,old.num,1,false);
    auto convert=[&](int64_t f) {
        auto result=mulDivRound(f,num,den);
        if (result<0 || result>INT32_MAX) throw RateError("invalid_range","换算后超过工程帧数限制");
        return result;
    };
    for (auto& ref:seq.nested) {
        ref.begin=convert(ref.begin);ref.end=convert(ref.end);
        if (ref.end<=ref.begin) throw RateError("short_nested","复合片段换算后不足一帧");
    }
    auto remapVisualKeys=[&](auto& keys,int64_t origin=0) {
        int64_t previous=-1;
        for (auto& key:keys) {
            if (key.frame<0 || key.frame>INT32_MAX) throw RateError("invalid_range","画面关键帧超出工程范围");
            key.frame=convert(origin+key.frame)-convert(origin);
            if (key.frame<=previous)
                throw RateError("short_keys","蒙版或校色关键帧会重合，请先调整间隔");
            previous=key.frame;
        }
    };
    for (auto& layer:seq.adjustments) {
        remapVisualKeys(layer.transform.effects.gradeKeys,layer.begin);
        layer.begin=convert(layer.begin);
        layer.end=convert(layer.end);
        if (layer.end<=layer.begin) throw RateError("short_adjustment","调整图层不足一帧，请先调整范围");
    }
    for (auto* tracks:{&seq.videoTracks,&seq.audioTracks}) for (auto& t:*tracks) for (auto& c:t.clips) {
        const auto previousBegin=c.timeline.begin;
        c.timeline={convert(c.timeline.begin),convert(c.timeline.end)};
        if (c.timeline.duration()<=0) throw RateError("short_clip","有片段会缩为零帧，请先调整剪点");
        const auto len=c.timeline.duration();
        auto fade=[&](int64_t n){return std::min(len,convert(n));};
        c.audio.fadeInFrames=fade(c.audio.fadeInFrames);
        c.audio.fadeOutFrames=fade(c.audio.fadeOutFrames);
        int64_t priorDuck=-1;
        for (auto& key:c.audio.duck) {
            key.frame=convert(previousBegin+key.frame)-c.timeline.begin;
            if (key.frame<=priorDuck || key.frame>len)
                throw RateError("short_keys","配乐避让关键点会重合，请先调整间隔");
            priorDuck=key.frame;
        }
        c.transform.fadeIn=int(fade(c.transform.fadeIn));
        c.transform.fadeOut=int(fade(c.transform.fadeOut));
        remapVisualKeys(c.transform.effects.shapeKeys);
        remapVisualKeys(c.transform.effects.gradeKeys);
        auto& blend=c.transform.transition;
        if (blend.frames && !(blend.frames=convert(blend.frames)))
            throw RateError("short_transition","转场不足一帧");
        const double ratio=double(num)/den;
        auto scaleHandles=[&](auto& k) {
            k.outHandle.du*=ratio;
            k.inHandle.du*=ratio;
        };
        int64_t prior=-1;
        for (auto& key:c.transform.keys) {
            key.frame=convert(key.frame);
            if (key.frame<=prior) throw RateError("short_keys","有关键帧会重合，请先调整间隔");
            prior=key.frame;
            scaleHandles(key);
            for (auto& [name, prop]:key.propCurves) {
                scaleHandles(prop);
                if (prop.gainRangeBegin>=0) prop.gainRangeBegin=convert(prop.gainRangeBegin);
                if (prop.gainRangeEnd>=0) prop.gainRangeEnd=convert(prop.gainRangeEnd);
                if (prop.gainRangeBegin>=0 && prop.gainRangeEnd>=0 && prop.gainRangeBegin>=prop.gainRangeEnd)
                    throw RateError("short_keys","音量范围会重合，请先调整间隔");
            }
        }
        if (c.speed) {
            double prevSrc = -1e18;
            for (auto& sk : c.speed->keys) {
                sk.source *= ratio;
                sk.holdFrames *= ratio;
                scaleHandles(sk);
                if (sk.source <= prevSrc + 1e-6) throw RateError("short_keys","有速度关键帧会重合，请先调整间隔");
                prevSrc = sk.source;
            }
            if (c.speed->fixedDuration > 0) {
                c.speed->fixedDuration=convert(c.speed->fixedDuration);
                if (!c.speed->fixedDuration) throw RateError("short_clip","固定时长不足一帧");
            }
        }
    }
    for (auto& cue:seq.captions) {
        cue.begin=convert(cue.begin);
        cue.end=convert(cue.end);
        if (cue.end<=cue.begin) throw RateError("short_caption","字幕长度不足一帧，请先调整时间");
    }
    std::unordered_set<int64_t> marks;
    for (auto& marker:seq.markers) {
        marker.frame=convert(marker.frame);
        if (!marks.insert(marker.frame).second) throw RateError("short_marker","标记会重合，请先调整标记");
    }
    for (auto& note:seq.notes) {
        note.begin=convert(note.begin);
        note.end=convert(note.end);
        if (note.end<=note.begin) {
            if (note.begin>=INT32_MAX) throw RateError("invalid_range","便签范围换算后超出工程帧数限制");
            note.end=note.begin+1;
        }
    }
    sortNotes(seq.notes);
    if (begin && end) {
        *begin=convert(*begin);
        *end=convert(*end);
        if (*end<=*begin) throw RateError("invalid_range","导出范围不足一帧");
    }
}
} // namespace manduo
