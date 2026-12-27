// A marquee covers track rows and absolute sequence time, including gaps
// and clips that aren't instantiated by the timeline's viewport.
QVariantMap Backend::timelineGainSelection(int revision,double begin,double end,
                                           int firstRow,int lastRow) const {
    const auto& seq=stripSequence_;
    if (!session_ || revision!=stripRevision_ || firstRow<0 || firstRow>lastRow ||
        lastRow>=int(seq.audioTracks.size()) || !std::isfinite(begin) || !std::isfinite(end) ||
        begin>=end) return {};
    QVariantMap spans;
    QVariantList groups;
    for (int row=firstRow;row<=lastRow;++row) {
        const auto& clips=seq.audioTracks[row].clips;
        auto it=std::lower_bound(clips.begin(),clips.end(),begin,
            [](const auto& c,double t){return c.timeline.end<=t;});
        for (;it!=clips.end() && it->timeline.begin<end;++it) {
            const auto& c=*it;
            const auto id=QString::fromStdString(c.clipId);
            const double left=std::max(0.,begin-c.timeline.begin);
            const double right=std::min(double(c.timeline.duration()),end-c.timeline.begin);
            spans.insert(id,QVariantMap{{"begin",left},{"end",right}});
            const auto& keys=c.transform.keys;
            if (keys.size()<4) continue;
            GainKeyGrid grid(c,seq.frameRate);
            const auto available=grid.groups(c.transform,gainRampPairs(c.transform));
            for (size_t i=1;i+2<keys.size();++i) {
                if (!available.contains(keys[i].frame) || grid.local(keys[i-1].frame)<left ||
                    grid.local(keys[i+2].frame)>right) continue;
                groups.append(QVariantMap{{"id",id},{"inner",qint64(keys[i].frame)}});
            }
        }
    }
    return {{"spans",spans},{"groups",groups}};
}

void Backend::cancelGainMarquee() {
#ifdef MANDUO_HAS_MEDIA
    if (playing_ && activeMonitor_=="program" && listener_) {
        for (const auto& id:marqueeListening_) {
            const auto clip=stripClips_.find(id);
            if (clip!=stripClips_.end()) listener_->setListenClipAutomation(id,clip->second->transform);
        }
    }
    marqueeListening_.clear();
#endif
}

namespace {
// A clip can send and receive in the same drag. Read from its immutable
// original and build exactly one final curve, regardless of traversal order.
struct MarqueeClip {
    GainKeyGrid grid;
    int row;
    manduo::Transform curve;
    std::set<int64_t> keep,selected,highlights;
    std::vector<manduo::Transform> arrivals;
    MarqueeClip(const manduo::Clip& c,manduo::Rational rate,int r)
        : grid(c,rate),row(r),curve(c.transform),keep(grid.groups(curve,gainRampPairs(curve))) {}

    QString finish(double offset) {
        if (!arrivals.empty()) {
            // The vacated track, not an outgoing dip, supplies the baseline.
            const auto baseline=curve;
            for (const auto& part:arrivals)
                if (!grid.protectGroup(curve,part,highlights,baseline))
                    return QStringLiteral("无法保留目标两侧音量");
            for (auto& part:arrivals) {
                const auto placed=grid.placeCopy(curve,part,offset);
                if (!placed.error.isEmpty()) return placed.error;
                keep.insert(part.keys[1].frame);
            }
        }
        const auto after=grid.groups(curve,gainRampPairs(curve));
        if (!std::includes(after.begin(),after.end(),keep.begin(),keep.end()))
            return QStringLiteral("与已有关键帧重叠");
        return {};
    }

    QVariantMap project() const {
        QVariantMap result{{"view",grid.project(curve,{-1,-1},highlights)}};
        if (!highlights.empty()) {
            result.insert("begin",grid.local(*highlights.begin()));
            result.insert("end",grid.local(*highlights.rbegin()));
        }
        return result;
    }
};
}

