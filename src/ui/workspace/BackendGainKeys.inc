// Audio keys use the same absolute source-frame grid as export, including
// after a trim, a split or a speed change. Only the displayed x is clip-local.
namespace {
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

    QVariantMap project(const manduo::Transform& curve) const {
        const double duration=double(clip.timeline.duration());
        QVariantList points,samples;
        std::vector<double> bounds{0};
        for (const auto& key:curve.keys) {
            const auto t=local(double(key.frame));
            if (t<0 || t>=duration) continue;
            points.append(QVariantMap{{"frame",t},{"source",qint64(key.frame)},{"db",key.gainDb}});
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
    const bool preview=action=="preview" || action=="previewSegment";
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
    if (action=="add") {
        if (key!=keys.end() && key->frame==dest) return {};
        auto value=manduo::motionAt(curve,double(dest));
        value.frame=dest;
        keys.insert(key,std::move(value));
    } else {
        if (key==keys.end() || key->frame!=sourceFrame || sourceFrame<first || sourceFrame>last) return {};
        if (action=="remove") keys.erase(key);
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
