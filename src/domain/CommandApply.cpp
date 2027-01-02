#include "Placement.h"
#include "ClipEdge.h"
#include "CommandApply.h"
#include "SpeedMap.h"
#include <unordered_set>
#include <sstream>
#include <cmath>
#include <charconv>
#include <unordered_set>

namespace manduo {
namespace {

std::string failMsg(const std::string& code, const std::string& detail) { return code + ": " + detail; }

Track* requireTrack(Sequence& seq, const Id& trackId, OperationError& err, int index) {
    auto* track = findTrack(seq, trackId);
    if (!track) {
        err = {index, "track_not_found", failMsg("track_not_found", trackId)};
        return nullptr;
    }
    return track;
}

Clip* requireClip(Sequence& seq, const Id& clipId, OperationError& err, int index, Track** outTrack = nullptr) {
    for (auto* tracks : {&seq.videoTracks, &seq.audioTracks}) {
        for (auto& t : *tracks) {
            for (auto& c : t.clips) {
                if (c.clipId == clipId) {
                    if (outTrack) *outTrack = &t;
                    return &c;
                }
            }
        }
    }
    err = {index, "clip_not_found", failMsg("clip_not_found", clipId)};
    return nullptr;
}

bool ensureUnlocked(const Track& track, OperationError& err, int index) {
    if (track.locked) {
        err = {index, "track_locked", failMsg("track_locked", track.trackId)};
        return false;
    }
    return true;
}

bool ensureRange(const HalfOpenRange& range, OperationError& err, int index) {
    if (!range.valid() || range.empty()) {
        err = {index, "invalid_range", "interval must be a non-empty half-open range"};
        return false;
    }
    if (range.begin < 0) {
        err = {index, "invalid_range", "timeline begin must be >= 0"};
        return false;
    }
    return true;
}

ApplyOutcome fail(Sequence seq, OperationError err) {
    ApplyOutcome o;
    o.ok = false;
    o.sequence = std::move(seq);
    o.error = std::move(err);
    return o;
}

void pushChange(ApplyOutcome& o, std::string op, Id clipId, std::optional<HalfOpenRange> before,
                std::optional<HalfOpenRange> after, Id trackId) {
    o.changes.push_back(AppliedChange{std::move(op), std::move(clipId), std::move(before), std::move(after), std::move(trackId)});
}

bool validBinding(const Sequence& seq,const auto& item) {
    if (item.binding=="clip") return findClip(seq,item.clipId)!=nullptr;
    return (item.binding=="timeline" || item.binding=="fixed") && item.clipId.empty();
}

// Map both edges of a half-open cue. A marker at the right edge survives.
// A live reference cannot be split like a source clip. Never truncate a
// child or silently remove an overlapping layer on a track-local delete.
bool rippleNested(Sequence& seq,int64_t boundary,int64_t delta,bool extract=false) {
    if (!delta) return true;
    const auto start=boundary+std::min<int64_t>(0,delta);
    for (const auto& r:seq.nested) {
        if (r.end<=start) continue;
        if (r.begin>=boundary) {
            if (delta>0 && r.end>INT32_MAX-delta) return false;
        } else if (!extract || r.begin<start || r.end>boundary) return false;
    }
    std::erase_if(seq.nested,[&](NestedRef& r) {
        if (r.end<=start) return false;
        if (r.begin<boundary) return true;
        r.begin+=delta;r.end+=delta;
        return false;
    });
    return true;
}

void rippleAnnotations(Sequence& seq,int64_t boundary,int64_t delta) {
    const auto start=boundary+std::min<int64_t>(0,delta);
    auto edge=[&](int64_t f) {
        return f>=boundary ? f+delta : std::min(f,start);
    };
    std::erase_if(seq.markers,[&](Marker& m) {
        if (m.binding!="timeline") return false;
        if (m.frame>=start && m.frame<boundary) return true;
        m.frame=edge(m.frame);
        return false;
    });
    std::erase_if(seq.adjustments,[&](Adjustment& a) {
        const auto* row=findTrack(seq,a.trackId);
        if (!row || row->locked) return false;
        a.begin=edge(a.begin);
        if (delta<0 || a.end>boundary) a.end=edge(a.end);
        return a.begin>=a.end;
    });
    std::erase_if(seq.captions,[&](Cue& c) {
        if (c.binding!="timeline") return false;
        c.begin=edge(c.begin);
        if (delta<0 || c.end>boundary) c.end=edge(c.end);
        return c.begin>=c.end;
    });
}

// Resolve each actual split in order. An overwrite can split the same clip
// twice. A temporary deletion followed by insertion of the same identity is
// a move, so defer removing orphans until the batch is complete.
void followClips(const Sequence& original,const Sequence& before,Sequence& after,const Command* op,bool last) {
    auto previous=[&](const Id& id) {
        const auto* c=findClip(before,id);
        return c ? c : findClip(original,id);
    };
    auto remainder=[&](const Id& id) -> const Clip* {
        if (!op) return nullptr;
        if (const auto* split=std::get_if<SplitClip>(op);split && split->clipId==id)
            return findClip(after,split->rightClipId);
        if (const auto* splice=std::get_if<SpliceRange>(op)) {
            const auto right=splice->splitPrefix+"-"+id;
            if (!findClip(before,right)) return findClip(after,right);
        }
        return nullptr;
    };
    auto offset=[](const Clip* old,const Clip& now) {
        if (!old) return int64_t{0};
        if (now.sourceStart==old->sourceStart) return now.timeline.begin-old->timeline.begin;
        if (now.sourceEnd==old->sourceEnd) return now.timeline.end-old->timeline.end;
        return int64_t{0};
    };
    std::erase_if(after.markers,[&](Marker& m) {
        if (m.binding!="clip") return false;
        const auto* old=previous(m.clipId);
        if (const auto* right=remainder(m.clipId);right && right->timeline.contains(m.frame+offset(old,*right)))
            m.clipId=right->clipId;
        const auto* now=findClip(after,m.clipId);
        if (!now) return last;
        m.frame+=offset(old,*now);
        return !now->timeline.contains(m.frame);
    });
    std::unordered_set<Id> ids;
    std::vector<Cue> tails;
    size_t serial=0;
    std::erase_if(after.captions,[&](Cue& c) {
        if (c.binding!="clip") return false;
        const auto* old=previous(c.clipId);
        const auto* now=findClip(after,c.clipId);
        if (!now) return last;
        auto project=[&](Cue& part,const Clip& owner) {
            const auto d=offset(old,owner);
            part.clipId=owner.clipId;
            part.begin=std::max(part.begin+d,owner.timeline.begin);
            part.end=std::min(part.end+d,owner.timeline.end);
            return part.begin<part.end;
        };
        const auto* right=remainder(c.clipId);
        if (!right) return !project(c,*now);
        auto tail=c;
        const bool left=project(c,*now);
        if (!project(tail,*right)) return !left;
        if (!left) {c=std::move(tail);return false;}
        if (ids.empty()) for (const auto& cue:after.captions) ids.insert(cue.id);
        do {tail.id="part-"+std::to_string(after.revision)+"-"+std::to_string(serial++);}
        while (!ids.insert(tail.id).second);
        tails.push_back(std::move(tail));
        return false;
    });
    after.captions.insert(after.captions.end(),tails.begin(),tails.end());
}

ApplyOutcome splice(Sequence seq,const SpliceRange& cmd,int index) {
    ApplyOutcome result;
    auto& err=result.error;
    const auto cut=cmd.timeline;
    if (!ensureRange(cut,err,index)) return fail(std::move(seq),err);
    if (!isStableId(cmd.splitPrefix) || (cmd.gapsOnly && cmd.openSpace))
        return fail(std::move(seq),{index,"invalid_splice","invalid split prefix or splice mode"});
    for (const auto& id:cmd.tracks)
        if (!requireTrack(seq,id,err,index)) return fail(std::move(seq),err);
    result.sequence=seq;
    std::unordered_set<Id> generated;
    const auto boundary=cmd.openSpace ? cut.begin : cut.end;
    const auto delta=cmd.openSpace ? cut.duration() : -cut.duration();
    bool changed=false;
    for (auto* tracks:{&result.sequence.videoTracks,&result.sequence.audioTracks}) for (auto& t:*tracks) {
        if (!cmd.tracks.empty() && std::find(cmd.tracks.begin(),cmd.tracks.end(),t.trackId)==cmd.tracks.end()) {
            for (const auto& c:t.clips) if (c.timeline.end>cut.begin && c.linkGroupId)
                for (const auto& id:cmd.tracks) for (const auto& peer:findTrack(seq,id)->clips)
                    if (peer.timeline.end>cut.begin && peer.linkGroupId==c.linkGroupId)
                        return fail(std::move(seq),{index,"linked_scope","include linked tracks"});
            continue;
        }
        std::vector<Clip> kept;
        for (const auto& c:t.clips) {
            const auto before=c.timeline;
            if (before.end<=cut.begin) { kept.push_back(c); continue; }
            if (!ensureUnlocked(t,err,index)) return fail(std::move(seq),err);
            if (cmd.gapsOnly && before.begin<cut.end)
                return fail(std::move(seq),{index,"occupied_gap",c.clipId});
            if (delta>0 && before.end>INT32_MAX-delta)
                return fail(std::move(seq),{index,"invalid_range","timeline overflow"});
            changed=true;
            const bool left=before.begin<cut.begin;
            if (left) {
                auto piece=c;
                sliceAt(piece,cut.begin,true,seq.frameRate);
                pushChange(result,"trimLeft",piece.clipId,before,piece.timeline,t.trackId);
                kept.push_back(piece);
            }
            if (before.end>boundary) {
                auto piece=c;
                if (left) {
                    piece.clipId=cmd.splitPrefix+"-"+c.clipId;
                    if (findClip(seq,piece.clipId) || !generated.insert(piece.clipId).second)
                        return fail(std::move(seq),{index,"duplicate_clip",piece.clipId});
                    if (c.linkGroupId) piece.linkGroupId=cmd.splitPrefix+"-"+*c.linkGroupId;
                    if (c.groupId) piece.groupId=cmd.splitPrefix+"-"+*c.groupId;
                    result.newClipIds.push_back(piece.clipId);
                }
                const auto start=std::max(boundary,before.begin);
                if (start>before.begin) sliceAt(piece,start,false,seq.frameRate);
                piece.timeline={start+delta,before.end+delta};
                pushChange(result,"rippleMove",piece.clipId,before,piece.timeline,t.trackId);
                kept.push_back(piece);
            } else if (!left) pushChange(result,"extract",c.clipId,before,std::nullopt,t.trackId);
        }
        t.clips=std::move(kept);
        sortClips(t);
    }
    if (cmd.gapsOnly) for (auto& r:seq.nested)
        if (r.end>cut.begin && r.begin<cut.end)
            return fail(std::move(seq),{index,"occupied_gap",r.id});
    if (!rippleNested(result.sequence,boundary,delta,true))
        return fail(std::move(seq),{index,"nested_boundary","请先解散跨越剪点的复合片段或调整范围"});
    changed|=seq.nested!=result.sequence.nested;
    if (!changed && !cmd.openSpace) return fail(std::move(seq),{index,"empty_range","no affected clips"});
    rippleAnnotations(result.sequence,boundary,delta);
    result.ok=true;
    return result;
}

ApplyOutcome applyInsert(Sequence seq, const InsertClip& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    if (!isStableId(cmd.clipId) || !isStableId(cmd.assetVersionId) || !isStableId(cmd.trackId)) {
        return fail(std::move(o.sequence), {index, "invalid_id", "insert requires stable ids"});
    }
    if (findClip(o.sequence, cmd.clipId)) {
        return fail(std::move(o.sequence), {index, "duplicate_clip", cmd.clipId});
    }
    if (!ensureRange(cmd.timeline, o.error, index)) return fail(std::move(o.sequence), o.error);
    auto* track = requireTrack(o.sequence, cmd.trackId, o.error, index);
    if (!track) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (hasCollision(*track, cmd.timeline)) {
        return fail(std::move(o.sequence), {index, "collision", "ordinary insert refuses occupied ranges"});
    }
    if (cmd.pictureOnly && track->kind != TrackKind::Video)
        return fail(std::move(o.sequence), {index, "invalid_membership", "pictureOnly requires a video track"});
    Clip clip;
    clip.clipId = cmd.clipId;
    clip.assetVersionId = cmd.assetVersionId;
    clip.trackId = cmd.trackId;
    clip.timeline = cmd.timeline;
    clip.sourceStart = cmd.sourceStart;
    clip.sourceEnd = cmd.sourceEnd;
    clip.linkGroupId = cmd.linkGroupId;
    clip.pictureOnly = cmd.pictureOnly;
    if (cmd.speed) {
        const auto valid=validateSpeedCurve(*cmd.speed);
        if (!valid.ok || cmd.speed->keys.empty())
            return fail(std::move(o.sequence),{index,"invalid_speed","请检查变速曲线"});
        clip.speed=cmd.speed;
    }
    auto insert = [&](Track& destination, const Clip& item) {
        destination.clips.push_back(item);
        sortClips(destination);
        o.newClipIds.push_back(item.clipId);
        pushChange(o, "insertClip", item.clipId, std::nullopt, item.timeline, item.trackId);
    };
    // One logical insertion, including in preview, history and compensating edits.
    // A targeted track is binding. Never overwrite or silently drop source audio.
    if (cmd.linkSourceAudio && track->kind == TrackKind::Video && !clip.pictureOnly && !clip.linkGroupId) {
        auto& tracks = o.sequence.audioTracks;
        const bool targeted = std::any_of(tracks.begin(), tracks.end(), [](const Track& t){ return t.target; });
        auto dest = std::find_if(tracks.begin(), tracks.end(), [&](const Track& t){
            return (!targeted || t.target) && !t.locked && !t.muted && !hasCollision(t, clip.timeline);
        });
        if (dest == tracks.end())
            return fail(std::move(o.sequence), {index, "source_audio_track_unavailable",
                "请解锁或清空目标音轨，或添加可用音轨。仅插入画面时请设置 pictureOnly。"});
        const Id audioId = cmd.clipId + "-source-audio";
        if (findClip(o.sequence, audioId))
            return fail(std::move(o.sequence), {index, "duplicate_clip", audioId});
        clip.linkGroupId = "source-" + cmd.clipId;
        Clip audio = clip;
        audio.clipId = audioId;
        audio.trackId = dest->trackId;
        insert(*track, clip);
        insert(*dest, audio);
    } else insert(*track, clip);
    o.ok = true;
    return o;
}

ApplyOutcome applyOverwrite(Sequence seq, const OverwriteClip& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    if (!ensureRange(cmd.timeline, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (!isStableId(cmd.clipId)) return fail(std::move(o.sequence), {index, "invalid_id", "overwrite requires clip id"});
    auto* track = requireTrack(o.sequence, cmd.trackId, o.error, index);
    if (!track) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);

    if (findClip(o.sequence,cmd.clipId))
        return fail(std::move(o.sequence),{index,"duplicate_clip",cmd.clipId});
    const bool linked=track->kind==TrackKind::Video && cmd.linkSourceAudio && !cmd.pictureOnly && !cmd.linkGroupId;
    const auto* audio=linked ? dropPartner(o.sequence,*track,cmd.timeline) : nullptr;
    if (linked && !audio)
        return fail(std::move(o.sequence),{index,"source_audio_track_unavailable","请解锁或清空原声音轨，或选择仅覆盖画面"});
    std::vector<Command> ops;
    auto link=linked ? std::optional<Id>("source-"+cmd.clipId) : cmd.linkGroupId;
    auto place=[&](const Track& lane,const Id& id,bool pictureOnly) {
        clearDropRange(ops,lane,cmd.timeline,cmd.clipId);
        ops.emplace_back(InsertClip{lane.trackId,id,cmd.assetVersionId,cmd.timeline,
                                    cmd.sourceStart,cmd.sourceEnd,link,pictureOnly});
    };
    place(*track,cmd.clipId,cmd.pictureOnly);
    if (audio) place(*audio,cmd.clipId+"-source-audio",false);
    auto result=applyBatch(std::move(o.sequence),ops);
    if (!result.ok) result.error.index=index;
    else {
        std::erase_if(result.newClipIds,[&](const Id& id){return !findClip(result.sequence,id);});
        for (auto& change:result.changes) if (change.op=="insertClip") change.op="overwriteClip";
    }
    return result;
}

ApplyOutcome applyReplace(Sequence seq, const ReplaceClip& cmd, int index, const SoundProbe& hasSound={}) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* track = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &track);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (cmd.sourceEnd.pts<=cmd.sourceStart.pts || cmd.sourceEnd.timeBase!=cmd.sourceStart.timeBase)
        return fail(std::move(o.sequence),{index,"insufficient_source","请重新选择原片区间"});
    const auto& mode=cmd.component;
    if (!mode.empty() && mode!="av" && mode!="video" && mode!="audio")
        return fail(std::move(o.sequence),{index,"invalid_component","请选择画面、声音或音画"});
    // Legacy video clips may still play their audio from the same producer.
    // Resolve against this step's snapshot, even for a multi-operation edit.
    const bool embedded=track->kind==TrackKind::Video && !clip->pictureOnly &&
        !clip->linkGroupId && !mode.empty() && hasSound && hasSound(clip->assetVersionId);
    if (embedded && mode=="av" && !hasSound(cmd.assetVersionId))
        return fail(std::move(o.sequence),{index,"missing_component","新素材不含声音"});
    if (embedded && mode!="av") {
        auto& tracks=o.sequence.audioTracks;
        const bool targeted=std::any_of(tracks.begin(),tracks.end(),[](const Track& t){return t.target;});
        auto dest=std::find_if(tracks.begin(),tracks.end(),[&](const Track& t){
            return (!targeted || t.target) && !t.locked && !t.muted && !hasCollision(t,clip->timeline);
        });
        if (dest==tracks.end())
            return fail(std::move(o.sequence),{index,"source_audio_track_unavailable","请先为原声留出一条可用音轨"});
        const Id id=clip->clipId+"-source-audio", link="source-"+clip->clipId;
        if (findClip(o.sequence,id))
            return fail(std::move(o.sequence),{index,"duplicate_clip",id});
        for (const auto* lanes:{&o.sequence.videoTracks,&tracks}) for (const auto& t:*lanes)
            for (const auto& other:t.clips) if (other.linkGroupId==link)
                return fail(std::move(o.sequence),{index,"duplicate_group","请先检查原声关联"});
        clip->linkGroupId=link;
        Clip audio=*clip;
        audio.clipId=id;
        audio.trackId=dest->trackId;
        audio.transform={};
        dest->clips.push_back(audio);
        sortClips(*dest);
        o.newClipIds.push_back(id);
        pushChange(o,"insertClip",id,std::nullopt,audio.timeline,dest->trackId);
        pushChange(o,"setClipMembership",clip->clipId,clip->timeline,clip->timeline,track->trackId);
    }
    bool hasVideo=false,hasAudio=embedded && mode=="av";
    for (auto* lanes:{&o.sequence.videoTracks,&o.sequence.audioTracks}) for (auto& t:*lanes)
        for (auto& c:t.clips) {
            if (c.clipId!=cmd.clipId && (mode.empty() || !clip->linkGroupId || c.linkGroupId!=clip->linkGroupId)) continue;
            if (t.locked) return fail(std::move(o.sequence),{index,"track_locked",t.trackId});
            const bool video=t.kind==TrackKind::Video;
            if (mode==(video?"audio":"video")) continue;
            if ((video?hasVideo:hasAudio) || c.timeline!=clip->timeline)
                return fail(std::move(o.sequence),{index,"invalid_membership","请先对齐音画剪点"});
            (video?hasVideo:hasAudio)=true;
            if (c.speed) {
                const double offset=ticksToProjectFrameDouble(cmd.sourceStart.pts,cmd.sourceStart.timeBase,o.sequence.frameRate)
                    -ticksToProjectFrameDouble(c.sourceStart.pts,c.sourceStart.timeBase,o.sequence.frameRate);
                for (auto& key:c.speed->keys) key.source+=offset;
            }
            c.assetVersionId=cmd.assetVersionId;
            c.sourceStart=cmd.sourceStart;
            c.sourceEnd=cmd.sourceEnd;
            // The linked audio carries the chosen route. A previous video's
            // stream ordinal may not exist on a silent or single-stream shot.
            if (video && (c.linkGroupId || mode=="video")) {
                c.audio.audioStreamIndex=0;
                c.audio.channel="stereo";
            }
            if (video && !c.linkGroupId && mode=="video") c.pictureOnly=true;
            pushChange(o,"replaceClip",c.clipId,c.timeline,c.timeline,t.trackId);
        }
    if ((!hasVideo && !hasAudio) || (mode=="av" && !(hasAudio && hasVideo)))
        return fail(std::move(o.sequence),{index,"missing_component","所选片段没有对应的关联画面或声音"});
    o.ok = true;
    return o;
}

ApplyOutcome applyMove(Sequence seq, const MoveClip& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* from = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &from);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*from, o.error, index)) return fail(std::move(o.sequence), o.error);
    auto* to = requireTrack(o.sequence, cmd.toTrackId, o.error, index);
    if (!to) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*to, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (from->kind != to->kind) {
        return fail(std::move(o.sequence), {index, "incompatible_track", "cannot move a clip to a different media kind"});
    }
    const auto duration = clip->timeline.duration();
    HalfOpenRange dest{cmd.toBegin, cmd.toBegin + duration};
    if (!ensureRange(dest, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (hasCollision(*to, dest, cmd.clipId)) {
        return fail(std::move(o.sequence), {index, "collision", "move refuses occupied destination"});
    }
    const auto before = clip->timeline;
    Clip moved = *clip;
    moved.trackId = cmd.toTrackId;
    moved.timeline = dest;
    from->clips.erase(std::remove_if(from->clips.begin(), from->clips.end(),
                                     [&](const Clip& c) { return c.clipId == cmd.clipId; }),
                      from->clips.end());
    to->clips.push_back(std::move(moved));
    sortClips(*from);
    sortClips(*to);
    pushChange(o, "moveClip", cmd.clipId, before, dest, cmd.toTrackId);
    o.ok = true;
    return o;
}

ApplyOutcome applySplit(Sequence seq, const SplitClip& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* track = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &track);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (!clip->timeline.contains(cmd.atTimelineFrame)) {
        return fail(std::move(o.sequence), {index, "split_out_of_range", "split point must lie inside the clip"});
    }
    if (cmd.atTimelineFrame == clip->timeline.begin) {
        return fail(std::move(o.sequence), {index, "split_out_of_range", "split point must be strictly inside the clip"});
    }
    if (!isStableId(cmd.rightClipId) || cmd.rightClipId == cmd.clipId) {
        return fail(std::move(o.sequence), {index, "invalid_id", "split requires a distinct right clip id"});
    }
    if (findClip(o.sequence, cmd.rightClipId)) {
        return fail(std::move(o.sequence), {index, "duplicate_clip", cmd.rightClipId});
    }
    const auto before = clip->timeline;
    Clip right = *clip;
    right.clipId = cmd.rightClipId;
    if (right.linkGroupId)
        right.linkGroupId=*right.linkGroupId+"-split-"+std::to_string(o.sequence.revision)+"-"+std::to_string(cmd.atTimelineFrame);
    sliceAt(*clip,cmd.atTimelineFrame,true,o.sequence.frameRate);
    sliceAt(right,cmd.atTimelineFrame,false,o.sequence.frameRate);
    const auto leftRange=clip->timeline;
    track->clips.push_back(right);
    sortClips(*track);
    o.newClipIds.push_back(cmd.rightClipId);
    pushChange(o, "splitClip", cmd.clipId, before, leftRange, track->trackId);
    pushChange(o, "splitClip", cmd.rightClipId, before, right.timeline, track->trackId);
    o.ok = true;
    return o;
}