QVariantMap Backend::editGainMarquee(const manduo::Sequence& seq,const QVariantList& selection,
                                     const manduo::Id& grabbed,int64_t inner,double at,double change,
                                     const manduo::Id& target,MarqueeEdit edit,bool preview) {
    const bool levels=edit==MarqueeEdit::Levels;
    auto reject=[&](const QString& reason)->QVariantMap {
        cancelGainMarquee();
        return {{"copyError",reason},{"offset",levels?0.:change},{"delta",0.},{"views",QVariantMap{}}};
    };
    const auto invalid=QStringLiteral("请重新框选完整的音量组");
    const auto outside=QStringLiteral("部分音量组超出音频片段");
    const auto locked=QStringLiteral("音轨已锁定或片段已停用");
    if (selection.size()<2) return reject(invalid);
    std::map<manduo::Id,MarqueeClip> drafts;
    auto get=[&](const manduo::Id& id)->MarqueeClip* {
        if (auto it=drafts.find(id);it!=drafts.end()) return &it->second;
        const auto it=stripClips_.find(id);
        if (it==stripClips_.end() || !it->second->enabled) return nullptr;
        const auto& clip=*it->second;
        const auto lane=std::find_if(seq.audioTracks.begin(),seq.audioTracks.end(),
            [&](const auto& track){return track.trackId==clip.trackId;});
        if (lane==seq.audioTracks.end() || lane->locked) return nullptr;
        return &drafts.try_emplace(id,clip,seq.frameRate,int(lane-seq.audioTracks.begin())).first->second;
    };
    auto* origin=get(grabbed);
    auto* receiver=get(target);
    if (!origin || !receiver) return reject(locked);
    const auto rows=receiver->row-origin->row;
    struct Part {
        MarqueeClip* from;
        const manduo::MotionKey* keys;
        bool pivot;
    };
    std::vector<Part> parts;
    parts.reserve(selection.size());
    for (const auto& item:selection) {
        const auto group=item.toMap();
        auto* from=get(group.value("id").toString().toStdString());
        if (!from) return reject(locked);
        const auto value=group.value("inner");
        bool ok=false;
        const auto b=value.toLongLong(&ok);
        if (!ok || double(b)!=value.toDouble() || !from->keep.contains(b) ||
            !from->selected.insert(b).second) return reject(invalid);
        const auto& keys=from->grid.clip.transform.keys;
        const auto it=std::lower_bound(keys.begin(),keys.end(),b,
            [](const auto& k,int64_t f){return k.frame<f;});
        parts.push_back({from,&*(it-1),from==origin && b==inner});
        if (parts.back().pivot) std::swap(parts.front(),parts.back());
    }
    if (!parts.front().pivot) return reject(invalid);

    double applied=change;
    if (levels) {
        const auto* pivot=parts.front().keys;
        if (at<=origin->grid.local(pivot[1].frame) || at>=origin->grid.local(pivot[2].frame))
            return reject(invalid);
        // Intersect all B/C limits before touching any curve. Clamping each
        // group separately would alter both the balance and sloped plateaus.
        double low=-120.,high=120.;
        for (const auto& part:parts) {
            for (int i:{1,2}) {
                const auto db=part.keys[i].gainDb;
                low=std::max(low,-96.-db);
                high=std::min(high,24.-db);
            }
        }
        applied=std::clamp(change,low,high);
        if (!preview && applied==0.) return reject({});
        for (const auto& part:parts) {
            auto& clip=*part.from;
            const auto first=part.keys-clip.grid.clip.transform.keys.data();
            for (int i:{1,2}) {
                auto& k=clip.curve.keys[first+i];
                clip.highlights.insert(k.frame);
                if (applied==0.) continue;
                k.gainDb=std::clamp(k.gainDb+applied,-96.,24.);
                // Preserve the identity of manually drawn groups even if
                // one inner point now meets or crosses the outside level.
                auto& volume=gainProperty(k);
                volume.gainRangeBegin=part.keys[0].frame;
                volume.gainRangeEnd=part.keys[3].frame;
            }
        }
    } else {
        // Snap the grabbed quartet once. Every other group uses its absolute
        // start plus the same delta, even when two different clips share B.
        for (const auto& part:parts) {
            const auto& grid=part.from->grid;
            auto* to=receiver;
            if (!part.pivot) {
                const int row=part.from->row+rows;
                if (row<0 || row>=int(seq.audioTracks.size())) return reject(outside);
                const auto& clips=seq.audioTracks[row].clips;
                const double start=grid.clip.timeline.begin+grid.local(part.keys[0].frame)+applied;
                auto it=std::lower_bound(clips.begin(),clips.end(),start,
                    [](const auto& c,double t){return c.timeline.end<=t;});
                if (it==clips.end() || it->timeline.begin>start) return reject(outside);
                to=get(it->clipId);
                if (!to) return reject(locked);
            }
            const auto& dest=to->grid;
            const auto first=std::max<int64_t>(0,int64_t(std::ceil(dest.source(0)-1e-7)));
            const auto last=int64_t(std::ceil(dest.source(dest.clip.timeline.duration())-1e-7))-1;
            const double hit=part.pivot ? at : (grid.local(part.keys[1].frame)+grid.local(part.keys[2].frame))*.5;
            auto& mapped=to->arrivals.emplace_back();
            const auto placed=dest.mapGroup(mapped,grid,part.keys,hit,applied,first,last);
            if (!placed.error.isEmpty()) return reject(placed.error);
            if (part.pivot) applied=placed.offset;
            else if (std::abs(applied-placed.offset)>1e-6)
                return reject(QStringLiteral("目标变速无法保持组间距"));
            for (const auto& k:mapped.keys) to->highlights.insert(k.frame);
        }
        if (edit==MarqueeEdit::Move) {
            if (!rows && std::abs(applied)<1e-7) return reject({});
            for (auto& [id,d]:drafts) {
                for (auto b:d.selected) {
                    if (!d.grid.liftGroup(d.curve,b)) return reject(QStringLiteral("无法保留原片段的其他关键帧"));
                    d.keep.erase(b);
                }
            }
        }
    }
    for (auto& [id,d]:drafts) {
        const auto error=d.finish(applied);
        if (!error.isEmpty()) return reject(error);
    }

    QVariantMap views;
    std::vector<manduo::Command> ops;
    for (const auto& [id,d]:drafts) {
        if (preview) views.insert(QString::fromStdString(id),d.project());
        else if (d.curve!=d.grid.clip.transform) ops.emplace_back(manduo::SetTransform{id,d.curve});
    }
    const bool live=playing_;
    if (!preview) {
        const auto label=levels ? QStringLiteral("调整多组音量") :
            edit==MarqueeEdit::Copy ? QStringLiteral("复制音量关键帧") : QStringLiteral("移动音量关键帧");
        if (ops.empty() || !commitOps(std::move(ops),label,&seq,live)) return reject(invalid);
        // commitOps refreshes stripSequence_. Only use owned ids and curves below.
    }
#ifdef MANDUO_HAS_MEDIA
    if (live && activeMonitor_=="program" && listener_) {
        // A secondary target may change even when the primary one stays put.
        for (const auto& id:marqueeListening_) {
            if (drafts.contains(id)) continue;
            const auto clip=stripClips_.find(id);
            if (clip!=stripClips_.end()) listener_->setListenClipAutomation(id,clip->second->transform);
        }
        marqueeListening_.clear();
        for (const auto& [id,d]:drafts) {
            listener_->setListenClipAutomation(id,d.curve);
            if (preview) marqueeListening_.push_back(id);
        }
    }
    if (!preview && live)
        for (const auto& [id,d]:drafts) programGainCurves_[id]=d.curve;
#endif
    if (levels) return {{"ok",true},{"views",views},{"delta",applied}};
    if (!preview) return {{"ok",true}};
    return {{"views",views},{"offset",applied}};
}
