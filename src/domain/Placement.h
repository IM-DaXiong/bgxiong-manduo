#pragma once
#include "Commands.h"
#include <set>

namespace manduo {
// Clip intervals are sorted and disjoint. Dragging near the end of a long
// cut must not scan its entire history on each pointer move.
inline auto firstDropClip(const Track& track, HalfOpenRange range) {
    return std::upper_bound(track.clips.begin(),track.clips.end(),range.begin,
        [](auto frame,const auto& clip){ return frame<clip.timeline.end; });
}

// Explicit overwrite and pointer placement share the same boundaries. Split at the far edge first so
// both tracks keep matching right-hand links, speed curves and source clocks.
inline void clearDropRange(std::vector<Command>& ops, const Track& track,
                           HalfOpenRange range, const Id& prefix, const Clip* moving=nullptr) {
    for (auto it=firstDropClip(track,range);it!=track.clips.end() && it->timeline.begin<range.end;++it) {
        const auto& old=*it;
        if (moving && (old.clipId==moving->clipId ||
            (moving->linkGroupId && old.linkGroupId==moving->linkGroupId))) continue;
        auto freshId=[&](int64_t edge) { return prefix+"-cut-"+std::to_string(edge)+"-"+old.clipId; };
        if (old.timeline.end > range.end)
            ops.emplace_back(SplitClip{old.clipId,range.end,freshId(range.end)});
        auto removed=old.clipId;
        if (old.timeline.begin < range.begin) {
            removed=freshId(range.begin);
            ops.emplace_back(SplitClip{old.clipId,range.begin,removed});
        }
        ops.emplace_back(DeleteClip{removed});
    }
}

// On an implicit audio destination, protect unrelated dialogue and music.
// Match the old picture's sound before considering an empty track.
inline const Track* dropPartner(const Sequence& seq, const Track& video,
                                       HalfOpenRange range) {
    std::set<Id> links;
    for (auto it=firstDropClip(video,range);it!=video.clips.end() && it->timeline.begin<range.end;++it)
        if (it->linkGroupId) links.insert(*it->linkGroupId);
    const bool targeted=std::any_of(seq.audioTracks.begin(),seq.audioTracks.end(),[](const auto& a){return a.target;});
    const Track *free=nullptr, *paired=nullptr;
    for (const auto& a:seq.audioTracks) {
        bool matching=false, other=false;
        for (auto it=firstDropClip(a,range);it!=a.clips.end() && it->timeline.begin<range.end;++it) {
            if (it->linkGroupId && links.contains(*it->linkGroupId)) matching=true;
            else other=true;
        }
        const bool usable=!a.locked && !a.muted && !a.hidden && (!targeted || a.target);
        if (matching) {
            if (paired || !usable || other) return nullptr;
            paired=&a;
        } else if (!free && usable && !other) free=&a;
    }
    return paired ? paired : free;
}

} // namespace manduo