ApplyOutcome applyTrim(Sequence seq, const TrimClip& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* track = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &track);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (!ensureRange(cmd.newTimeline, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (hasCollision(*track, cmd.newTimeline, cmd.clipId)) {
        return fail(std::move(o.sequence), {index, "collision", "trim refuses occupied ranges"});
    }
    const auto before = clip->timeline;
    const auto duration=cmd.newTimeline.duration();
    if (before.duration()!=duration) {
        const auto head=cmd.newSourceEnd==clip->sourceEnd ? before.duration()-duration :
            cmd.newTimeline.begin-before.begin;
        if (duration<before.duration() && cmd.newSourceStart==clip->sourceStart)
            sliceSpeed(*clip,cmd.newSourceEnd,duration,true,o.sequence.frameRate);
        else if (duration<before.duration() && cmd.newSourceEnd==clip->sourceEnd)
            sliceSpeed(*clip,cmd.newSourceStart,head,false,o.sequence.frameRate);
        if (clip->speed && clip->speed->durationMode=="keep") clip->speed->fixedDuration=duration;
        trimDuck(clip->audio.duck,head,duration);
    }
    clip->timeline = cmd.newTimeline;
    clip->sourceStart = cmd.newSourceStart;
    clip->sourceEnd = cmd.newSourceEnd;
    sortClips(*track);
    pushChange(o, "trimClip", cmd.clipId, before, cmd.newTimeline, track->trackId);
    o.ok = true;
    return o;
}

ApplyOutcome applyDelete(Sequence seq, const DeleteClip& cmd, int index, bool ripple) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* track = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &track);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    const auto before = clip->timeline;
    const auto begin = clip->timeline.begin;
    const auto duration = clip->timeline.duration();
    const auto id = clip->clipId;
    const auto trackId = track->trackId;
    track->clips.erase(std::remove_if(track->clips.begin(), track->clips.end(),
                                      [&](const Clip& c) { return c.clipId == id; }),
                       track->clips.end());
    pushChange(o, ripple ? "rippleDeleteClip" : "deleteClip", id, before, std::nullopt, trackId);
    if (ripple) {
        // Ripple shifts subsequent clips on the unlocked target track plus markers & captions.
        for (auto& c : track->clips) {
            if (c.timeline.begin >= begin) {
                const auto b = c.timeline;
                c.timeline.begin -= duration;
                c.timeline.end -= duration;
                pushChange(o, "rippleShift", c.clipId, b, c.timeline, trackId);
            }
        }
        if (!rippleNested(o.sequence,before.end,-duration))
            return fail(std::move(o.sequence),{index,"nested_boundary","请先移动或解散重叠的复合片段"});
        rippleAnnotations(o.sequence,before.end,-duration);
    }
    sortClips(*track);
    o.ok = true;
    return o;
}

