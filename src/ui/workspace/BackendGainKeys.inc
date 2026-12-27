// Audio keys use the same absolute source-frame grid as export, including
// after a trim, a split or a speed change. Only the displayed x is clip-local.
namespace {
using GainRange = std::pair<int64_t,int64_t>;

void clearGainRange(manduo::MotionKey& key) {
    if (auto v=key.propCurves.find("volume"); v!=key.propCurves.end())
        v->second.gainRangeBegin=v->second.gainRangeEnd=-1;
}

// Resolve before filtering trimmed keys. Searching visible slopes alone can
// incorrectly join the recovery of one dip to the start of the next one.
std::map<GainRange,GainRange> gainRampPairs(const manduo::Transform& curve) {
    const auto& keys=curve.keys;
    std::map<GainRange,GainRange> pairs;
    if (keys.size()<4) return pairs;
    auto volume=[](const manduo::MotionKey& k)->const manduo::PropertyCurve* {
        const auto it=k.propCurves.find("volume");
        return it==k.propCurves.end()?nullptr:&it->second;
    };
    for (const auto& k:keys) {
        const auto* v=volume(k);
        if (!v || v->gainRangeBegin<0 || k.frame<=v->gainRangeBegin || k.frame>=v->gainRangeEnd) continue;
        auto& p=pairs[{v->gainRangeBegin,v->gainRangeEnd}];
        if (!p.first) p.first=k.frame;
        else p.second=p.second ? -1 : k.frame;
    }
    auto present=[&](int64_t f) {
        const auto k=std::lower_bound(keys.begin(),keys.end(),f,
            [](const auto& key,int64_t frame){return key.frame<frame;});
        return k!=keys.end() && k->frame==f;
    };
    std::erase_if(pairs,[&](const auto& entry) {
        return entry.second.second<=entry.second.first || !present(entry.first.first) || !present(entry.first.second);
    });
    // Old range edits left easeInOut on A and C without a manual preset.
    // Consume the whole group, allowing the next group to start at D.
    auto automatic=[&](const auto& k) {
        const auto* v=volume(k);
        return v && v->curve=="easeInOut" && v->lastPreset.empty();
    };
    auto tagged=[&](const auto& k) {
        const auto* v=volume(k);
        return v && v->gainRangeBegin>=0;
    };
    for (size_t i=0;i+3<keys.size();++i) {
        const auto& a=keys[i]; const auto& b=keys[i+1];
        const auto& c=keys[i+2]; const auto& d=keys[i+3];
        if (tagged(a) || tagged(b) || tagged(c) || tagged(d)) continue;
        if (automatic(a) && !automatic(b) && automatic(c)) {
            pairs.emplace(GainRange{a.frame,d.frame},GainRange{b.frame,c.frame});
            i+=2;
        }
    }
    return pairs;
}

manduo::PropertyCurve& gainProperty(manduo::MotionKey& k) {
    return k.propCurves.try_emplace("volume",manduo::PropertyCurve{
        {},{},k.outHandle,k.inHandle}).first->second;
}

// Only expose the one-parameter family we can edit losslessly. In particular,
// do not replace artist-drawn handles or custom curves from splitting a ramp.
std::optional<double> gainBend(const manduo::MotionKey& a,const manduo::MotionKey& b) {
    const auto left=a.propCurves.find("volume"),right=b.propCurves.find("volume");
    if (left==a.propCurves.end()) return {};
    if (left->second.curve=="easeInOut") return 0.;
    if (left->second.curve!="custom" || right==b.propCurves.end()) return {};
    const auto& out=left->second.outHandle;
    const auto& in=right->second.inHandle;
    const auto third=double(b.frame-a.frame)/3.;
    if (std::abs(out.du-third)>1e-7 || std::abs(in.du+third)>1e-7 ||
        !(out.dv>=0 && out.dv<=1 && in.dv>=-1 && in.dv<=0) || (out.dv && in.dv)) return {};
    return out.dv+in.dv;
}

void setGainBend(manduo::MotionKey& a,manduo::MotionKey& b,double bend) {
    // With uniform time handles, the two extremes are u³ and 1-(1-u)³.
    // Interpolate toward smoothstep at zero without exceeding either gain.
    const auto third=double(b.frame-a.frame)/3.;
    auto& left=gainProperty(a);
    left.curve=bend==0 ? "easeInOut" : "custom";
    left.outHandle={third,std::max(0.,bend)};
    gainProperty(b).inHandle={-third,std::min(0.,bend)};
}

struct GainSlope {
    GainRange edges,inner;
    double bend;
    bool entering;
};

std::map<int64_t,GainSlope> gainSlopes(const manduo::Transform& curve,
                                      const std::map<GainRange,GainRange>& pairs) {
    std::map<int64_t,GainSlope> slopes;
    const auto& keys=curve.keys;
    for (const auto& [edges,inner]:pairs) {
        // A pre-existing key inside the fade remains a fixed boundary.
        auto add=[&](int64_t begin,int64_t end,bool entering) {
            auto i=std::lower_bound(keys.begin(),keys.end(),begin,
                [](const auto& k,int64_t f){ return k.frame<f; });
            for (;i!=keys.end() && i->frame<end;++i) {
                const auto next=std::next(i);
                if (next==keys.end() || next->frame>end) break;
                if (const auto bend=gainBend(*i,*next))
                    slopes.emplace(i->frame,GainSlope{edges,inner,*bend,entering});
            }
        };
        add(edges.first,inner.first,true);
        add(inner.second,edges.second,false);
    }
    return slopes;
}

#include "GainKeyInsert.inc"

struct GainKeyGrid {
    const manduo::Clip& clip;
    int64_t origin;
    std::optional<manduo::SpeedMap> speed;
    GainKeyGrid(const manduo::Clip& c, manduo::Rational rate)
        : clip(c), origin(manduo::ticksToProjectFrame(c.sourceStart.pts,c.sourceStart.timeBase,rate)) {
        if (c.speed && !c.speed->keys.empty()) {
            const auto first=manduo::ticksToProjectFrameDouble(c.sourceStart.pts,c.sourceStart.timeBase,rate);
            const auto end=manduo::ticksToProjectFrameDouble(c.sourceEnd.pts,c.sourceEnd.timeBase,rate);
            speed.emplace(c.speed,first,end);
        }
    }
    double source(double t) const { return speed ? speed->sourceAtTimeline(t) : origin+t; }
    double local(double u) const { return speed ? speed->timelineAtSource(u) : u-origin; }

