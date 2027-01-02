#include <functional>
#include <cmath>
#include "SequenceGraph.h"
#include "project/ProjectStore.h"
#include "domain/RateMap.h"
#include <unordered_set>

namespace manduo::application {
void freshIds(Sequence& seq,const Id& key) {
    std::unordered_map<Id,Id> ids;
    auto id=[&](const char* kind,Id& old) {
        if (old.empty()) return;
        const auto tag=kind+old;
        old=ids.try_emplace(tag,key+"-"+kind+std::to_string(ids.size()+1)).first->second;
    };
    for (auto* lanes:{&seq.videoTracks,&seq.audioTracks}) for (auto& track:*lanes) {
        if (track.name.empty()) track.name=track.trackId;
        id("t",track.trackId);
        for (auto& c:track.clips) {
            c.trackId=track.trackId;
            id("c",c.clipId);
            if (c.groupId) id("g",*c.groupId);
            if (c.linkGroupId) id("l",*c.linkGroupId);
            id("x",c.transform.transition.id);
            id("c",c.transform.transition.incoming);
        }
    }
    for (auto& cue:seq.captions) {id("s",cue.id);id("c",cue.clipId);}
    for (auto& m:seq.markers) {id("m",m.id);id("c",m.clipId);}
    for (auto& n:seq.notes) id("note",n.id);
    sortNotes(seq.notes);
    for (auto& a:seq.adjustments) {id("a",a.id);id("t",a.trackId);}
    for (auto& r:seq.nested) {
        id("n",r.id);
        for (auto& origin:r.origins) id("t",origin.second);
    }
}

int64_t sequenceEnd(const Sequence& seq) {
    int64_t end=0;
    for (auto* lanes:{&seq.videoTracks,&seq.audioTracks}) for (auto& track:*lanes)
        for (auto& c:track.clips) end=std::max(end,c.timeline.end);
    for (auto& ref:seq.nested) end=std::max(end,ref.end);
    return end;
}
// Compound edits move a closed set of linked clips. Absolute source positions,
// automation and media references stay intact when their timeline origin moves.
Sequence extractSelection(Sequence& parent,const std::vector<Id>& selected,const Id& childId) {
    std::unordered_set<Id> ids(selected.begin(),selected.end());
    if (ids.empty()) throw std::runtime_error("请先选择片段");
    for (const auto& id:ids) if (!findClip(parent,id)) throw std::runtime_error("所选片段已更改");
    std::unordered_set<Id> links,groups;
    bool grew;
    do {
        grew=false;
        for (auto* lanes:{&parent.videoTracks,&parent.audioTracks}) for (auto& t:*lanes) for (auto& c:t.clips) {
            const auto& in=c.transform.transition.incoming;
            if (!ids.contains(c.clipId) && !(c.linkGroupId && links.contains(*c.linkGroupId)) &&
                !(c.groupId && groups.contains(*c.groupId)) && (in.empty() || !ids.contains(in))) continue;
            if (t.locked) throw std::runtime_error("请先解锁关联轨道");
            grew|=ids.insert(c.clipId).second;
            if (!in.empty()) grew|=ids.insert(in).second;
            if (c.linkGroupId) grew|=links.insert(*c.linkGroupId).second;
            if (c.groupId) grew|=groups.insert(*c.groupId).second;
        }
    } while (grew);
    auto child=parent;
    child.nested.clear();child.adjustments.clear();child.notes.clear();child.masterGainDb=0;
    int64_t start=INT64_MAX,end=0;
    for (auto* lanes:{&child.videoTracks,&child.audioTracks}) for (auto& track:*lanes) {
        std::erase_if(track.clips,[&](auto& c){return !ids.contains(c.clipId);});
        for (auto& c:track.clips) {start=std::min(start,c.timeline.begin);end=std::max(end,c.timeline.end);}
    }
    for (auto* lanes:{&child.videoTracks,&child.audioTracks}) for (auto& track:*lanes)
        for (auto& c:track.clips) {c.timeline.begin-=start;c.timeline.end-=start;}
    for (auto* lanes:{&parent.videoTracks,&parent.audioTracks}) for (auto& track:*lanes)
        std::erase_if(track.clips,[&](auto& c){return ids.contains(c.clipId);});
    auto follow=[&](const auto& cue){return ids.contains(cue.clipId);};
    std::erase_if(child.captions,[&](auto& c){return !follow(c);});
    std::erase_if(child.markers,[&](auto& c){return !follow(c);});
    std::erase_if(parent.captions,follow);std::erase_if(parent.markers,follow);
    for (auto& c:child.captions) {
        if (c.begin<start || c.end>end) throw std::runtime_error("随片字幕超出所选范围，请先调整字幕边界");
        c.begin-=start;c.end-=start;
    }
    for (auto& m:child.markers) m.frame-=start;
    parent.nested.push_back({childId+"-ref",childId,start,end});
    return child;
}

void appendChild(Sequence& parent,Sequence child,const NestedRef& ref) {
    convertRate(child,parent.frameRate);
    if (ref.begin<0 || ref.begin>INT32_MAX-sequenceEnd(child)) throw std::runtime_error("复合片段超出时间线");
    std::unordered_map<Id,Id> origins(ref.origins.begin(),ref.origins.end());
    std::vector<Id> anchors;
    for (auto* lanes:{&child.videoTracks,&child.audioTracks}) for (auto& t:*lanes)
        anchors.push_back(origins[t.trackId]);
    size_t slot=0;
    freshIds(child,ref.id);
    bool solo=false;
    for (auto* lanes:{&child.videoTracks,&child.audioTracks}) for (auto& t:*lanes) solo|=t.solo;
    auto append=[&](auto& dest,auto& tracks) {
        for (auto& track:tracks) {
            const auto& anchor=anchors.at(slot++);
            if (track.clips.empty() && std::none_of(child.adjustments.begin(),child.adjustments.end(),
                    [&](auto& item){return item.trackId==track.trackId;})) continue;
            auto lane=std::find_if(dest.begin(),dest.end(),[&](auto& t){return t.trackId==anchor;});
            track.muted|=solo && !track.solo;
            track.solo=lane!=dest.end() && lane->solo;
            track.target=false;
            track.gainDb+=child.masterGainDb;
            for (auto& c:track.clips) {
                c.timeline.begin+=ref.begin;c.timeline.end+=ref.begin;
            }
            // Place extracted material below the next higher layer. Keep a
            // separate lane for independent gain, automation and overlapping edits.
            if (lane==dest.end()) dest.push_back(std::move(track));
            else dest.insert(std::next(lane),std::move(track));
        }
        int index=-1;
        for (auto& t:dest) {
            t.index=std::max(index+1,t.index);
            index=t.index;
        }
    };
    append(parent.videoTracks,child.videoTracks);
    append(parent.audioTracks,child.audioTracks);
    for (auto& a:child.adjustments) {a.begin+=ref.begin;a.end+=ref.begin;parent.adjustments.push_back(std::move(a));}
    for (auto& c:child.captions) {c.begin+=ref.begin;c.end+=ref.begin;parent.captions.push_back(std::move(c));}
    for (auto& m:child.markers) {m.frame+=ref.begin;parent.markers.push_back(std::move(m));}
}
}