ApplyOutcome applySetTransform(Sequence seq, const SetTransform& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* track = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &track);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    const auto& t=cmd.transform;
    if (!validEffects(t.effects))
        return fail(std::move(o.sequence),{index,"invalid_effects","检查蒙版自交、关键帧形状与校色参数"});
    auto good=[](double v,double a,double b){return std::isfinite(v) && v>=a && v<=b;};
    auto valid=[&](const auto& k){return good(k.scale,.01,100) && good(k.rotationDeg,-36000,36000)
        && good(k.x,-1e6,1e6) && good(k.y,-1e6,1e6) && good(k.opacity,0,1);};
    if (!valid(t) || !good(t.anchorX,0,1) || !good(t.anchorY,0,1) ||
        !good(t.cropLeft,0,.99) || !good(t.cropRight,0,.99) || !good(t.cropTop,0,.99) || !good(t.cropBottom,0,.99)
        || t.cropLeft+t.cropRight>=1 || t.cropTop+t.cropBottom>=1 || t.fadeIn<0 || t.fadeOut<0 ||
        !good(t.brightness,-1,1) || !good(t.temperature,-1,1) || !good(t.contrast,0,4) || !good(t.saturation,0,4)
        || (!t.background.empty() && (t.background.size()!=7 || t.background[0]!='#' ||
            t.background.find_first_not_of("0123456789abcdefABCDEF",1)!=std::string::npos)))
        return fail(std::move(o.sequence),{index,"invalid_transform","检查裁切范围、颜色和变换数值"});
    int64_t last=-1;
    for (const auto& k:t.keys) {
        if (!valid(k) || !good(k.gainDb,-96,24) || k.frame<=last ||
            (k.easing!="hold" && k.easing!="linear" && k.easing!="smooth") ||
            (!k.curve.empty() && !isValidCurvePreset(k.curve)) ||
            (!k.lastPreset.empty() && !isValidCurvePreset(k.lastPreset)) ||
            !std::isfinite(k.outHandle.du) || !std::isfinite(k.outHandle.dv) ||
            !std::isfinite(k.inHandle.du) || !std::isfinite(k.inHandle.dv))
            return fail(std::move(o.sequence),{index,"invalid_keyframe","请检查关键帧时间、插值和参数"});
        last=k.frame;
    }
    clip->transform = cmd.transform;
    pushChange(o, "setTransform", cmd.clipId, clip->timeline, clip->timeline, track->trackId);
    o.ok = true;
    return o;
}

