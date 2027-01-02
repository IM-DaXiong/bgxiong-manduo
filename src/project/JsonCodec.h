#pragma once
#include "domain/Commands.h"
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <climits>

namespace manduo {
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Marker,frame,name,id,binding,clipId)
inline void to_json(nlohmann::json& j, const TimelineNote& n) {
    j = {{"id", n.id}, {"begin", n.begin}, {"end", n.end}, {"text", n.text}};
}
inline void from_json(const nlohmann::json& j, TimelineNote& n) {
    if (!j.is_object() || !j.contains("id") || !j.contains("begin") || !j.contains("end") || !j.contains("text"))
        throw std::invalid_argument("invalid_note");
    const auto& id = j.at("id");
    const auto& begin = j.at("begin");
    const auto& end = j.at("end");
    const auto& text = j.at("text");
    if (!id.is_string() || !begin.is_number_integer() || !end.is_number_integer() || !text.is_string())
        throw std::invalid_argument("invalid_note");
    if (begin.is_number_unsigned() || end.is_number_unsigned()) {
        if (begin.is_number_unsigned() && begin.get<uint64_t>() > 2147483647ULL) throw std::invalid_argument("invalid_note");
        if (end.is_number_unsigned() && end.get<uint64_t>() > 2147483647ULL) throw std::invalid_argument("invalid_note");
    }
    TimelineNote out{id.get<std::string>(), begin.get<int64_t>(), end.get<int64_t>(), text.get<std::string>()};
    if (!isStableId(out.id) || !validNoteRange(out.begin, out.end) || out.text.size() > kMaxNoteTextBytes)
        throw std::invalid_argument("invalid_note");
    n = std::move(out);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Cue,begin,end,text,language,font,title,background,visible,size,y,spacing,outline,id,binding,clipId,x,layer,align,role,color,outlineColor,backgroundColor,backgroundRadius)


inline nlohmann::json toJson(const Rational& r) { return {{"num", r.num}, {"den", r.den}}; }
inline Rational rationalFromJson(const nlohmann::json& j) {
    return Rational::reduced(j.at("num").get<int64_t>(), j.at("den").get<int64_t>());
}
inline nlohmann::json toJson(const HalfOpenRange& r) { return {{"begin", r.begin}, {"end", r.end}}; }
inline HalfOpenRange rangeFromJson(const nlohmann::json& j) { return {j.at("begin").get<int64_t>(), j.at("end").get<int64_t>()}; }
inline nlohmann::json toJson(const SourceTime& t) { return {{"pts", t.pts}, {"timeBase", toJson(t.timeBase)}}; }
inline SourceTime sourceTimeFromJson(const nlohmann::json& j) {
    return SourceTime{j.at("pts").get<int64_t>(), rationalFromJson(j.at("timeBase"))};
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(BezierHandle,du,dv)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SpeedKey,source,speed,preset,lastPreset,outHandle,inHandle,holdFrames)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SpeedCurve,keys,durationMode,preservePitch,fixedDuration)
inline void to_json(nlohmann::json& j,const PropertyCurve& p) {
    j={{"curve",p.curve},{"lastPreset",p.lastPreset},{"outHandle",p.outHandle},{"inHandle",p.inHandle}};
    if (p.gainRangeBegin>=0 && p.gainRangeEnd>p.gainRangeBegin) {
        j["gainRangeBegin"]=p.gainRangeBegin;
        j["gainRangeEnd"]=p.gainRangeEnd;
    }
}
inline void from_json(const nlohmann::json& j,PropertyCurve& p) {
    p={j.value("curve",std::string{}),j.value("lastPreset",std::string{}),
       j.value("outHandle",BezierHandle{}),j.value("inHandle",BezierHandle{}),
       j.value("gainRangeBegin",int64_t{-1}),j.value("gainRangeEnd",int64_t{-1})};
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MotionKey,frame,scale,rotationDeg,x,y,opacity,gainDb,easing,curve,lastPreset,outHandle,inHandle,propCurves)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(CutTransition,id,incoming,type,frames,still)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ShapeKey,frame,points)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(GradeKey,frame,cropLeft,cropRight,cropTop,cropBottom,brightness,contrast,saturation,temperature)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(VisualEffects,shape,local,points,shapeKeys,feather,inverted,radius,
    chroma,whiteBalance,tolerance,softness,blend,red,green,blue,luma,cube,cubeSha,strength,gradeKeys)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Transform,scale,rotationDeg,x,y,opacity,anchorX,anchorY,
    cropLeft,cropTop,cropRight,cropBottom,brightness,contrast,saturation,temperature,mirror,flip,fill,
    fadeIn,fadeOut,background,keys,transition,effects)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(NestedRef,id,childId,begin,end,origins)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Adjustment,id,trackId,begin,end,enabled,transform)