    // Index a complete A-B-C-D by B, before trimming the projected points.
    // A shared boundary belongs to both edits and cannot move with just one.
    std::set<int64_t> groups(const manduo::Transform& curve,
                             std::map<GainRange,GainRange> ranges) const {
        const auto& keys=curve.keys;
        std::set<int64_t> result;
        if (keys.size()<4) return result;
        for (const auto& key:keys) {
            const auto v=key.propCurves.find("volume");
            if (v==key.propCurves.end() || v->second.gainRangeBegin<0) continue;
            // Reserve incomplete ranges too, so deleting a point cannot
            // cause its neighbours to be mistaken for a manual group.
            ranges.try_emplace(GainRange{v->second.gainRangeBegin,v->second.gainRangeEnd},GainRange{-1,-1});
        }
        const auto visible=[&](size_t i) {
            return local(keys[i].frame)>=0 && local(keys[i+3].frame)<clip.timeline.duration();
        };
        auto manual=[&](size_t begin,size_t end) {
            // A stand-alone manual quartet may slope. For several unmarked
            // groups only accept complete, separate dips or boosts.
            if ((end-begin)%4) return;
            for (auto i=begin;i<end;i+=4) {
                const auto level=keys[i].gainDb;
                if (end-begin>4 && (keys[i+3].gainDb!=level ||
                    (keys[i+1].gainDb-level)*(keys[i+2].gainDb-level)<=0)) continue;
                if (visible(i)) result.insert(keys[i+1].frame);
            }
        };
        size_t i=0;
        int64_t reserved=-1;
        for (auto it=ranges.begin();it!=ranges.end();++it) {
            const auto& [edge,inner]=*it;
            const auto begin=i;
            while (i<keys.size() && keys[i].frame<edge.first) ++i;
            manual(begin,i);
            const auto j=i;
            while (i<keys.size() && keys[i].frame<=edge.second) ++i;
            const auto next=std::next(it);
            if (edge.first>reserved && (next==ranges.end() || next->first.first>edge.second) &&
                i-j==4 && keys[j].frame==edge.first && keys[j+3].frame==edge.second &&
                keys[j+1].frame==inner.first && keys[j+2].frame==inner.second && visible(j))
                result.insert(inner.first);
            reserved=std::max(reserved,edge.second);
        }
        manual(i,keys.size());
        return result;
    }

    // One source offset preserves every span and both normalised handles.
    // Bound it to the same uniform-speed region so the *heard* durations
    // cannot stretch when the clip contains speed ramps or held frames.
    double slide(manduo::Transform& curve,size_t b,double at,double offset,
                 int64_t first,int64_t last) const {
        auto& keys=curve.keys;
        const auto a=keys[b-1].frame, d=keys[b+2].frame;
        if (b>1) first=std::max(first,keys[b-2].frame+1);
        if (b+3<keys.size()) last=std::min(last,keys[b+3].frame-1);
        if (speed) {
            const double rate=speed->speedAtTimeline(at);
            if (rate<=0.) return 0.;
            // Test each speed interval separately. A varying interval
            // cannot be crossed even when its average speed matches.
            for (const auto& k:clip.speed->keys) {
                if (k.holdFrames<=0) continue;
                if (k.source<a) first=std::max(first,int64_t(std::floor(k.source))+1);
                else if (k.source>d) last=std::min(last,int64_t(std::ceil(k.source))-1);
                else return 0.;
            }
            auto bound=[&](double from,double to) {
                if (to<=from) return;
                if (std::abs(speed->speedAtSource(from+(to-from)*.25)-rate)<1e-9 &&
                    std::abs(speed->speedAtSource(from+(to-from)*.75)-rate)<1e-9 &&
                    std::abs(local(to)-local(from)-(to-from)/rate)<1e-6) return;
                if (to<=a) first=std::max(first,int64_t(std::ceil(to)));
                else if (from>=d) last=std::min(last,int64_t(std::floor(from)));
                else last=d-1; // A varying interval already overlaps this group.
            };
            double from=first;
            for (const auto& k:clip.speed->keys) {
                if (k.source<=from || k.source>last) continue;
                bound(from,k.source);
                from=k.source;
            }
            bound(from,last);
        }
        if (first>a || last<d) return 0.;
        const double t=std::clamp(at+offset,0.,double(clip.timeline.duration()));
        const auto delta=std::clamp<int64_t>(std::llround(source(t)-source(at)),first-a,last-d);
        if (!delta) return 0.;
        const double applied=local(a+delta)-local(a);
        if (speed) for (size_t j=b;j<=b+2;++j) {
            const auto frame=keys[j].frame;
            if (std::abs(local(frame+delta)-local(frame)-applied)>1e-6) return 0.;
        }
        for (size_t j=b-1;j<=b+2;++j) {
            auto& key=keys[j];
            key.frame+=delta;
            const auto v=key.propCurves.find("volume");
            if (v!=key.propCurves.end() && v->second.gainRangeBegin==a && v->second.gainRangeEnd==d) {
                v->second.gainRangeBegin+=delta;
                v->second.gainRangeEnd+=delta;
            }
        }
        return applied;
    }