ApplyOutcome applySetAudio(Sequence seq, const SetAudioParams& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* track = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &track);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    const auto& a=cmd.audio;
    if (a.audioStreamIndex<0 || (a.channel!="stereo" && a.channel!="left" && a.channel!="right"))
        return fail(std::move(o.sequence),{index,"invalid_audio_stream","请检查音流和声道"});
    int64_t prior=-1;
    for (const auto& point:a.duck) {
        if (point.frame<=prior || point.frame>clip->timeline.duration() ||
            !std::isfinite(point.db) || point.db>0 || point.db< -48)
            return fail(std::move(o.sequence),{index,"invalid_duck","请检查避让位置和深度"});
        prior=point.frame;
    }
    if (!std::isfinite(a.gainDb) || a.gainDb< -96 || a.gainDb>24 || !std::isfinite(a.pan) || a.pan<-1 || a.pan>1 ||
        a.fadeInFrames<0 || a.fadeOutFrames<0 || a.fadeInFrames>clip->timeline.duration() ||
        a.fadeOutFrames>clip->timeline.duration())
        return fail(std::move(o.sequence),{index,"invalid_envelope","请检查声像和淡入淡出帧数"});
    auto merge=[&](AudioParams& target) {
        auto next=cmd.audio;
        if (!cmd.setStream) next.audioStreamIndex=target.audioStreamIndex;
        if (!cmd.setChannel) next.channel=target.channel;
        if (!cmd.setDuck) next.duck=target.duck;
        target=std::move(next);
    };
    merge(clip->audio);
    pushChange(o, "setAudioParams", cmd.clipId, clip->timeline, clip->timeline, track->trackId);
    // A video insert has one public clip ID. Route its volume and mute edits
    // to the generated source audio, which actually plays the sound.
    if (track->kind == TrackKind::Video && clip->linkGroupId == "source-" + clip->clipId) {
        auto* audio = findClip(o.sequence, clip->clipId + "-source-audio");
        if (audio && audio->linkGroupId == clip->linkGroupId) {
            auto* dest = findTrack(o.sequence, audio->trackId);
            if (!ensureUnlocked(*dest, o.error, index)) return fail(std::move(o.sequence), o.error);
            if (a.fadeInFrames > audio->timeline.duration() || a.fadeOutFrames > audio->timeline.duration())
                return fail(std::move(o.sequence), {index, "invalid_envelope", "请检查原声音轨的淡入淡出帧数"});
            merge(audio->audio);
            pushChange(o, "setAudioParams", audio->clipId, audio->timeline, audio->timeline, audio->trackId);
        }
    }
    o.ok = true;
    return o;
}