namespace manduo::project {
Sequence ProjectStore::renderSequence(const Id& id) const {
    std::lock_guard lock(*mutex_);
    return expandSequence(loadSequence(id));
}

Sequence ProjectStore::expandSequence(const Sequence& seq) const {
    if (seq.nested.empty()) return seq;
    std::lock_guard lock(*mutex_);
    std::unordered_set<Id> path;
    std::function<Sequence(Sequence)> visit=[&](Sequence row) {
        if (!path.insert(row.sequenceId).second) throw std::runtime_error("序列不能直接或间接引用自身");
        for (const auto& ref:row.nested) {
            auto child=visit(readSequence(db_.get(),ref.childId));
            // Retain the child's fitted frame inside the parent's frame.
            if (child.width!=row.width || child.height!=row.height) {
                const auto fit=std::min(double(row.width)/child.width,double(row.height)/child.height);
                for (auto& t:child.videoTracks) for (auto& clip:t.clips) {
                    auto item=getAsset(clip.assetVersionId);
                    const auto w=item?item->width.value_or(child.width):child.width;
                    const auto h=item?item->height.value_or(child.height):child.height;
                    const double rel=w>0 && h>0 ? fit*std::min(double(child.width)/w,double(child.height)/h)/
                        std::min(double(row.width)/w,double(row.height)/h):1.;
                    auto map=[&](auto& p){p.scale*=rel;p.x*=fit;p.y*=fit;};
                    map(clip.transform);
                    for (auto& k:clip.transform.keys) map(k);
                }
                for (auto& c:child.captions) {
                    c.x=int(std::lround(50.+(c.x-50)*fit*child.width/row.width));
                    c.y=int(std::lround(50.+(c.y-50)*fit*child.height/row.height));
                    c.size=std::max(1,int(std::lround(c.size*fit)));
                }
            }
            application::appendChild(row,std::move(child),ref);
        }
        row.nested.clear();
        path.erase(row.sequenceId);
        return row;
    };
    auto result=visit(seq);
    if (seq.revision!=currentRevision()) throw std::runtime_error("序列内容已变更，请刷新");
    return result;
}
}