    struct CopyPreview {
        double offset{};
        GainRange frames{-1,-1};
        QString error;
    };

    CopyPreview copyGroup(manduo::Transform& curve,size_t b,double at,double offset,
                          int64_t first,int64_t last,const std::set<int64_t>& originalGroups) const {
        auto& keys=curve.keys;
        const auto a=keys[b-1].frame,d=keys[b+2].frame;
        const auto outside=QStringLiteral("超出片段范围");
        if (at+offset<0 || at+offset>=clip.timeline.duration())
            return {offset,{-1,-1},outside};
        const auto delta=std::llround(source(at+offset)-source(at));
        const GainRange target{a+delta,d+delta};
        if (target.first<first || target.second>last)
            return {offset,{-1,-1},outside};

        // Isolate the four source keys so that the ordinary slide's speed
        // and duration checks apply without clamping to intervening keys.
        manduo::Transform duplicate;
        duplicate.keys.assign(keys.begin()+b-1,keys.begin()+b+3);
        const auto applied=slide(duplicate,1,at,offset,first,last);
        if (duplicate.keys.front().frame!=target.first)
            return {offset,{-1,-1},QStringLiteral("变速区无法保持过渡时长")};
        const auto placed=placeCopy(curve,duplicate,applied);
        if (!placed.error.isEmpty()) return placed;
        const auto after=groups(curve,gainRampPairs(curve));
        if (!after.contains(duplicate.keys[1].frame) ||
            !std::includes(after.begin(),after.end(),originalGroups.begin(),originalGroups.end())) {
            curve=clip.transform;
            return {applied,{-1,-1},QStringLiteral("与已有关键帧重叠")};
        }
        return placed;
    }

    // Sample all guards before inserting any new group. Otherwise the mixer
    // can extend one group's last key into the next group's outside level.
    bool protectGroup(manduo::Transform& curve,const manduo::Transform& duplicate,
                      const std::set<int64_t>& planned,const manduo::Transform& baseline) const {
        const auto& keys=baseline.keys;
        const auto pos=std::lower_bound(keys.begin(),keys.end(),duplicate.keys.front().frame,
            [](const auto& k,int64_t frame){ return k.frame<frame; });
        const bool changing=pos!=keys.begin() && pos!=keys.end() && std::prev(pos)->gainDb!=pos->gainDb;
        for (const int i:{0,3}) {
            const auto& edge=duplicate.keys[i];
            const auto f=edge.frame+(i==0 ? -1 : 1);
            if (f<0 || local(f)<0 || local(f)>=clip.timeline.duration() || planned.contains(f)) continue;
            if (changing || std::abs(manduo::motionAt(baseline,edge.frame).gainDb-edge.gainDb)>1e-7)
                if (!insertGainPoint(curve,f)) return false;
        }
        return true;
    }

    CopyPreview placeCopy(manduo::Transform& curve,manduo::Transform& duplicate,double offset) const {
        auto& keys=curve.keys;
        const GainRange target{duplicate.keys.front().frame,duplicate.keys.back().frame};
        const auto occupied=QStringLiteral("与已有关键帧重叠");
        // Test the entire destination, not the path to it. A free space
        // beyond another group is valid, a gap inside a group is not.
        const auto pos=std::lower_bound(keys.begin(),keys.end(),target.first,
            [](const auto& k,int64_t frame){ return k.frame<frame; });
        if (pos!=keys.end() && pos->frame<=target.second)
            return {offset,{-1,-1},occupied};
        for (const auto& key:keys) {
            auto it=key.propCurves.find("volume");
            if (it!=key.propCurves.end() && it->second.gainRangeBegin>=0 &&
                it->second.gainRangeBegin<=target.second && it->second.gainRangeEnd>=target.first)
                return {offset,{-1,-1},occupied};
        }

        // Give even a manual copy its own anchors. The source quartet
        // must remain byte-for-byte intact and independently editable.
        for (int i:{1,2}) {
            auto& volume=gainProperty(duplicate.keys[i]);
            volume.gainRangeBegin=target.first;
            volume.gainRangeEnd=target.second;
        }
        keys.insert(pos,duplicate.keys.begin(),duplicate.keys.end());
        return {offset,target,{}};
    }

