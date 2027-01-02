#pragma once
#include "Ids.h"
#include "Curve.h"
#include "Range.h"
#include "VisualEffects.h"
#include <algorithm>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace manduo {

enum class TrackKind { Video, Audio };

struct PropertyCurve {
    std::string curve{};
    std::string lastPreset{};
    BezierHandle outHandle{};
    BezierHandle inHandle{};
    // Inner volume keys refer to the two fixed source frames of their range.
    int64_t gainRangeBegin{-1}, gainRangeEnd{-1};
    friend bool operator==(const PropertyCurve&, const PropertyCurve&) = default;
};

struct MotionKey {
    int64_t frame{};
    double scale{1},rotationDeg{},x{},y{},opacity{1},gainDb{};
    std::string easing{"linear"};
    std::string curve{};
    std::string lastPreset{};
    BezierHandle outHandle{};
    BezierHandle inHandle{};
    std::unordered_map<std::string, PropertyCurve> propCurves{};
    friend bool operator==(const MotionKey&,const MotionKey&)=default;
};

struct CutTransition {
    Id id, incoming;
    std::string type;
    int64_t frames{};
    bool still{};
    friend bool operator==(const CutTransition&,const CutTransition&)=default;
};

struct Transform {
    double scale{1.0};
    double rotationDeg{0.0};
    double x{0.0};
    double y{0.0};
    double opacity{1},anchorX{.5},anchorY{.5};
    double cropLeft{},cropTop{},cropRight{},cropBottom{};
    double brightness{},contrast{1},saturation{1},temperature{};
    bool mirror{},flip{},fill{};
    int fadeIn{},fadeOut{};
    std::string background;
    std::vector<MotionKey> keys;
    CutTransition transition;
    VisualEffects effects;
    std::string blendPreview; // temporary render overlay, never serialized
    friend bool operator==(const Transform&, const Transform&) = default;
};

// Key positions are absolute source times expressed on the project frame grid.
// Retaining both handles through trims and splits preserves the interpolation.
inline MotionKey motionAt(const Transform& t,double frame) {
    if (t.keys.empty()) return {0,t.scale,t.rotationDeg,t.x,t.y,t.opacity};
    auto b=std::upper_bound(t.keys.begin(),t.keys.end(),frame,[](double f,const MotionKey& k){return f<k.frame;});
    if (b==t.keys.begin()) return *b;
    const auto& a=*std::prev(b);
    if (b==t.keys.end()) return a;
    auto evalFactor = [&](const std::string& prop) -> double {
        std::string segCurve = a.curve;
        BezierHandle outH = a.outHandle;
        BezierHandle inH = b->inHandle;
        if (auto itA = a.propCurves.find(prop); itA != a.propCurves.end() && !itA->second.curve.empty()) {
            segCurve = itA->second.curve;
            outH = itA->second.outHandle;
            if (auto itB = b->propCurves.find(prop); itB != b->propCurves.end()) {
                inH = itB->second.inHandle;
            }
        }
        if (segCurve.empty()) {
            if (a.easing == "hold") return 0.0;
            double u = (frame - a.frame) / double(b->frame - a.frame);
            if (a.easing == "smooth") u = u * u * (3 - 2 * u);
            return u;
        }
        if (segCurve == "hold") return 0.0;
        const double du = double(b->frame - a.frame);
        if (segCurve == "linear" || du <= 1e-12) {
            return (du <= 1e-12) ? 0.0 : (frame - a.frame) / du;
        }
        if (segCurve != "custom") {
            computePresetHandles(du, 1.0, segCurve, outH, inH);
        }
        const double x1 = a.frame + std::clamp(outH.du, 0.0, du);
        const double y1 = outH.dv;
        const double x2 = b->frame + std::clamp(inH.du, -du, 0.0);
        const double y2 = 1.0 + inH.dv;
        return evalCubicBezierAtX(double(a.frame), 0.0, x1, y1, x2, y2, double(b->frame), 1.0, frame).y;
    };
    auto lerpF = [](double x, double y, double f) { return x + (y - x) * f; };
    const double uScale = evalFactor("scale");
    const double uPos   = evalFactor("position");
    const double uRot   = evalFactor("rotation");
    const double uOp    = evalFactor("opacity");
    const double uVol   = evalFactor("volume");
    return {a.frame,
            lerpF(a.scale, b->scale, uScale),
            lerpF(a.rotationDeg, b->rotationDeg, uRot),
            lerpF(a.x, b->x, uPos),
            lerpF(a.y, b->y, uPos),
            lerpF(a.opacity, b->opacity, uOp),
            lerpF(a.gainDb, b->gainDb, uVol)};
}

struct DuckPoint {
    int64_t frame{};
    double db{};
    friend bool operator==(const DuckPoint&,const DuckPoint&)=default;
};

inline double duckDbAt(const std::vector<DuckPoint>& points,double frame) {
    if (points.empty()) return 0;
    auto it=std::upper_bound(points.begin(),points.end(),frame,
        [](double t,const DuckPoint& p){return t<p.frame;});
    if (it==points.begin()) return it->db;
    const auto& a=*(it-1);
    if (it==points.end()) return a.db;
    return a.db+(it->db-a.db)*(frame-a.frame)/(it->frame-a.frame);
}

inline void trimDuck(std::vector<DuckPoint>& points,int64_t offset,int64_t duration) {
    if (points.empty()) return;
    std::vector<DuckPoint> keep{{0,duckDbAt(points,double(offset))}};
    for (const auto& p:points) if (p.frame>offset && p.frame<offset+duration)
        keep.push_back({p.frame-offset,p.db});
    keep.push_back({duration,duckDbAt(points,double(offset+duration))});
    points=std::move(keep);
}