ApplyOutcome applySetSpeedCurve(Sequence seq, const SetSpeedCurve& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* primaryTrack = nullptr;
    auto* primaryClip = requireClip(o.sequence, cmd.clipId, o.error, index, &primaryTrack);
    if (!primaryClip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*primaryTrack, o.error, index)) return fail(std::move(o.sequence), o.error);

    std::optional<SpeedCurve> normalizedCurve = cmd.speed;
    if (normalizedCurve && normalizedCurve->keys.empty()) {
        normalizedCurve.reset();
    }
    if (normalizedCurve) {
        const auto val = validateSpeedCurve(*normalizedCurve);
        if (!val.ok) {
            return fail(std::move(o.sequence), {index, val.code, val.message});
        }
    }

    const std::string mode = !cmd.durationMode.empty()
                                 ? cmd.durationMode
                                 : (normalizedCurve ? normalizedCurve->durationMode : std::string{"ripple"});
    if (mode != "ripple" && mode != "keep") {
        return fail(std::move(o.sequence), {index, "invalid_duration_mode", "durationMode must be 'ripple' or 'keep'"});
    }

    std::vector<Id> targetClipIds = {primaryClip->clipId};
    if (primaryClip->linkGroupId && !primaryClip->linkGroupId->empty()) {
        const Id lg = *primaryClip->linkGroupId;
        for (auto* tracks : {&o.sequence.videoTracks, &o.sequence.audioTracks}) {
            for (auto& t : *tracks) {
                for (auto& c : t.clips) {
                    if (c.clipId != primaryClip->clipId && c.linkGroupId && *c.linkGroupId == lg) {
                        if (!ensureUnlocked(t, o.error, index)) return fail(std::move(o.sequence), o.error);
                        targetClipIds.push_back(c.clipId);
                    }
                }
            }
        }
    }

    const int64_t primaryOldEnd = primaryClip->timeline.end;
    const double pStart = ticksToProjectFrameDouble(primaryClip->sourceStart.pts, primaryClip->sourceStart.timeBase, o.sequence.frameRate);
    const double pEnd = ticksToProjectFrameDouble(primaryClip->sourceEnd.pts, primaryClip->sourceEnd.timeBase, o.sequence.frameRate);
    int64_t delta = 0;

    if (mode == "ripple") {
        const int64_t newDur = SpeedMap(normalizedCurve, pStart, pEnd).roundedDuration();
        delta = newDur - primaryClip->timeline.duration();
    }

    if (mode == "ripple" && delta > 0) {
        std::unordered_set<Id> affectedTrackIds;
        std::unordered_set<Id> targetSet(targetClipIds.begin(), targetClipIds.end());
        for (const auto& cid : targetClipIds) {
            if (auto* c = findClip(o.sequence, cid)) affectedTrackIds.insert(c->trackId);
        }

        std::unordered_set<Id> shiftClipIds;
        std::unordered_set<Id> shiftLinkGroups;
        for (auto* tracks : {&o.sequence.videoTracks, &o.sequence.audioTracks}) {
            for (auto& t : *tracks) {
                if (!affectedTrackIds.count(t.trackId)) continue;
                for (auto& c : t.clips) {
                    if (!targetSet.count(c.clipId) && c.timeline.begin >= primaryOldEnd) {
                        shiftClipIds.insert(c.clipId);
                        if (c.linkGroupId && !c.linkGroupId->empty()) shiftLinkGroups.insert(*c.linkGroupId);
                    }
                }
            }
        }
        for (auto* tracks : {&o.sequence.videoTracks, &o.sequence.audioTracks}) {
            for (auto& t : *tracks) {
                for (auto& c : t.clips) {
                    if (!targetSet.count(c.clipId) && c.linkGroupId && shiftLinkGroups.count(*c.linkGroupId)) {
                        if (!ensureUnlocked(t, o.error, index)) return fail(std::move(o.sequence), o.error);
                        shiftClipIds.insert(c.clipId);
                    }
                }
            }
        }
        for (auto* tracks : {&o.sequence.videoTracks, &o.sequence.audioTracks}) {
            for (auto& t : *tracks) {
                bool touched = false;
                for (auto& c : t.clips) {
                    if (shiftClipIds.count(c.clipId)) {
                        const auto before = c.timeline;
                        c.timeline.begin += delta;
                        c.timeline.end += delta;
                        pushChange(o, "rippleShift", c.clipId, before, c.timeline, t.trackId);
                        touched = true;
                    }
                }
                if (touched) {
                    sortClips(t);
                    for (size_t i = 1; i < t.clips.size(); ++i) {
                        if (t.clips[i - 1].timeline.end > t.clips[i].timeline.begin) {
                            return fail(std::move(o.sequence), {index, "collision", "推动后续片段时与轨道 " + t.trackId + " 上的其他片段冲突"});
                        }
                    }
                }
            }
        }
        if (!rippleNested(o.sequence,primaryOldEnd,delta))
            return fail(std::move(o.sequence),{index,"nested_boundary","请先移动或解散重叠的复合片段"});
        rippleAnnotations(o.sequence,primaryOldEnd,delta);
    }

    for (const auto& cid : targetClipIds) {
        Track* t = nullptr;
        auto* c = requireClip(o.sequence, cid, o.error, index, &t);
        if (!c || !t) continue;
        const auto before = c->timeline;
        const double cStart = ticksToProjectFrameDouble(c->sourceStart.pts, c->sourceStart.timeBase, o.sequence.frameRate);
        const double cEnd = ticksToProjectFrameDouble(c->sourceEnd.pts, c->sourceEnd.timeBase, o.sequence.frameRate);

        if (mode == "keep") {
            const int64_t fixedDur = c->timeline.duration();
            if (cmd.newSourceEnd && cid == cmd.clipId) {
                c->sourceEnd = *cmd.newSourceEnd;
            } else {
                const double maxSearch = cStart + std::max(1.0, double(fixedDur)) * kMaxAllowedSpeed + 10.0;
                const auto solvedU = SpeedMap::solveSourceEndForDuration(normalizedCurve, cStart, double(fixedDur), maxSearch);
                if (!solvedU) {
                    return fail(std::move(o.sequence), {index, "source_range", "保持片段长度时无法计算对应源出点"});
                }
                c->sourceEnd.pts = std::max(c->sourceStart.pts + 1,
                                            projectFrameDoubleToTicks(*solvedU, c->sourceEnd.timeBase, o.sequence.frameRate));
            }
            if (normalizedCurve) {
                SpeedCurve copy = *normalizedCurve;
                copy.durationMode = "keep";
                copy.fixedDuration = fixedDur;
                c->speed = std::move(copy);
            } else {
                c->speed.reset();
            }
        } else {
            const int64_t newDur = SpeedMap(normalizedCurve, cStart, cEnd).roundedDuration();
            HalfOpenRange newRange{c->timeline.begin, c->timeline.begin + newDur};
            if (hasCollision(*t, newRange, c->clipId)) {
                return fail(std::move(o.sequence), {index, "collision", "变速后片段与轨道 " + t->trackId + " 上的后续片段重叠"});
            }
            c->timeline = newRange;
            if (normalizedCurve) {
                SpeedCurve copy = *normalizedCurve;
                copy.durationMode = "ripple";
                copy.fixedDuration = 0;
                c->speed = std::move(copy);
            } else {
                c->speed.reset();
            }
            c->audio.fadeInFrames = std::min(c->audio.fadeInFrames, newDur);
            c->audio.fadeOutFrames = std::min(c->audio.fadeOutFrames, newDur);
            c->transform.fadeIn = std::min(c->transform.fadeIn, int(newDur));
            c->transform.fadeOut = std::min(c->transform.fadeOut, int(newDur));
        }
        sortClips(*t);
        pushChange(o, "setSpeedCurve", c->clipId, before, c->timeline, t->trackId);
    }

    o.ok = true;
    return o;
}

