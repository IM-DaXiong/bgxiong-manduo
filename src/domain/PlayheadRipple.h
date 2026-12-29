#pragma once
#include "CommandApply.h"
#include "ClipEdge.h"
#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace manduo {

struct PlayheadRipple {
    std::vector<Command> ops;
    std::string error;
    bool confirm{};
    int captions{}, markers{};
};

// Compose existing commands so preview, commit and undo operate on the same batch.
inline PlayheadRipple planRipple(const Sequence& seq, int64_t frame, bool left,
                                const std::unordered_set<Id>& selected, const Id& prefix) {
    PlayheadRipple plan;
    auto reject=[](std::string why) {PlayheadRipple p; p.error=std::move(why); return p;};
    std::vector<const Clip*> all, chosen, targets;
    int targeted=0;
    std::unordered_set<Id> clipIds, linkIds, groupIds;
    for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks}) for (const auto& t:*tracks) {
        targeted+=t.target;
        for (const auto& c:t.clips) {
            clipIds.insert(c.clipId);
            if (c.linkGroupId) linkIds.insert(*c.linkGroupId);
            if (c.groupId) groupIds.insert(*c.groupId);
            if (!c.timeline.contains(frame)) continue;
            all.push_back(&c);
            if (selected.contains(c.clipId)) chosen.push_back(&c);
            if (t.target) targets.push_back(&c);
        }
    }
    if (chosen.empty() && targeted>1 && targets.size()!=size_t(targeted))
        return reject("请选择一个要修剪的片段或一条目标轨");
    const auto& eligible=!chosen.empty()?chosen:targeted?targets:all;
    if (eligible.empty()) return reject("请把播放头移到目标片段内");
    const auto& focus=*eligible.front();
    auto linked=[&](const Clip& c) {return c.clipId==focus.clipId ||
        (c.linkGroupId && c.linkGroupId==focus.linkGroupId && c.timeline==focus.timeline);};
    for (auto c:eligible) if (!linked(*c)) return reject("请选择一个要修剪的片段");
    if (frame<=focus.timeline.begin) return reject("播放头已在剪辑点");
    const auto a=left?focus.timeline.begin:frame, b=left?frame:focus.timeline.end;
    const HalfOpenRange cut{a,b};
    if (!isStableId(prefix)) return reject("剪辑标识无效，请重新预演");
    plan.ops.emplace_back(SpliceRange{cut,{},prefix});
    // A group can move intact, remain intact, or be cut at matching boundaries.
    // Include peers outside the cut, even on tracks with no other affected clips.
    std::unordered_map<Id,HalfOpenRange> links, groups;
    auto aligned=[&](auto& seen,const std::optional<Id>& id,HalfOpenRange range) {
        if (!id) return true;
        if (range.end<=a) range={a,a};
        else if (range.begin>=b) range={b,b};
        return seen.try_emplace(*id,range).first->second==range;
    };
    for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks}) for (const auto& t:*tracks)
        for (const auto& c:t.clips) {
            const auto& name=t.name.empty()?t.trackId:t.name;
            if (!aligned(links,c.linkGroupId,c.timeline))
                return reject("请先对齐或解除链接片段，轨道 "+name);
            if (!aligned(groups,c.groupId,c.timeline))
                return reject("请先对齐片段或取消分组，轨道 "+name);
            if (c.timeline.end<=a) continue;
            if (t.locked) return reject("请先解锁轨道 "+name);
            if (c.timeline.begin>=b) continue;
            if (!linked(c)) plan.confirm=true;
            const bool first=c.timeline.begin<a, last=c.timeline.end>b;
            const auto rightId=first && last?prefix+"-"+c.clipId:c.clipId;
            if (first && last) {
                const auto splitId=[&](const std::optional<Id>& id)->std::optional<Id> {
                    if (!id) return {};
                    return prefix+"-"+*id;
                };
                const auto link=splitId(c.linkGroupId), group=splitId(c.groupId);
                if (clipIds.contains(rightId) || (link && linkIds.contains(*link)) ||
                    (group && groupIds.contains(*group)))
                    return reject("切分标识已存在，请重新预演，轨道 "+name);
            }
            // The splice command slices the curve and envelopes exactly once.
            auto boundary=[&](int64_t pos) {
                const auto edge=sourceEdge(c,pos-c.timeline.begin,seq.frameRate);
                return c.sourceStart.pts>=0 && c.sourceStart.timeBase==c.sourceEnd.timeBase &&
                    edge.pts>c.sourceStart.pts && edge.pts<c.sourceEnd.pts;
            };
            try {
                if ((first && !boundary(a)) || (last && !boundary(b)))
                    return reject("请调整剪点，源时间无法对齐，轨道 "+name);
            } catch (const std::exception&) {
                return reject("请检查素材时间基，轨道 "+name);
            }
        }
    // SpliceRange maps once, including bound objects. Preview counts only.
    for (const auto& c:seq.captions) if (c.binding!="fixed" && c.end>a) {
        ++plan.captions;
        if (c.begin<b) plan.confirm=true;
    }
    for (const auto& m:seq.markers) if (m.binding!="fixed" && m.frame>=a) {
        ++plan.markers;
        if (m.frame<b) plan.confirm=true;
    }
    return plan;
}
} // namespace manduo