struct AudioParams {
    double gainDb{0.0};
    int64_t fadeInFrames{0};
    int64_t fadeOutFrames{0};
    bool muted{false};
    double pan{};
    int audioStreamIndex{0};
    std::string channel{"stereo"};
    std::vector<DuckPoint> duck;
    friend bool operator==(const AudioParams&, const AudioParams&) = default;
};

inline bool isClipLabelColor(const std::string& value) {
    return value.empty() || value=="red" || value=="orange" || value=="yellow" ||
           value=="green" || value=="teal" || value=="blue" || value=="purple" || value=="pink";
}

struct Clip {
    Id clipId;
    Id assetVersionId;
    Id trackId;
    HalfOpenRange timeline;          // project frames, half-open
    SourceTime sourceStart;
    SourceTime sourceEnd;            // exclusive source end in the same time base
    Transform transform{};
    AudioParams audio{};
    std::optional<Id> linkGroupId;
    bool enabled{true};
    bool pictureOnly{false};
    std::optional<Id> groupId;
    std::optional<SpeedCurve> speed;
    std::string labelColor;  // Timeline metadata only. Empty uses the track default.
    friend bool operator==(const Clip&, const Clip&) = default;
};

struct Track {
    Id trackId;
    TrackKind kind{TrackKind::Video};
    int index{0};  // video: 0 is the base layer
    bool locked{false};
    bool muted{false};
    double gainDb{0.0};
    std::vector<Clip> clips;
    std::string name;
    bool hidden{},solo{},target{};
    double pan{};
    friend bool operator==(const Track&, const Track&) = default;
};

struct Marker {
    int64_t frame{};
    std::string name;
    Id id;
    std::string binding{"timeline"};
    Id clipId;
};

struct Cue {
    int64_t begin{},end{};
    std::string text,language{"zh"},font;
    bool title{},background{true},visible{true};
    int size{52},y{88},spacing{},outline{2};
    Id id;
    std::string binding{"timeline"};
    Id clipId;
    int x{50}, layer{};
    std::string align{"center"}, role{"subtitle"};
    std::string color{"#FFFFFF"}, outlineColor{"#000000"}, backgroundColor{"#A2000000"};
    int backgroundRadius{0};
    bool isSubtitle() const { return !title && (role.empty() || role=="subtitle"); }
    friend bool operator==(const Cue&,const Cue&)=default;
};

struct Adjustment {
    Id id,trackId;
    int64_t begin{},end{};
    bool enabled{true};
    Transform transform;
    bool operator==(const Adjustment&) const=default;
};
struct NestedRef {
    Id id,childId;
    int64_t begin{},end{};
    // Child track -> parent lane, only for extracted selections.
    std::vector<std::pair<Id,Id>> origins;
    bool operator==(const NestedRef&) const=default;
};
struct TimelineNote {
    Id id;
    int64_t begin{};
    int64_t end{};
    std::string text;
    friend bool operator==(const TimelineNote&, const TimelineNote&) = default;
};
inline void sortNotes(std::vector<TimelineNote>& notes) {
    std::sort(notes.begin(), notes.end(), [](const TimelineNote& a, const TimelineNote& b) {
        return std::tie(a.begin, a.end, a.id) < std::tie(b.begin, b.end, b.id);
    });
}
inline bool validNoteRange(int64_t begin, int64_t end) {
    return begin >= 0 && begin < end && end <= 2147483647LL;
}
inline constexpr size_t kMaxNoteTextBytes = 262144;
struct Sequence {
    Id sequenceId;
    Rational frameRate{24, 1};
    int width{1920};
    int height{1080};
    int audioSampleRate{48000};
    int audioChannels{2};
    double masterGainDb{};
    std::string colorSpace{"Rec.709"};
    std::vector<Track> videoTracks;
    std::vector<Track> audioTracks;
    int64_t revision{0};
    std::vector<Cue> captions;
    std::vector<Adjustment> adjustments;
    std::vector<Marker> markers;
    std::vector<TimelineNote> notes;
    std::string name;
    std::vector<NestedRef> nested;
};

struct TimelineSnapshot {
    Id projectId;
    Sequence sequence;
};

inline Track* findTrack(Sequence& seq, const Id& trackId) {
    for (auto& t : seq.videoTracks)
        if (t.trackId == trackId) return &t;
    for (auto& t : seq.audioTracks)
        if (t.trackId == trackId) return &t;
    return nullptr;
}

inline const Track* findTrack(const Sequence& seq, const Id& trackId) {
    return findTrack(const_cast<Sequence&>(seq), trackId);
}

inline Clip* findClip(Sequence& seq, const Id& clipId) {
    auto search = [&](std::vector<Track>& tracks) -> Clip* {
        for (auto& t : tracks)
            for (auto& c : t.clips)
                if (c.clipId == clipId) return &c;
        return nullptr;
    };
    if (auto* c = search(seq.videoTracks)) return c;
    return search(seq.audioTracks);
}

inline const Clip* findClip(const Sequence& seq, const Id& clipId) {
    return findClip(const_cast<Sequence&>(seq), clipId);
}

inline void sortClips(Track& track) {
    std::sort(track.clips.begin(), track.clips.end(),
              [](const Clip& a, const Clip& b) { return a.timeline.begin < b.timeline.begin; });
}

inline bool hasCollision(const Track& track, const HalfOpenRange& range, const Id& exceptClip = {}) {
    for (const auto& c : track.clips) {
        if (!exceptClip.empty() && c.clipId == exceptClip) continue;
        if (c.timeline.overlaps(range)) return true;
    }
    return false;
}

}  // namespace manduo
