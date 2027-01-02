#pragma once
#include "PlayheadRipple.h"
#include <map>
#include <stdexcept>

namespace manduo {

// A time span is removable only if every selected recording playing there
// classified it as silence, including its head/tail protection margins.
inline std::vector<HalfOpenRange> commonSilenceRanges(const std::vector<Clip>& clips,
        const std::vector<std::vector<HalfOpenRange>>& quiet) {
    if (clips.size()!=quiet.size()) throw std::invalid_argument("静音数据与选区不一致");
    struct Event { int active{}, silent{}; };
    std::map<int64_t,Event> edges;
    for (size_t i=0;i<clips.size();++i) {
        const auto region=clips[i].timeline;
        ++edges[region.begin].active;
        --edges[region.end].active;
        auto last=region.begin;
        for (const auto& span:quiet[i]) {
            if (span.begin<last || span.begin>=span.end || span.end>region.end)
                throw std::invalid_argument("静音区间超出选定片段");
            ++edges[span.begin].silent;
            --edges[span.end].silent;
            last=span.end;
        }
    }
    int active=0,silent=0;
    int64_t prev=0;
    std::vector<HalfOpenRange> cuts;
    for (const auto& [at,delta]:edges) {
        if (active && active==silent) {
            if (!cuts.empty() && cuts.back().end==prev) cuts.back().end=at;
            else cuts.push_back({prev,at});
        }
        prev=at;
        active+=delta.active;
        silent+=delta.silent;
    }
    return cuts;
}

// "selected" already includes the transitive group/link closure. Use a scoped
// extract for an independent soundtrack, preserving ordinary linked A/V edits.
inline PlayheadRipple planRippleDelete(const Sequence& seq, const std::vector<Clip>& selected,
                                        const Id& prefix,
                                        const std::vector<HalfOpenRange>* silence=nullptr) {
    PlayheadRipple plan;
    auto reject=[](std::string why) { PlayheadRipple p; p.error=std::move(why); return p; };
    std::unordered_set<Id> audio, chosen;
    std::vector<int64_t> edges;
    for (const auto& t:seq.audioTracks) audio.insert(t.trackId);
    bool independent=false;
    for (const auto& c:selected) {
        independent|=audio.contains(c.trackId) && !c.linkGroupId;
        chosen.insert(c.clipId);
        edges.push_back(c.timeline.begin);
        edges.push_back(c.timeline.end);
    }
    if (!silence && !independent) {
        // Keep the existing clip-local behavior and annotation folding.
        auto clips=selected;
        std::sort(clips.begin(),clips.end(),[](const auto& a,const auto& b) {
            return a.timeline.begin>b.timeline.begin;
        });
        for (const auto& c:clips) plan.ops.emplace_back(RippleDeleteClip{c.clipId});
        return plan;
    }

    // Partition overlapping selections into disjoint ranges. Work from right
    // to left so every boundary stays in the original project coordinates.
    std::sort(edges.begin(),edges.end());
    edges.erase(std::unique(edges.begin(),edges.end()),edges.end());
    const size_t count=silence ? silence->size() : (edges.empty()?0:edges.size()-1);
    for (size_t i=count;i>0;--i) {
        const auto cut=silence ? (*silence)[i-1] : HalfOpenRange{edges[i-1],edges[i]};
        std::unordered_set<Id> scope, links;
        // Silence stripping shifts all selected tracks together. A later
        // selection on another track must stay aligned to its picture.
        bool picture=silence!=nullptr;
        for (const auto& c:selected) if (silence || c.timeline.contains(cut.begin)) {
            scope.insert(c.trackId);
            picture|=audio.contains(c.trackId) && !c.linkGroupId;
        }
        if (scope.empty()) continue;
        for (const auto& t:seq.videoTracks) {
            if (picture) scope.insert(t.trackId);
            if (!scope.contains(t.trackId)) continue;
            for (const auto& c:t.clips) if (c.timeline.end>cut.begin && c.linkGroupId)
                links.insert(*c.linkGroupId);
        }
        // A later linked picture also moves. Its audio must move with it.
        for (const auto& t:seq.audioTracks) for (const auto& c:t.clips)
            if (c.timeline.end>cut.begin && c.linkGroupId && links.contains(*c.linkGroupId))
                scope.insert(t.trackId);

        std::vector<Id> tracks;
        for (const auto* rows:{&seq.videoTracks,&seq.audioTracks}) for (const auto& t:*rows) {
            if (!scope.contains(t.trackId)) continue;
            tracks.push_back(t.trackId);
            const auto& name=t.name.empty()?t.trackId:t.name;
            if (t.locked && std::any_of(seq.adjustments.begin(),seq.adjustments.end(),
                    [&](const auto& a){return a.trackId==t.trackId && a.end>cut.begin;}))
                return reject("请先解锁轨道 "+name);
            for (const auto& c:t.clips) {
                if (c.timeline.end<=cut.begin) continue;
                if (t.locked) return reject("请先解锁轨道 "+name);
                if (t.kind==TrackKind::Audio && c.timeline.begin<cut.end && !chosen.contains(c.clipId)
                    && !(c.linkGroupId && links.contains(*c.linkGroupId)))
                    return reject("波纹删除会切到未选音频，请先调整轨道 "+name);
            }
        }
        if (!plan.ops.empty()) {
            auto& next=std::get<SpliceRange>(plan.ops.back());
            if (next.timeline.begin==cut.end && next.tracks==tracks) {
                next.timeline.begin=cut.begin;
                continue;
            }
        }
        plan.ops.emplace_back(SpliceRange{cut,std::move(tracks),prefix+"-"+std::to_string(i)});
    }
    return plan;
}

} // namespace manduo