ApplyOutcome applyLock(Sequence seq, const SetTrackLock& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    auto* track = requireTrack(o.sequence, cmd.trackId, o.error, index);
    if (!track) return fail(std::move(o.sequence), o.error);
    track->locked = cmd.locked;
    pushChange(o, "setTrackLock", {}, std::nullopt, std::nullopt, cmd.trackId);
    o.ok = true;
    return o;
}

ApplyOutcome applyMute(Sequence seq, const SetTrackMute& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    auto* track = requireTrack(o.sequence, cmd.trackId, o.error, index);
    if (!track) return fail(std::move(o.sequence), o.error);
    track->muted = cmd.muted;
    pushChange(o, "setTrackMute", {}, std::nullopt, std::nullopt, cmd.trackId);
    o.ok = true;
    return o;
}

ApplyOutcome applyGain(Sequence seq, const SetTrackGain& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    auto* track = requireTrack(o.sequence, cmd.trackId, o.error, index);
    if (!track) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (!std::isfinite(cmd.gainDb) || cmd.gainDb< -96 || cmd.gainDb>24)
        return fail(std::move(o.sequence),{index,"invalid_gain","请检查轨道增益"});
    track->gainDb = cmd.gainDb;
    pushChange(o, "setTrackGain", {}, std::nullopt, std::nullopt, cmd.trackId);
    o.ok = true;
    return o;
}

ApplyOutcome editTrack(Sequence seq,const EditTrack& cmd,int index) {
    ApplyOutcome result;
    auto* track=requireTrack(seq,cmd.trackId,result.error,index);
    if (!track) return fail(std::move(seq),result.error);
    auto& list=track->kind==TrackKind::Video?seq.videoTracks:seq.audioTracks;
    const auto pos=track-list.data();
    const auto& action=cmd.action;
    const bool flag=cmd.value=="1";
    if (action=="rename" && cmd.value.size()<=256) track->name=cmd.value;
    else if (action=="pan") {
        if (!ensureUnlocked(*track,result.error,index)) return fail(std::move(seq),result.error);
        double v{};
        const auto* end=cmd.value.data()+cmd.value.size();
        auto parsed=std::from_chars(cmd.value.data(),end,v);
        if (parsed.ec!=std::errc{} || parsed.ptr!=end || !std::isfinite(v) || v<-1 || v>1)
            return fail(std::move(seq),{index,"invalid_pan","声像必须在 -1 至 1 之间"});
        track->pan=v;
    }
    else if (action=="remove" || action=="up" || action=="down") {
        if (!ensureUnlocked(*track,result.error,index)) return fail(std::move(seq),result.error);
        if (action=="remove") {
            for (const auto& a:seq.adjustments) if (a.trackId==cmd.trackId)
                return fail(std::move(seq),{index,"adjustment_track","请先移动或移除轨道上的调整图层"});
            if (list.size()<2 || cmd.value!=std::to_string(track->clips.size()))
                return fail(std::move(seq),{index,"track_changed","保留最后一条同类轨道，或重新确认删除数量"});
            for (const auto& c:track->clips) if (c.linkGroupId)
                return fail(std::move(seq),{index,"linked_track","请先解除音画关联"});
            list.erase(list.begin()+pos);
        } else {
            const int direction=(action=="up")== (track->kind==TrackKind::Video)?1:-1;
            const auto other=pos+direction;
            if (other<0 || other>=int(list.size()) || list[other].locked)
                return fail(std::move(seq),{index,"track_order","相邻轨道不存在或已锁定"});
            std::swap(list[pos],list[other]);
        }
        for (int i=0;i<int(list.size());++i) list[i].index=i;
    } else if (cmd.value!="0" && cmd.value!="1") return fail(std::move(seq),{index,"invalid_track_value",action});
    else if (action=="target") {
        if (flag) for (auto& t:list) t.target=false;
        track->target=flag;
    } else if (action=="solo") track->solo=flag;
    else if (action=="hidden" && track->kind==TrackKind::Video) track->hidden=flag;
    else return fail(std::move(seq),{index,"invalid_track_action",action});
    pushChange(result,action,{},std::nullopt,std::nullopt,cmd.trackId);
    result.ok=true;
    result.sequence=std::move(seq);
    return result;
}

ApplyOutcome applyAddTrack(Sequence seq, const AddTrack& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    if (!isStableId(cmd.trackId)) {
        return fail(std::move(o.sequence), {index, "invalid_id", "addTrack requires a stable trackId"});
    }
    if (findTrack(o.sequence, cmd.trackId)) {
        return fail(std::move(o.sequence), {index, "duplicate_track", cmd.trackId});
    }
    Track track;
    track.trackId = cmd.trackId;
    track.kind = cmd.kind;
    auto& dest = cmd.kind == TrackKind::Audio ? o.sequence.audioTracks : o.sequence.videoTracks;
    track.index = cmd.index >= 0 ? cmd.index : static_cast<int>(dest.size());
    dest.push_back(std::move(track));
    pushChange(o, "addTrack", {}, std::nullopt, std::nullopt, cmd.trackId);
    o.ok = true;
    return o;
}

ApplyOutcome applyUnlink(Sequence seq, const UnlinkClip& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* track = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &track);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!clip->linkGroupId) {
        o.ok = true;
        return o;
    }
    const auto group = *clip->linkGroupId;
    for (const auto* tracks : {&o.sequence.videoTracks, &o.sequence.audioTracks})
        for (const auto& t : *tracks)
            if (t.locked)
                for (const auto& c : t.clips)
                    if (c.linkGroupId == clip->linkGroupId)
                        return fail(std::move(o.sequence), {index, "track_locked", "linked track locked"});
    int n = 0;
    auto clear = [&](std::vector<Track>& tracks) {
        for (auto& t : tracks) {
            if (t.locked) continue;
            for (auto& c : t.clips) {
                if (c.linkGroupId && *c.linkGroupId == group) {
                    if (t.kind == TrackKind::Video) c.pictureOnly = true;
                    c.linkGroupId.reset();
                    ++n;
                    pushChange(o, "unlinkClip", c.clipId, c.timeline, c.timeline, t.trackId);
                }
            }
        }
    };
    clear(o.sequence.videoTracks);
    clear(o.sequence.audioTracks);
    if (n == 0) {
        return fail(std::move(o.sequence), {index, "track_locked", "linked clips are on locked tracks"});
    }
    o.ok = true;
    return o;
}

}  // namespace