    // A source-frame Bézier can be rescaled exactly within a constant-rate
    // interval. A hold or speed ramp would change its shape in timeline time.
    bool constantRate(int64_t a,int64_t d) const {
        if (!speed) return true;
        const auto rate=speed->speedAtSource((double(a)+d)/2.);
        if (rate<=0.) return false;
        double start=a;
        auto uniform=[&](double end) {
            const auto from=start;
            start=end;
            return end<=from || (std::abs(speed->speedAtSource(from+(end-from)*.25)-rate)<1e-9 &&
                std::abs(speed->speedAtSource(from+(end-from)*.75)-rate)<1e-9 &&
                std::abs(local(end)-local(from)-(end-from)/rate)<1e-6);
        };
        for (const auto& k:clip.speed->keys) {
            if (k.source<a || k.source>d) continue;
            if (k.holdFrames>0 || !uniform(k.source)) return false;
        }
        return uniform(d);
    }

    CopyPreview mapGroup(manduo::Transform& duplicate,const GainKeyGrid& from,
                         const manduo::MotionKey* src,double at,double offset,int64_t first,int64_t last) const {
        auto reject=[&](const QString& error){ return CopyPreview{offset,{-1,-1},error}; };
        if (at<=from.local(src[1].frame) || at>=from.local(src[2].frame))
            return reject(QStringLiteral("请从中段拖动"));
        const auto outside=QStringLiteral("超出片段范围");
        const auto stretch=QStringLiteral("变速区无法保持过渡时长");
        const double shift=from.clip.timeline.begin-clip.timeline.begin+offset;
        const double start=from.local(src[0].frame)+shift;
        if (start<0 || at+shift<0 || at+shift>=clip.timeline.duration() ||
            from.local(src[3].frame)+shift>=clip.timeline.duration()) return reject(outside);
        if (!from.constantRate(src[0].frame,src[3].frame)) return reject(stretch);

        const auto a=std::llround(source(start));
        if (a<first || a>last) return reject(outside);
        const double snapped=local(a)-from.local(src[0].frame);
        for (int i=0;i<4;++i) {
            const auto time=from.local(src[i].frame)+snapped;
            if (time< -1e-7 || time>=clip.timeline.duration()) return reject(outside);
            const auto f=std::llround(source(time));
            if (f<first || f>last) return reject(outside);
            if ((i && f<=duplicate.keys.back().frame) || std::abs(local(f)-time)>1e-6) return reject(stretch);
            auto k=manduo::motionAt(clip.transform,f);
            k.frame=f;
            // Take only volume from the source. The target keeps its pan,
            // clip trim, static gain and any non-volume properties.
            k.propCurves.erase("volume");
            k.gainDb=src[i].gainDb+(from.clip.audio.gainDb-clip.audio.gainDb);
            if (!std::isfinite(k.gainDb) || k.gainDb < -96 || k.gainDb > 24)
                return reject(QStringLiteral("超出目标片段音量范围"));
            duplicate.keys.push_back(std::move(k));
        }
        if (!constantRate(a,duplicate.keys.back().frame)) return reject(stretch);
        const CopyPreview mapped{snapped+clip.timeline.begin-from.clip.timeline.begin,
                                 {a,duplicate.keys.back().frame},{}};
        if (clip.clipId==from.clip.clipId && mapped.frames.second-a==src[3].frame-src[0].frame) {
            for (int i=0;i<4;++i) {
                duplicate.keys[i]=src[i];
                duplicate.keys[i].frame+=a-src[0].frame;
            }
            return mapped;
        }
        // Mirror motionAt's per-segment fallback. The incoming handle of
        // the right key is chosen by the left key's volume override.
        for (int i=0;i<3;++i) {
            const auto& l=src[i];
            const auto& r=src[i+1];
            auto& left=gainProperty(duplicate.keys[i]);
            auto& right=gainProperty(duplicate.keys[i+1]);
            const auto lv=l.propCurves.find("volume"),rv=r.propCurves.find("volume");
            const bool specific=lv!=l.propCurves.end() && !lv->second.curve.empty();
            left.curve=specific ? lv->second.curve : l.curve;
            left.lastPreset=specific ? lv->second.lastPreset : l.lastPreset;
            if (left.curve.empty()) left.curve=l.easing=="smooth" ? "easeInOut" :
                (l.easing=="hold" ? "hold" : "linear");
            left.outHandle=specific ? lv->second.outHandle : l.outHandle;
            right.inHandle=specific && rv!=r.propCurves.end() ? rv->second.inHandle : r.inHandle;
            const auto ratio=double(duplicate.keys[i+1].frame-duplicate.keys[i].frame)/(r.frame-l.frame);
            left.outHandle.du*=ratio;
            right.inHandle.du*=ratio;
        }
        gainProperty(duplicate.keys.back()).curve="linear";
        return mapped;
    }

