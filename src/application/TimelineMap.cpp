#include "TimelineMap.h"
#include "domain/SpeedMap.h"

#include <algorithm>
#include <charconv>
#include <numeric>
#include <stdexcept>
#include <string_view>

namespace manduo::application {
namespace {

using Json = nlohmann::json;

Json failure(const std::string& code, const std::string& message) {
    return {{"ok",false},{"error",{{"code",code},{"message",message}}}};
}

// Keep decimal text exact all the way to the final frame floor. A double
// converted to ticks first can move a point from one side of a cut to the other.
int64_t digits(std::string_view s) {
    if (s.empty() || s.front() < '0' || s.front() > '9')
        throw std::invalid_argument("Expected decimal digits");
    int64_t value{};
    const auto [ptr, ec] = std::from_chars(s.data(), s.data()+s.size(), value);
    if (ec == std::errc::result_out_of_range) throw std::overflow_error("Seconds out of range");
    if (ec != std::errc{} || ptr != s.data()+s.size()) throw std::invalid_argument("Invalid seconds");
    return value;
}

Rational parseSeconds(std::string s) {
    const int sign = s.starts_with('-') ? -1 : 1;
    if (s.starts_with('-') || s.starts_with('+')) s.erase(0,1);
    if (auto slash = s.find('/'); slash != std::string::npos)
        return Rational::reduced(sign * digits(s.substr(0,slash)), digits(s.substr(slash+1)));

    int64_t exponent = 0;
    if (auto e = s.find_first_of("eE"); e != std::string::npos) {
        std::string_view power(s);
        power.remove_prefix(e+1);
        const bool negative = power.starts_with('-');
        if (negative || power.starts_with('+')) power.remove_prefix(1);
        exponent = digits(power);
        if (exponent > 10000) throw std::overflow_error("Seconds exponent out of range");
        if (negative) exponent = -exponent;
        s.resize(e);
    }
    if (auto dot = s.find('.'); dot != std::string::npos) {
        exponent -= static_cast<int64_t>(s.size()-dot-1);
        s.erase(dot,1);
    }
    while (s.size()>1 && s.back()=='0') {
        s.pop_back();
        ++exponent;
    }
    int64_t n = digits(s), d = 1;
    if (n == 0) return {0,1};
    while (exponent > 0) { n = mulDivChecked(n,10,1,false); --exponent; }
    while (exponent < 0) {
        const auto cancel = std::gcd(n, int64_t{10});
        n /= cancel;
        d = mulDivChecked(d,10/cancel,1,false);
        ++exponent;
    }
    return {sign*n,d};
}

// Rational's ordinary comparison cross-multiplies two int64 values. Compare
// continued fractions instead, including high-precision decimal timestamps.
bool earlier(Rational x, Rational y) {
    if ((x.num < 0) != (y.num < 0)) return x.num < 0;
    bool reverse = x.num < 0;
    if (reverse) { x.num = -x.num; y.num = -y.num; }
    for (;;) {
        const int64_t qx=x.num/x.den, qy=y.num/y.den;
        if (qx != qy) return reverse ? qx>qy : qx<qy;
        const int64_t rx=x.num%x.den, ry=y.num%y.den;
        if (!rx || !ry) return reverse ? rx>ry : rx<ry;
        x={x.den,rx};
        y={y.den,ry};
        reverse=!reverse;
    }
}

Rational secondsFor(int64_t ticks, Rational timeBase) {
    if (timeBase.num<=0 || timeBase.den<=0 || ticks==std::numeric_limits<int64_t>::min())
        throw std::invalid_argument("Invalid time base or timestamp");
    timeBase = timeBase.reduced();
    const auto g=std::gcd(ticks,timeBase.den);
    return {mulDivChecked(ticks/g,timeBase.num,1,false),timeBase.den/g};
}

std::string fractionText(Rational value) {
    return value.den == 1 ? std::to_string(value.num) : value.toString();
}

int64_t frameOffset(Rational delta, Rational span, int64_t frames) {
    const auto a = std::gcd(delta.num,span.num), b = std::gcd(span.den,delta.den);
    const auto numerator = mulDivChecked(delta.num/a,span.den/b,1,false);
    const auto denominator = mulDivChecked(delta.den/b,span.num/a,1,false);
    return mulDivChecked(numerator,frames,denominator,false);
}

struct Point {
    Rational time;
    size_t index;
};

}  // namespace

nlohmann::json timelineMapSchema() {
    return Json::parse(R"({
        "type":"object","additionalProperties":false,"required":["trackId"],
        "properties":{
          "sequenceId":{"type":"string"},
          "trackId":{"type":"string","minLength":1},
          "assetVersionId":{"type":"string","minLength":1,"description":"Required with points. Times are relative to this source asset."},
          "includeGroups":{"type":"boolean","default":true,"description":"Set false to omit the clip list while retaining counts, gaps, overlaps and hits."},
          "points":{"type":"array","description":"Source seconds as numbers, decimal or fractional strings (e.g. 1001/30000), or objects with seconds and optional id. Returns frames for every occurrence in input order.",
            "items":{"oneOf":[{"type":"number"},{"type":"string"},{"type":"object","required":["seconds"],"properties":{"id":{},"seconds":{"oneOf":[{"type":"number"},{"type":"string"}]}}}]}}
        }
    })");
}

