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
        if (const auto pair=pairs.find({a,d});pair!=pairs.end()) {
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
                auto& volume=k.propCurves.try_emplace("volume",manduo::PropertyCurve{
                    {},{},k.outHandle,k.inHandle}).first->second;
                if (k.frame!=b) volume.curve="easeInOut";
                if (k.frame==b || k.frame==c) {
                    volume.gainRangeBegin=a;
                    volume.gainRangeEnd=d;
                }
            }
        }
        return true;
    }

    QVariantMap project(const manduo::Transform& curve) const {
        const double duration=double(clip.timeline.duration());
        QVariantList points,samples;
        std::map<int64_t,int64_t> anchors;
        for (const auto& [edges,inner]:gainRampPairs(curve)) {
            anchors[inner.first]=edges.first;
            anchors[inner.second]=edges.second;
        }
        std::vector<double> bounds{0};
        for (const auto& key:curve.keys) {
            const auto t=local(double(key.frame));
            if (t<0 || t>=duration) continue;
            QVariantMap point{{"frame",t},{"source",qint64(key.frame)},{"db",key.gainDb}};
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

QVariantMap Backend::timelineGainKeys(const QString& clipId,int expectedRevision,const QString& action,
                                      qint64 sourceFrame,double relativeFrame,double db) {
    if (!session_ || !std::isfinite(relativeFrame) || !std::isfinite(db)) return {};
    const auto id=clipId.toStdString();
    const bool preview=action=="preview" || action=="previewSegment" || action=="previewRange";
    const bool range=action=="previewRange" || action=="moveRange";
    const bool segment=action=="previewSegment" || action=="moveSegment";
    const bool read=action=="read";
    const bool cancel=action=="cancel";
    // The timeline holds the lease throughout the drag. No SQL on mouse moves.
    if (preview && !timelineLease_) return {};
    const auto& seq=(read || preview || cancel) ? stripSequence_ : viewSequence();
    const auto it=stripClips_.find(id);
    if (stripRevision_!=expectedRevision || it==stripClips_.end()) return {};
    const auto& c=*it->second;
    const auto* lane=manduo::findTrack(seq,c.trackId);
    if (!lane || lane->kind!=manduo::TrackKind::Audio || c.timeline.duration()<1) return {};
    auto listen=[&](const manduo::Transform& curve) {
#ifdef MANDUO_HAS_MEDIA
        if (playing_ && activeMonitor_=="program" && listener_) listener_->setListenClipAutomation(id,curve);
#else
        Q_UNUSED(curve);
#endif
    };
    if (cancel) { listen(c.transform); return {}; }
    GainKeyGrid grid(c,seq.frameRate);
    if (read) return grid.project(c.transform);
    if (lane->locked) return {};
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
    if (range) {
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
        else if (segment) {
            // The press time is fixed throughout the gesture. Only the two
            // visible neighbours bracketing it may change in this revision.
            const auto right=std::next(key);
            if (right==keys.end() || right->frame>last ||
                relativeFrame<=grid.local(key->frame) || relativeFrame>=grid.local(right->frame)) return {};
            const auto delta=std::clamp(db,-96.-std::min(key->gainDb,right->gainDb),
                                         24.-std::max(key->gainDb,right->gainDb));
            key->gainDb=std::clamp(key->gainDb+delta,-96.,24.);
            right->gainDb=std::clamp(right->gainDb+delta,-96.,24.);
        } else if (preview || action=="move") {
            const auto left=key==keys.begin() ? first : std::max(first,std::prev(key)->frame+1);
            const auto right=std::next(key)==keys.end() ? last : std::min(last,std::next(key)->frame-1);
            key->frame=std::clamp(dest,left,right);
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
        listen(curve);
        return grid.project(curve);
    }
    if (curve==c.transform) { listen(curve); return {}; }
    const bool live=playing_;
    if (!commitOps({manduo::SetTransform{id,curve}},QStringLiteral("音量关键帧"),&seq,live)) return {};
#ifdef MANDUO_HAS_MEDIA
    if (live) {
        programGainCurves_[id]=curve;
        listen(curve);
    }
#endif
    return {{"ok",true}};
}