    // Remove an intact quartet only after the destination has accepted it.
    // A bare clip returns to its static gain. Existing neighbour keys,
    // including the guards of a previous cross-clip drop, stay in place.
    bool liftGroup(manduo::Transform& curve,int64_t inner) const {
        auto& keys=curve.keys;
        const auto b=std::lower_bound(keys.begin(),keys.end(),inner,
            [](const auto& k,int64_t f){return k.frame<f;});
        if (b==keys.begin() || keys.end()-b<3 || b->frame!=inner) return false;
        const auto a=b-1,d=b+2;
        // Older projects can have shared motion and audio keys. Never
        // delete a different property's animation as part of a volume move.
        for (auto p=a;p<=d;++p) {
            if (p->scale!=curve.scale || p->rotationDeg!=curve.rotationDeg ||
                p->x!=curve.x || p->y!=curve.y || p->opacity!=curve.opacity ||
                std::any_of(p->propCurves.begin(),p->propCurves.end(),
                    [](const auto& prop){ return prop.first!="volume"; })) return false;
        }
        const bool left=a!=keys.begin(),right=d+1!=keys.end();
        const bool changeLeft=left && a->frame-(a-1)->frame>1 && (a-1)->gainDb!=a->gainDb;
        const bool changeRight=right && (d+1)->frame-d->frame>1 && (d+1)->gainDb!=d->gainDb;
        const bool changingBridge=left && right && (a-1)->gainDb!=(d+1)->gainDb &&
            (a->frame-(a-1)->frame>1 || (d+1)->frame-d->frame>1);
        if (changeLeft || changeRight || changingBridge) {
            // The two exterior ramps use A.in and D.out. Preserve them and
            // bridge A to D without retaining the departing dip's easing.
            auto& volume=gainProperty(*a);
            volume.curve="linear";
            volume.lastPreset.clear();
            volume.outHandle={};
            clearGainRange(*a);
            clearGainRange(*d);
            keys.erase(b,d);
        } else {
            keys.erase(a,d+1);
        }
        return true;
    }

    CopyPreview placeGroups(manduo::Transform& curve,const GainKeyGrid& from,
                            std::optional<manduo::Transform>& sourceEdit,const QVariantList& selection,
                            int64_t inner,double at,double offset,int64_t first,int64_t last,
                            bool copying,std::set<int64_t>& highlights) const {
        auto reject=[&](const QString& error){ return CopyPreview{offset,{-1,-1},error}; };
        const auto invalid=QStringLiteral("请重新框选完整的音量组");
        const auto& original=from.clip.transform;
        const auto& keys=original.keys;
        const auto available=from.groups(original,gainRampPairs(original));
        if (!available.contains(inner) || selection.size()==1 || size_t(selection.size())>available.size())
            return reject(invalid);
        std::vector<int64_t> chosen;
        if (selection.isEmpty()) chosen.push_back(inner);
        for (const auto& value:selection) {
            bool ok=false;
            const auto frame=value.toLongLong(&ok);
            if (!ok || value.toDouble()!=double(frame) || !available.contains(frame) ||
                (!chosen.empty() && frame<=chosen.back())) return reject(invalid);
            chosen.push_back(frame);
        }
        const auto grabbed=std::lower_bound(chosen.begin(),chosen.end(),inner);
        if (grabbed==chosen.end() || *grabbed!=inner) return reject(invalid);
        const size_t pivot=grabbed-chosen.begin();
        const bool same=clip.clipId==from.clip.clipId;
        struct Part {
            size_t begin;
            manduo::Transform mapped;
        };
        std::vector<Part> parts(chosen.size());
        // Snap once, at the grabbed quartet. Other groups must be exactly
        // representable at this displacement, including the intervening gaps.
        double applied=offset;
        for (size_t n=0;n<chosen.size();++n) {
            const auto i=(pivot+n)%chosen.size();
            const auto b=std::lower_bound(keys.begin(),keys.end(),chosen[i],
                [](const auto& k,int64_t f){return k.frame<f;});
            auto& part=parts[i];
            part.begin=size_t(b-keys.begin())-1;
            const double hit=n==0 ? at : (from.local(b->frame)+from.local((b+1)->frame))*.5;
            const auto proposal=mapGroup(part.mapped,from,&keys[part.begin],hit,applied,first,last);
            if (!proposal.error.isEmpty()) return reject(proposal.error);
            if (!n) applied=proposal.offset;
            else if (std::abs(proposal.offset-applied)>1e-6)
                return reject(QStringLiteral("目标变速无法保持组间距"));
        }
        if (same && !copying && std::abs(applied)<1e-7) return {};

        // Vacate every selected position before testing same-clip drops.
        // Unselected keys in a gap never participate in the move.
        auto keep=groups(curve,gainRampPairs(curve));
        if (same && !copying) {
            for (auto it=parts.rbegin();it!=parts.rend();++it) {
                const auto a=curve.keys.begin()+it->begin;
                keep.erase((a+1)->frame);
                curve.keys.erase(a,a+4);
            }
        }
        for (const auto& part:parts)
            for (const auto& k:part.mapped.keys) highlights.insert(k.frame);
        if (!same) {
            for (const auto& part:parts)
                if (!protectGroup(curve,part.mapped,highlights,clip.transform))
                    return reject(QStringLiteral("无法保留目标两侧音量"));
        }
        for (auto& part:parts) {
            const auto placed=placeCopy(curve,part.mapped,applied);
            if (!placed.error.isEmpty()) return reject(placed.error);
            keep.insert(part.mapped.keys[1].frame);
        }
        const auto after=groups(curve,gainRampPairs(curve));
        if (!std::includes(after.begin(),after.end(),keep.begin(),keep.end()))
            return reject(QStringLiteral("与已有关键帧重叠"));
        if (sourceEdit) {
            for (const auto b:chosen)
                if (!from.liftGroup(*sourceEdit,b))
                    return reject(QStringLiteral("无法保留原片段的其他关键帧"));
            const auto remaining=from.groups(*sourceEdit,gainRampPairs(*sourceEdit));
            for (const auto b:available)
                if (!std::binary_search(chosen.begin(),chosen.end(),b) && !remaining.contains(b))
                    return reject(QStringLiteral("无法保留原片段的其他关键帧"));
        }
        return {applied,{-1,-1},{}};
    }