ApplyOutcome applyCommand(Sequence sequence, const Command& command, int index) {
    return std::visit(
        [&](const auto& cmd) -> ApplyOutcome {
            using T = std::decay_t<decltype(cmd)>;
            if constexpr (std::is_same_v<T, EditTrack>) return editTrack(std::move(sequence),cmd,index);
            else if constexpr (std::is_same_v<T, SetMarker>) {
                if (cmd.frame<0 || cmd.frame>2147483647 || cmd.name.size()>512)
                    return fail(std::move(sequence),{index,"invalid_marker","标记位置无效或名称过长"});
                auto& marks=sequence.markers;
                auto id=cmd.id;
                if (id.empty()) {
                    for (const auto& m:marks) if (m.frame==cmd.frame) id=m.id;
                    if (id.empty()) id="mark-"+std::to_string(sequence.revision)+"-"+std::to_string(index);
                }
                if (!isStableId(id) || !validBinding(sequence,cmd) ||
                    (cmd.binding=="clip" && !findClip(sequence,cmd.clipId)->timeline.contains(cmd.frame)) ||
                    std::any_of(marks.begin(),marks.end(),[&](const auto& m){return m.frame!=cmd.frame && m.id==id;}))
                    return fail(std::move(sequence),{index,"invalid_marker","请检查标记归属和编号"});
                std::erase_if(marks,[&](const auto& m){return m.frame==cmd.frame;});
                if (!cmd.name.empty()) marks.push_back({cmd.frame,cmd.name,id,cmd.binding,cmd.clipId});
                std::sort(marks.begin(),marks.end(),[](const auto& a,const auto& b){return a.frame<b.frame;});
                ApplyOutcome o;
                pushChange(o,"setMarker",sequence.sequenceId,{},{},{});
                o.sequence=std::move(sequence);
                o.ok=true;
                return o;
            }
            else if constexpr (std::is_same_v<T, SetCaptions>) {
                ApplyOutcome o;
                const auto validColor=[](const std::string& color) {
                    return (color.size()==7 || color.size()==9) && color.front()=='#' &&
                        color.find_first_not_of("0123456789abcdefABCDEF",1)==std::string::npos;
                };
                for (const auto& c:cmd.cues) {
                    if (c.begin<0 || c.begin>=c.end || c.end>2147483647 || c.text.empty() ||
                        c.text.size()>65536 || c.language.empty() || c.size<8 || c.size>360 ||
                        c.x<0 || c.x>100 || c.layer<0 || c.layer>999 ||
                        (c.align!="left" && c.align!="center" && c.align!="right") ||
                        (c.role!="subtitle" && c.role!="title" && c.role!="text" && c.role!="name") ||
                        !validColor(c.color) || !validColor(c.outlineColor) || !validColor(c.backgroundColor) ||
                        c.backgroundRadius<0 || c.backgroundRadius>60 ||
                        c.y<0 || c.y>100 || c.spacing<0 || c.spacing>60 || c.outline<0 || c.outline>20)
                        return fail(std::move(sequence),{index,"invalid_caption","Check caption time, text and style"});
                }
                sequence.captions=cmd.cues;
                std::unordered_set<Id> ids;
                size_t serial=0;
                for (auto& cue:sequence.captions) {
                    if (cue.id.empty()) cue.id="cue-"+std::to_string(sequence.revision)+"-"+std::to_string(index)+"-"+std::to_string(serial++);
                    if (!isStableId(cue.id) || !ids.insert(cue.id).second || !validBinding(sequence,cue) ||
                        (cue.binding=="clip" && !findClip(sequence,cue.clipId)->timeline.containsRange({cue.begin,cue.end})))
                        return fail(std::move(sequence),{index,"invalid_caption","请检查字幕归属和编号"});
                }
                pushChange(o,"setCaptions",sequence.sequenceId,{},{},{});
                o.sequence=std::move(sequence);
                o.ok=true;
                return o;
            }
            else if constexpr (std::is_same_v<T, SetClipColor>) {
                ApplyOutcome o;
                Track* track=nullptr;
                auto* clip=requireClip(sequence,cmd.clipId,o.error,index,&track);
                if (!clip || !ensureUnlocked(*track,o.error,index)) return fail(std::move(sequence),o.error);
                if (!isClipLabelColor(cmd.labelColor))
                    return fail(std::move(sequence),{index,"invalid_clip_color","Unknown clip label color"});
                clip->labelColor=cmd.labelColor;
                pushChange(o,"setClipColor",clip->clipId,clip->timeline,clip->timeline,track->trackId);
                o.sequence=std::move(sequence);
                o.ok=true;
                return o;
            }
            else if constexpr (std::is_same_v<T, SetClipMembership>) {
                ApplyOutcome o;
                Track* track=nullptr;
                auto* clip=requireClip(sequence,cmd.clipId,o.error,index,&track);
                if (!clip || !ensureUnlocked(*track,o.error,index)) return fail(std::move(sequence),o.error);
                if ((cmd.groupId && !isStableId(*cmd.groupId)) || (cmd.linkGroupId && !isStableId(*cmd.linkGroupId))
                    || (cmd.pictureOnly && track->kind==TrackKind::Audio))
                    return fail(std::move(sequence),{index,"invalid_group","invalid group or audio routing"});
                clip->groupId=cmd.groupId;
                clip->linkGroupId=cmd.linkGroupId;
                clip->pictureOnly=cmd.pictureOnly;
                clip->enabled=cmd.enabled;
                pushChange(o,"setClipMembership",clip->clipId,clip->timeline,clip->timeline,track->trackId);
                o.sequence=std::move(sequence);
                o.ok=true;
                return o;
            } else if constexpr (std::is_same_v<T, SpliceRange>) return splice(std::move(sequence),cmd,index);
            else if constexpr (std::is_same_v<T, InsertClip>) return applyInsert(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, OverwriteClip>) return applyOverwrite(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, ReplaceClip>) return applyReplace(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, MoveClip>) return applyMove(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, SplitClip>) return applySplit(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, TrimClip>) return applyTrim(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, DeleteClip>) return applyDelete(std::move(sequence), cmd, index, false);
            else if constexpr (std::is_same_v<T, RippleDeleteClip>)
                return applyDelete(std::move(sequence), DeleteClip{cmd.clipId}, index, true);
            else if constexpr (std::is_same_v<T, SetAdjustments>) {
                for (const auto& t:sequence.videoTracks) if (t.locked) {
                    auto onLane=[&](auto list) {
                        std::erase_if(list,[&](const auto& a){return a.trackId!=t.trackId;});
                        return list;
                    };
                    if (onLane(sequence.adjustments)!=onLane(cmd.adjustments))
                        return fail(std::move(sequence),{index,"track_locked","请先解锁调整图层所在轨道"});
                }
                std::unordered_set<Id> ids;
                for (const auto& a:cmd.adjustments) {
                    const auto& v=a.transform;
                    auto* lane=findTrack(sequence,a.trackId);
                    if (!lane || lane->kind!=TrackKind::Video || !isStableId(a.id) || !ids.insert(a.id).second ||
                        a.begin<0 || a.end<=a.begin || a.end>INT32_MAX || !validGrade(v) || !validEffects(v.effects) ||
                        !v.effects.shape.empty() || !v.effects.chroma.empty() || v.effects.blend!="normal" ||
                        v.scale!=1 || v.rotationDeg || v.x || v.y || v.opacity!=1 || !v.keys.empty() ||
                        v.fill || v.flip || v.mirror || v.fadeIn || v.fadeOut || !v.background.empty() || !v.transition.id.empty())
                        return fail(std::move(sequence),{index,"invalid_adjustment","检查调整图层的编号、视频轨、区间和校色参数"});
                }
                sequence.adjustments=cmd.adjustments;
                ApplyOutcome o;
                o.ok=true;
                pushChange(o,"setAdjustments",sequence.sequenceId,{},{},{});
                o.sequence=std::move(sequence);
                return o;
            }
            else if constexpr (std::is_same_v<T, SetTransform>) return applySetTransform(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, SetAudioParams>) return applySetAudio(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, SetSpeedCurve>) return applySetSpeedCurve(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, SetTrackLock>) return applyLock(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, SetTrackMute>) return applyMute(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, SetTrackGain>) return applyGain(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, SetMasterGain>) {
                if (!std::isfinite(cmd.gainDb) || cmd.gainDb< -96 || cmd.gainDb>24)
                    return fail(std::move(sequence),{index,"invalid_gain","请检查总线增益"});
                ApplyOutcome out;
                out.sequence=std::move(sequence);
                out.sequence.masterGainDb=cmd.gainDb;
                pushChange(out,"setMasterGain",{},std::nullopt,std::nullopt,{});
                out.ok=true;
                return out;
            }
            else if constexpr (std::is_same_v<T, AddTrack>) return applyAddTrack(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, UnlinkClip>) return applyUnlink(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, AddNote>) {
                if (!isStableId(cmd.id) || !validNoteRange(cmd.begin, cmd.end) || cmd.text.size() > kMaxNoteTextBytes)
                    return fail(std::move(sequence), {index, "invalid_note", "请检查便签编号、时间范围或文字长度"});
                if (std::any_of(sequence.notes.begin(), sequence.notes.end(), [&](const TimelineNote& n){ return n.id == cmd.id; }))
                    return fail(std::move(sequence), {index, "duplicate_note", "便签编号已存在"});
                sequence.notes.push_back({cmd.id, cmd.begin, cmd.end, cmd.text});
                sortNotes(sequence.notes);
                ApplyOutcome o;
                o.ok = true;
                pushChange(o, "addNote", cmd.id, std::nullopt, HalfOpenRange{cmd.begin, cmd.end}, "notes");
                o.sequence = std::move(sequence);
                return o;
            }
            else if constexpr (std::is_same_v<T, SetNoteRange>) {
                if (!validNoteRange(cmd.begin, cmd.end))
                    return fail(std::move(sequence), {index, "invalid_note", "便签时间范围无效（至少 1 帧，起点 >= 0）"});
                auto it = std::find_if(sequence.notes.begin(), sequence.notes.end(), [&](const TimelineNote& n){ return n.id == cmd.id; });
                if (it == sequence.notes.end())
                    return fail(std::move(sequence), {index, "note_not_found", "未找到指定便签: " + cmd.id});
                const HalfOpenRange before{it->begin, it->end};
                it->begin = cmd.begin;
                it->end = cmd.end;
                sortNotes(sequence.notes);
                ApplyOutcome o;
                o.ok = true;
                pushChange(o, "setNoteRange", cmd.id, before, HalfOpenRange{cmd.begin, cmd.end}, "notes");
                o.sequence = std::move(sequence);
                return o;
            }
            else if constexpr (std::is_same_v<T, SetNoteText>) {
                if (cmd.text.size() > kMaxNoteTextBytes)
                    return fail(std::move(sequence), {index, "invalid_note", "便签文字超出长度上限"});
                auto it = std::find_if(sequence.notes.begin(), sequence.notes.end(), [&](const TimelineNote& n){ return n.id == cmd.id; });
                if (it == sequence.notes.end())
                    return fail(std::move(sequence), {index, "note_not_found", "未找到指定便签: " + cmd.id});
                it->text = cmd.text;
                const HalfOpenRange span{it->begin, it->end};
                ApplyOutcome o;
                o.ok = true;
                pushChange(o, "setNoteText", cmd.id, span, span, "notes");
                o.sequence = std::move(sequence);
                return o;
            }
            else if constexpr (std::is_same_v<T, DeleteNote>) {
                auto it = std::find_if(sequence.notes.begin(), sequence.notes.end(), [&](const TimelineNote& n){ return n.id == cmd.id; });
                if (it == sequence.notes.end())
                    return fail(std::move(sequence), {index, "note_not_found", "未找到指定便签: " + cmd.id});
                const HalfOpenRange before{it->begin, it->end};
                sequence.notes.erase(it);
                ApplyOutcome o;
                o.ok = true;
                pushChange(o, "deleteNote", cmd.id, before, std::nullopt, "notes");
                o.sequence = std::move(sequence);
                return o;
            }
            else {
                ApplyOutcome o;
                o.ok = false;
                o.sequence = std::move(sequence);
                o.error = {index, "unsupported", "unknown command"};
                return o;
            }
        },
        command);
}