inline nlohmann::json toJson(const Transform& t) {return nlohmann::json(t);}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(DuckPoint,frame,db)
inline nlohmann::json toJson(const AudioParams& a) {
    nlohmann::json j={{"gainDb", a.gainDb}, {"fadeInFrames", a.fadeInFrames}, {"fadeOutFrames", a.fadeOutFrames}, {"muted", a.muted},{"pan",a.pan}};
    if (a.audioStreamIndex) j["audioStreamIndex"]=a.audioStreamIndex;
    if (a.channel!="stereo") j["channel"]=a.channel;
    if (!a.duck.empty()) j["duck"]=a.duck;
    return j;
}
inline AudioParams audioFromJson(const nlohmann::json& a) {
    if (a.contains("audioStreamIndex") && (!a.at("audioStreamIndex").is_number_integer() ||
        a.at("audioStreamIndex")<0 || a.at("audioStreamIndex")>INT_MAX))
        throw std::invalid_argument("invalid audioStreamIndex");
    AudioParams p{a.at("gainDb").get<double>(),a.at("fadeInFrames").get<int64_t>(),
                  a.at("fadeOutFrames").get<int64_t>(),a.at("muted").get<bool>(),a.value("pan",0.0),
                  a.value("audioStreamIndex",0),a.value("channel",std::string{"stereo"})};
    if (a.contains("duck")) {
        for (const auto& point:a.at("duck")) if (!point.at("frame").is_number_integer())
            throw std::invalid_argument("invalid duck point frame");
        p.duck=a.at("duck").get<std::vector<DuckPoint>>();
    }
    return p;
}
inline nlohmann::json toJson(const Clip& c) {
    nlohmann::json j = {{"clipId", c.clipId},
                        {"assetVersionId", c.assetVersionId},
                        {"trackId", c.trackId},
                        {"timeline", toJson(c.timeline)},
                        {"sourceStart", toJson(c.sourceStart)},
                        {"sourceEnd", toJson(c.sourceEnd)},
                        {"transform", toJson(c.transform)},
                        {"audio", toJson(c.audio)},
                        {"enabled", c.enabled}};
    if (!c.labelColor.empty()) j["labelColor"]=c.labelColor;
    if (c.groupId) j["groupId"]=*c.groupId;
    if (c.pictureOnly) j["pictureOnly"] = true;
    if (c.linkGroupId) j["linkGroupId"] = *c.linkGroupId;
    if (c.speed) j["speed"] = nlohmann::json(*c.speed);
    return j;
}
inline nlohmann::json toJson(const Track& t) {
    nlohmann::json clips = nlohmann::json::array();
    for (const auto& c : t.clips) clips.push_back(toJson(c));
    return {{"trackId", t.trackId},
            {"kind", t.kind == TrackKind::Video ? "video" : "audio"},
            {"index", t.index},
            {"name",t.name},{"hidden",t.hidden},{"solo",t.solo},{"target",t.target},
            {"locked", t.locked},
            {"muted", t.muted},
            {"gainDb", t.gainDb},{"pan",t.pan},
            {"clips", clips}};
}
inline nlohmann::json toJson(const Sequence& s) {
    nlohmann::json video = nlohmann::json::array();
    nlohmann::json audio = nlohmann::json::array();
    for (const auto& t : s.videoTracks) video.push_back(toJson(t));
    for (const auto& t : s.audioTracks) audio.push_back(toJson(t));
    return {{"sequenceId", s.sequenceId},
            {"frameRate", toJson(s.frameRate)},
            {"width", s.width},
            {"height", s.height},
            {"audioSampleRate", s.audioSampleRate},
            {"audioChannels", s.audioChannels},
            {"masterGainDb",s.masterGainDb},
            {"colorSpace", s.colorSpace},
            {"revision", s.revision},
            {"adjustments",s.adjustments},
            {"name",s.name},{"nested",s.nested},{"captions",s.captions},{"markers",s.markers},{"notes",s.notes},
            {"videoTracks", video},
            {"audioTracks", audio}};
}

inline nlohmann::json changeToJson(const AppliedChange& c) {
    nlohmann::json j = {{"op", c.op}, {"clipId", c.clipId}, {"trackId", c.trackId}};
    if (c.before) j["before"] = toJson(*c.before);
    if (c.after) j["after"] = toJson(*c.after);
    return j;
}

Command commandFromJson(const nlohmann::json& j);
Sequence sequenceFromJson(const nlohmann::json& j);
nlohmann::json commandToJson(const Command& command);
EditBatch batchFromJson(const nlohmann::json& j);

}  // namespace manduo