    // Select in timeline time, then quantize the four anchors on the same
    // source grid used by the live mix and by export. Keep both fades inside.
    bool adjustRange(manduo::Transform& curve, double begin, double end, double ramp,
                     int64_t first, int64_t last, double delta) const {
        if (begin<0 || end>clip.timeline.duration() || begin>=end) return false;
        const auto a=std::max<int64_t>(first,std::ceil(source(begin)-1e-7));
        const auto d=std::min<int64_t>(last,std::floor(source(end)+1e-7));
        if (d-a<3) return false;
        ramp=std::min(ramp,(end-begin)/3.);
        auto b=std::clamp<int64_t>(std::llround(source(begin+ramp)),a+1,d-2);
        auto c=std::clamp<int64_t>(std::llround(source(end-ramp)),b+1,d-1);
        const auto pairs=gainRampPairs(curve);
        const auto pair=pairs.find({a,d});
        if (pair!=pairs.end()) {
            b=pair->second.first;
            c=pair->second.second;
        }
        for (const auto f:{a,b,c,d})
            if (!insertGainPoint(curve,f)) return false;

        // Existing points inside the range follow the same offset. A single
        // bound on the offset preserves their relative levels.
        auto weight=[&](int64_t f) {
            const double u=f<b ? double(f-a)/(b-a) : f>c ? double(d-f)/(d-c) : 1.;
            return u*u*(3-2*u);
        };
        for (const auto& k:curve.keys) {
            if (k.frame<=a || k.frame>=d) continue;
            const auto w=weight(k.frame);
            delta=std::clamp(delta,(-96.-k.gainDb)/w,(24.-k.gainDb)/w);
        }
        if (delta==0) { curve=clip.transform; return true; }
        for (auto& k:curve.keys) {
            if (k.frame<a || k.frame>=d) continue;
            k.gainDb=std::clamp(k.gainDb+delta*weight(k.frame),-96.,24.);
            if (k.frame<=b || k.frame>=c) {
                auto& volume=gainProperty(k);
                if (k.frame!=b && pair==pairs.end()) volume.curve="easeInOut";
                if (k.frame==b || k.frame==c) {
                    volume.gainRangeBegin=a;
                    volume.gainRangeEnd=d;
                }
            }
        }
        return true;
    }

    QVariantMap project(const manduo::Transform& curve,GainRange copied={-1,-1},
                        const std::set<int64_t>& highlights={}) const {
        const double duration=double(clip.timeline.duration());
        QVariantList points,samples;
        std::map<int64_t,int64_t> anchors;
        const auto pairs=gainRampPairs(curve);
        const auto slopes=gainSlopes(curve,pairs);
        const auto movable=groups(curve,pairs);
        std::set<int64_t> blocked;
        for (const auto& [edges,inner]:pairs) {
            anchors[inner.first]=edges.first;
            anchors[inner.second]=edges.second;
            if (!movable.contains(inner.first)) blocked.insert(inner.first);
        }
        std::vector<double> bounds{0};
        for (const auto& key:curve.keys) {
            const auto t=local(double(key.frame));
            if (t<0 || t>=duration) continue;
            QVariantMap point{{"frame",t},{"source",qint64(key.frame)},{"db",key.gainDb}};
            if ((copied.first>=0 && key.frame>=copied.first && key.frame<=copied.second) ||
                highlights.contains(key.frame))
                point.insert("copied",true);
            if (movable.contains(key.frame)) point.insert("group",true);
            else if (blocked.contains(key.frame)) point.insert("groupBlocked",true);
            if (!points.isEmpty()) {
                auto prev=points.last().toMap();
                const auto slope=slopes.find(prev.value("source").toLongLong());
                if (slope!=slopes.end() && prev.value("db").toDouble()!=key.gainDb) {
                    prev.insert("bend",slope->second.bend);
                    prev.insert("entering",slope->second.entering);
                    points.last()=prev;
                }
            }
            if (const auto a=anchors.find(key.frame); a!=anchors.end()) {
                const auto edge=local(double(a->second));
                if (edge>=0 && edge<duration) point.insert("rampEdge",edge);
            }
            points.append(point);
            if (t>bounds.back()) bounds.push_back(t);
        }
        bounds.push_back(duration);
        // Include each knot even on a long clip with a very short fade.
        for (size_t i=1;i<bounds.size();++i) {
            const auto begin=bounds[i-1], span=bounds[i]-begin;
            const int n=std::clamp(int(std::ceil(span/duration*128)),8,128);
            for (int j=0;j<n;++j) {
                const double t=begin+span*j/n;
                samples.append(QPointF(t,manduo::motionAt(curve,source(t)).gainDb));
            }
        }
        samples.append(QPointF(duration,manduo::motionAt(curve,source(duration)).gainDb));
        return {{"points",points},{"samples",samples}};
    }
};
}