nlohmann::json mapTimeline(const Sequence& seq, const Json& args) {
    try {
        const auto trackId = args.at("trackId").get<std::string>();
        const auto* track = findTrack(seq,trackId);
        if (!track) return failure("TRACK_NOT_FOUND", "Unknown track: "+trackId);
        const auto asset = args.value("assetVersionId",std::string{});
        const bool includeGroups = args.value("includeGroups",true);
        if (args.contains("points") && (asset.empty() || !args.at("points").is_array()))
            return failure("INVALID_ARGUMENTS","An array of points requires assetVersionId");

        std::vector<const Clip*> clips;
        bool found = false;
        for (const Clip& c : track->clips) {
            if (c.assetVersionId == asset) found = true;
            if (c.enabled) clips.push_back(&c);
        }
        if (!asset.empty() && !found)
            return failure("ASSET_NOT_ON_TRACK","No "+asset+" on track "+trackId);
        std::stable_sort(clips.begin(),clips.end(),[](auto* a,auto* b){
            return a->timeline.begin < b->timeline.begin;
        });

        Json result = {{"ok",true},{"sequenceId",seq.sequenceId},{"revision",seq.revision},
                       {"trackId",trackId},{"muted",track->muted},{"hidden",track->hidden},
                       {"frameRate",{{"num",seq.frameRate.num},{"den",seq.frameRate.den}}},
                       {"gaps",Json::array()},{"overlaps",Json::array()},{"clipCount",clips.size()}};
        if (includeGroups) result["groups"] = Json::array();
        std::vector<Point> index;
        Json hits = Json::array();
        if (args.contains("points")) {
            for (const auto& item : args.at("points")) {
                const auto& value = item.is_object() ? item.at("seconds") : item;
                if (!value.is_string() && !value.is_number())
                    return failure("INVALID_ARGUMENTS","Expected numeric or fractional seconds");
                index.push_back({parseSeconds(value.is_string()?value.get<std::string>():value.dump()),hits.size()});
                hits.push_back({{"id",item.contains("id")?item.at("id"):Json(hits.size())},
                                {"seconds",value},{"frames",Json::array()}});
            }
            std::sort(index.begin(),index.end(),[](const Point& x,const Point& y){
                return earlier(x.time,y.time);
            });
        }

        const Clip* previous = nullptr;
        size_t groupCount = 0;
        int64_t frontier = 0;
        for (const auto* c : clips) {
            if (c->speed) return failure("SPEED_CURVE_UNSUPPORTED","Cannot linearly map speed curve: "+c->clipId);
            const auto [begin,end] = c->timeline;
            const Rational start = secondsFor(c->sourceStart.pts,c->sourceStart.timeBase);
            const Rational stop = secondsFor(c->sourceEnd.pts,c->sourceEnd.timeBase);
            if (begin<0 || begin>=end || !earlier(start,stop))
                return failure("INVALID_INTERVAL","Invalid interval: "+c->clipId);
            if (begin>frontier) result["gaps"].push_back({frontier,begin});
            if (begin<frontier) result["overlaps"].push_back({begin,std::min(end,frontier)});
            frontier = std::max(frontier,end);
            if (!previous || previous->assetVersionId!=c->assetVersionId || previous->timeline.end!=begin) {
                ++groupCount;
                if (includeGroups) result["groups"].push_back({{"assetVersionId",c->assetVersionId},
                                                               {"begin",begin},{"clips",Json::array()}});
            }
            previous = c;
            if (includeGroups) {
                auto& group = result["groups"].back();
                group["end"] = end;
                group["clips"].push_back({{"clipId",c->clipId},{"begin",begin},{"end",end},
                                          {"sourceSeconds",{fractionText(start),fractionText(stop)}}});
            }

            if (includeGroups && !c->labelColor.empty())
                result["groups"].back()["clips"].back()["labelColor"]=c->labelColor;

            // Do not interpolate over a whole group. Adjacent pieces can be
            // separated in source time or repeat the same words multiple times.
            if (asset!=c->assetVersionId || index.empty()) continue;
            auto it = std::lower_bound(index.begin(),index.end(),start,
                [](const Point& point,Rational time){return earlier(point.time,time);});
            const Rational negativeStart{-start.num,start.den};
            const auto span = addRationals(stop,negativeStart);
            for (;it!=index.end() && earlier(it->time,stop);++it) {
                const auto delta = addRationals(it->time,negativeStart);
                hits[it->index]["frames"].push_back(begin+frameOffset(delta,span,end-begin));
            }
        }
        for (auto& hit : hits) std::sort(hit["frames"].begin(),hit["frames"].end());
        if (args.contains("points")) result["points"] = std::move(hits);
        result["groupCount"] = groupCount;
        result["endFrame"] = frontier;
        result["endSeconds"] = fractionText(secondsFor(frontier,{seq.frameRate.den,seq.frameRate.num}));
        return result;
    } catch (const std::overflow_error& e) {
        return failure("TIME_OVERFLOW",e.what());
    } catch (const std::invalid_argument& e) {
        return failure("INVALID_ARGUMENTS",e.what());
    } catch (const Json::exception& e) {
        return failure("INVALID_ARGUMENTS",e.what());
    }
}

std::pair<double,double> sourceFramesInRange(const Clip& clip, int64_t begin, int64_t end, const Rational& fps) {
    const auto frame=[&](const SourceTime& p){return ticksToProjectFrameDouble(p.pts,p.timeBase,fps);};
    const auto u0=frame(clip.sourceStart), u1=frame(clip.sourceEnd);
    SpeedMap map(clip.speed,u0,u1);
    const auto a=std::max(u0,map.sourceAtTimeline(double(begin-clip.timeline.begin)));
    const auto b=std::min(u1,map.sourceAtTimeline(double(end-clip.timeline.begin)));
    return {a,b};
}

}  // namespace manduo::application