ApplyOutcome applyBatch(Sequence sequence,const std::vector<Command>& operations,const StepObserver& observe,const SoundProbe& hasSound) {
    ApplyOutcome all;
    all.ok = true;
    all.sequence = sequence;
    std::vector<HalfOpenRange> cuts;
    const bool rippleSelection=!operations.empty() && std::all_of(operations.begin(),operations.end(),
        [](const auto& op){return std::holds_alternative<RippleDeleteClip>(op);});
    if (rippleSelection) {
        for (const auto& op:operations)
            if (const auto* c=findClip(sequence,std::get<RippleDeleteClip>(op).clipId)) cuts.push_back(c->timeline);
        std::sort(cuts.begin(),cuts.end(),[](auto a,auto b){return a.begin<b.begin;});
        size_t n=0;
        for (auto span:cuts) {
            if (n && cuts[n-1].end>=span.begin) cuts[n-1].end=std::max(cuts[n-1].end,span.end);
            else cuts[n++]=span;
        }
        cuts.resize(n);
    }
    std::unordered_set<Id> noteTextSeen;
    for (int i = 0; i < static_cast<int>(operations.size()); ++i) {
        if (const auto* nt = std::get_if<SetNoteText>(&operations[i]); nt && !noteTextSeen.insert(nt->id).second)
            return fail(std::move(sequence), {i, "duplicate_note", "duplicate setNoteText for note " + nt->id});
        const auto* replace=std::get_if<ReplaceClip>(&operations[i]);
        auto step = replace ? applyReplace(all.sequence,*replace,i,hasSound) : applyCommand(all.sequence,operations[i],i);
        if (!step.ok) {
            step.changes.clear();
            step.newClipIds.clear();
            // Caller discards `step.sequence` and keeps the pre-batch snapshot.
            return step;
        }
        if (rippleSelection) {
            step.sequence.captions=sequence.captions;
            step.sequence.markers=sequence.markers;
            step.sequence.adjustments=sequence.adjustments;
            step.sequence.nested=sequence.nested;
            if (i+1==operations.size())
                for (auto it=cuts.rbegin();it!=cuts.rend();++it) {
                    if (!rippleNested(step.sequence,it->end,-it->duration()))
                        return fail(std::move(sequence),{i,"nested_boundary","请先移动或解散重叠的复合片段"});
                    rippleAnnotations(step.sequence,it->end,-it->duration());
                }
        }
        const bool last=i+1==operations.size();
        const auto& operation=operations[i];
        if (last || (!rippleSelection && (std::holds_alternative<SplitClip>(operation) ||
            std::holds_alternative<SpliceRange>(operation) || std::holds_alternative<MoveClip>(operation) ||
            std::holds_alternative<TrimClip>(operation) || std::holds_alternative<InsertClip>(operation) ||
            std::holds_alternative<RippleDeleteClip>(operation) || std::holds_alternative<SetSpeedCurve>(operation))))
            followClips(sequence,rippleSelection ? sequence : all.sequence,step.sequence,&operation,last);
        if (last) {
            for (const auto& a:step.sequence.adjustments) {
                const auto* t=findTrack(step.sequence,a.trackId);
                if (!t || a.end>INT32_MAX || hasCollision(*t,{a.begin,a.end},{}) ||
                    std::any_of(step.sequence.adjustments.begin(),step.sequence.adjustments.end(),[&](const auto& b){
                        return a.trackId==b.trackId && a.id!=b.id && a.begin<b.end && b.begin<a.end;
                    })) return fail(std::move(sequence),{i,"adjustment_collision","调整图层和片段不能在同一视频轨重叠"});
            }
            for (auto* lanes:{&step.sequence.videoTracks,&step.sequence.audioTracks})
                for (auto& track:*lanes) for (auto& c:track.clips) {
                    auto& fx=c.transform.transition;
                    if (fx.id.empty()) continue;
                    auto* next=findClip(step.sequence,fx.incoming);
                    if (!next || next->trackId!=c.trackId || next->timeline.begin!=c.timeline.end) {
                        fx={};
                        continue;
                    }
                    if (fx.frames<=0 || fx.frames>c.timeline.duration() ||
                        (!fx.still && ticksToProjectFrame(next->sourceStart.pts,next->sourceStart.timeBase,sequence.frameRate)<fx.frames))
                        return fail(std::move(sequence),{i,"insufficient_headroom","请先缩短转场或调整源入点"});
                }
        }
        if (observe) observe(operations[i],all.sequence,step.sequence);
        all.sequence = std::move(step.sequence);
        all.changes.insert(all.changes.end(), step.changes.begin(), step.changes.end());
        all.newClipIds.insert(all.newClipIds.end(), step.newClipIds.begin(), step.newClipIds.end());
    }
    auto& marks=all.sequence.markers;
    std::sort(marks.begin(),marks.end(),[](const auto& a,const auto& b){return a.frame<b.frame;});
    for (const auto& cue:all.sequence.captions) if (cue.end>INT32_MAX)
        return fail(std::move(sequence),{-1,"invalid_caption","字幕超出时间线"});
    for (size_t i=0;i<marks.size();++i)
        if (marks[i].frame>INT32_MAX || (i && marks[i-1].frame==marks[i].frame))
            return fail(std::move(sequence),{-1,"marker_collision","标记冲突，请调整位置或归属"});
    return all;
}

}  // namespace manduo