#include "BackendGainMarquee.inc"

QVariantMap Backend::timelineGainKeys(const QString& clipId,int expectedRevision,const QString& action,
                                      qint64 sourceFrame,double relativeFrame,double db,const QString& targetClipId,
                                      const QVariantList& selectedGroups) {
    if (!session_ || !std::isfinite(relativeFrame) || !std::isfinite(db)) return {};
    const bool levels=action=="previewLevels" || action=="moveLevels";
    const bool preview=action=="previewLevels" || action=="preview" || action=="previewSegment" || action=="previewRange" ||
                       action=="previewShape" || action=="previewGroup" || action=="previewCopy";
    const bool copying=action=="previewCopy" || action=="copyGroup";
    const bool sliding=copying || action=="previewGroup" || action=="moveGroup";
    const bool batch=!selectedGroups.isEmpty();
    if ((batch && !sliding && !levels) ||
        (levels && (!batch || !targetClipId.isEmpty() || !selectedGroups.front().canConvert<QVariantMap>()))) {
        if (levels) cancelGainMarquee();
        return {};
    }
    const bool transfer=sliding && !targetClipId.isEmpty() && targetClipId!=clipId;
    const bool relocating=transfer && !copying;
    const auto sourceId=clipId.toStdString();
    const auto id=transfer ? targetClipId.toStdString() : sourceId;
    std::optional<manduo::Transform> sourceEdit;
    std::optional<GainKeyGrid> sourceGrid;
    GainKeyGrid::CopyPreview copy;
    std::set<int64_t> highlights;
    double appliedOffset=0.;
    const bool shaping=action=="previewShape" || action=="moveShape";
    const bool range=action=="previewRange" || action=="moveRange";
    const bool segment=action=="previewSegment" || action=="moveSegment";
    const bool read=action=="read";
    const bool cancel=action=="cancel";
    // The timeline holds the lease throughout the drag. No SQL on mouse moves.
    if (preview && !timelineLease_) return {};
    const auto& seq=(read || preview || cancel) ? stripSequence_ : viewSequence();
    if (batch && selectedGroups.front().canConvert<QVariantMap>()) {
        if (stripRevision_!=expectedRevision) { cancelGainMarquee(); return {}; }
        const auto edit=levels ? MarqueeEdit::Levels : copying ? MarqueeEdit::Copy : MarqueeEdit::Move;
        return editGainMarquee(seq,selectedGroups,sourceId,sourceFrame,relativeFrame,db,id,edit,preview);
    }
    const auto it=stripClips_.find(id);
    if (stripRevision_!=expectedRevision || it==stripClips_.end()) return {};
    const auto& c=*it->second;
    const auto* lane=manduo::findTrack(seq,c.trackId);
    if (!lane || lane->kind!=manduo::TrackKind::Audio || c.timeline.duration()<1) return {};
    auto listen=[&](const manduo::Transform& curve) {
#ifdef MANDUO_HAS_MEDIA
        if (playing_ && activeMonitor_=="program" && listener_) {
            if (sourceEdit) listener_->setListenClipAutomation(sourceId,*sourceEdit);
            listener_->setListenClipAutomation(id,curve);
        }
#else
        Q_UNUSED(curve);
#endif
    };
    if (cancel) { listen(c.transform); return {}; }
    GainKeyGrid grid(c,seq.frameRate);
    if (read) return grid.project(c.transform);
    if (lane->locked || (sliding && !c.enabled)) return {};
    auto curve=c.transform;
    auto& keys=curve.keys;
    const auto duration=double(c.timeline.duration());
    const auto first=std::max<int64_t>(0,int64_t(std::ceil(grid.source(0)-1e-7)));
    const auto last=int64_t(std::ceil(grid.source(duration)-1e-7))-1;
    if (last<first) return {};
    const auto dest=std::clamp<int64_t>(std::llround(grid.source(std::clamp(relativeFrame,0.,duration))),first,last);
    const auto target=action=="add" ? dest : sourceFrame;
    auto key=std::lower_bound(keys.begin(),keys.end(),target,
        [](const auto& item,int64_t frame){return item.frame<frame;});
    if (transfer || batch) {
        const auto src=stripClips_.find(sourceId);
        if (src==stripClips_.end() || !src->second->enabled) return {};
        const auto* origin=manduo::findTrack(seq,src->second->trackId);
        if (!origin || origin->locked || origin->kind!=manduo::TrackKind::Audio) return {};
        sourceGrid.emplace(*src->second,seq.frameRate);
        if (relocating) sourceEdit=src->second->transform;
        copy=grid.placeGroups(curve,*sourceGrid,sourceEdit,selectedGroups,sourceFrame,
                              relativeFrame,db,first,last,copying,highlights);
        if (!copy.error.isEmpty()) {
            // A failed last drop also discards any earlier valid groups.
            curve=c.transform;
            if (sourceEdit) sourceEdit=src->second->transform;
            highlights.clear();
        }
        appliedOffset=copy.offset;
    } else if (range) {
        // Both bounds come from the clip-local selection, before any retiming.
        if (!grid.adjustRange(curve,sourceFrame,relativeFrame,seq.frameRate.toDouble()*.25,first,last,db)) {
            if (!preview) refresh(QStringLiteral("无法放置四个音量点，请扩大选区或调整边界"));
            return {};
        }
    } else if (action=="add") {
        if (key!=keys.end() && key->frame==dest) return {};
        auto value=manduo::motionAt(curve,double(dest));
        clearGainRange(value);
        value.frame=dest;
        keys.insert(key,std::move(value));
    } else {
        if (key==keys.end() || key->frame!=sourceFrame || sourceFrame<first || sourceFrame>last) return {};
        if (action=="remove") {
            keys.erase(key);
            for (auto& k:keys) {
                const auto v=k.propCurves.find("volume");
                if (v!=k.propCurves.end() && (v->second.gainRangeBegin==sourceFrame ||
                    v->second.gainRangeEnd==sourceFrame)) clearGainRange(k);
            }
        }
        else if (segment || shaping || sliding) {
            // Revalidate the same visible segment as on press, even if
            // the pointer has since crossed one or both of its ends.
            const auto right=std::next(key);
            if (right==keys.end() || right->frame>last ||
                relativeFrame<=grid.local(key->frame) || relativeFrame>=grid.local(right->frame)) return {};
            if (sliding) {
                const auto groups=grid.groups(curve,gainRampPairs(curve));
                if (!groups.contains(sourceFrame)) return {};
                // For group gestures the final argument carries horizontal
                // timeline displacement, always relative to the pressed frame.
                const auto index=size_t(key-keys.begin());
                if (copying) {
                    copy=grid.copyGroup(curve,index,relativeFrame,db,first,last,groups);
                    appliedOffset=copy.offset;
                } else appliedOffset=grid.slide(curve,index,relativeFrame,db,first,last);
            } else if (shaping) {
                const auto slopes=gainSlopes(curve,gainRampPairs(curve));
                const auto slope=slopes.find(sourceFrame);
                if (slope==slopes.end() || key->gainDb==right->gainDb) return {};
                const auto bend=std::clamp(db,-1.,1.);
                const auto& ramp=slope->second;
                if (bend!=ramp.bend) {
                    // Old saves infer a pair from its original preset. Pin
                    // the two inner keys before replacing that preset.
                    for (auto& k:keys) if (k.frame==ramp.inner.first || k.frame==ramp.inner.second) {
                        auto& v=gainProperty(k);
                        v.gainRangeBegin=ramp.edges.first;
                        v.gainRangeEnd=ramp.edges.second;
                    }
                    setGainBend(*key,*right,bend);
                }
            } else {
                const auto delta=std::clamp(db,-96.-std::min(key->gainDb,right->gainDb),
                                         24.-std::max(key->gainDb,right->gainDb));
                key->gainDb=std::clamp(key->gainDb+delta,-96.,24.);
                right->gainDb=std::clamp(right->gainDb+delta,-96.,24.);
            }
        } else if (preview || action=="move") {
            const auto left=key==keys.begin() ? first : std::max(first,std::prev(key)->frame+1);
            const auto right=std::next(key)==keys.end() ? last : std::min(last,std::next(key)->frame-1);
            const auto adjusted=std::clamp(dest,left,right);
            if (adjusted!=sourceFrame) {
                const auto slopes=gainSlopes(curve,gainRampPairs(curve));
                const auto before=key==keys.begin()?slopes.end():slopes.find(std::prev(key)->frame);
                const auto after=slopes.find(key->frame);
                key->frame=adjusted;
                if (before!=slopes.end() && before->second.bend!=0)
                    setGainBend(*std::prev(key),*key,before->second.bend);
                if (after!=slopes.end() && after->second.bend!=0)
                    setGainBend(*key,*std::next(key),after->second.bend);
            }
            if (key->frame!=sourceFrame) for (auto& k:keys) {
                auto v=k.propCurves.find("volume");
                if (v==k.propCurves.end()) continue;
                if (v->second.gainRangeBegin==sourceFrame) v->second.gainRangeBegin=key->frame;
                if (v->second.gainRangeEnd==sourceFrame) v->second.gainRangeEnd=key->frame;
            }
            key->gainDb=std::clamp(db,-96.,24.);
        } else return {};
    }
    if (preview) {
        // An invalid drop after a valid one must also replace the audible
        // preview and remove its temporary points, even before release.
        listen(curve);
        auto view=grid.project(curve,copy.frames,highlights);
        if (sourceEdit) view.insert("sourceView",sourceGrid->project(*sourceEdit));
        if (sliding) view.insert("offset",appliedOffset);
        if (!copy.error.isEmpty()) view.insert("copyError",copy.error);
        return view;
    }
    if (curve==c.transform) { listen(curve); return {}; }
    const bool live=playing_;
    const auto label=copying ? QStringLiteral("复制音量关键帧") :
                     relocating ? QStringLiteral("移动音量关键帧") : QStringLiteral("音量关键帧");
    std::vector<manduo::Command> operations{manduo::SetTransform{id,curve}};
    if (sourceEdit) operations.emplace_back(manduo::SetTransform{sourceId,*sourceEdit});
    if (!commitOps(std::move(operations),label,&seq,live)) return {};
#ifdef MANDUO_HAS_MEDIA
    if (live) {
        programGainCurves_[id]=curve;
        // Even an empty transform must override the pre-edit playback snapshot.
        if (sourceEdit) programGainCurves_[sourceId]=*sourceEdit;
        listen(curve);
    }
#endif
    return {{"ok",true}};
}
