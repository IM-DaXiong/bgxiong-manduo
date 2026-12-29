namespace {
struct DuckPreview {
    QVariantList points;
    QString message;
    std::vector<manduo::Command> ops;
};

#ifdef MANDUO_HAS_MEDIA
DuckPreview duckPlan(manduo::project::ProjectStore& store,const manduo::Sequence& seq,const QString& clip,
                     const QString& speech,int reduction,int ramp,const std::atomic_bool* cancel=nullptr) {
    DuckPreview result;
    const auto* music=manduo::findClip(seq,clip.toStdString());
    if (!music || music->trackId==speech.toStdString() ||
        manduo::findTrack(seq,music->trackId)->kind!=manduo::TrackKind::Audio ||
        manduo::findTrack(seq,music->trackId)->locked) {
        result.message=QStringLiteral("请选择未锁定的配乐片段及另一条对白轨");return result;
    }
    manduo::application::AudioDuckRequest req;
    req.expectedRevision=seq.revision;
    req.sequenceId=seq.sequenceId;
    req.musicTrackId=music->trackId;req.musicClipId=music->clipId;
    req.dialogueTrackId=speech.toStdString();req.duckGainDb=-reduction;req.fadeFrames=ramp;
    req.previewOnly=true;
    auto summary=manduo::application::planDucking(store,seq,req,result.ops,cancel);
    if (!summary.value("ok",false)) {
        result.message=QString::fromStdString(summary.value("message","无法分析对白"));return result;
    }
    const auto& envelopes=summary.at("envelopes");
    if (envelopes.contains(music->clipId)) for (const auto& item:envelopes.at(music->clipId)) {
        const auto p=item.get<manduo::DuckPoint>();
        result.points.append(QVariantMap{{"x",double(p.frame)/music->timeline.duration()},
                                        {"frame",qint64(p.frame+music->timeline.begin)},{"db",p.db}});
    }
    if (result.points.isEmpty()) result.message=QStringLiteral("未检测到与配乐重叠的有声对白");
    else if (result.ops.empty()) result.message=QStringLiteral("已应用这条包络");
    return result;
}
#endif
}

// The native self-test uses the synchronous entry. The dialog never decodes on the UI thread.
QVariantList Backend::duckMusic(const QString& clip,const QString& speech,int reduction,int ramp,int rev,bool apply) {
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || revision()!=rev) {refresh(QStringLiteral("工程已变更，请重新预演"));return {};}
    auto seq=viewSequence();
    auto result=duckPlan(session_->store(),seq,clip,speech,reduction,ramp);
    if (!result.message.isEmpty()) refresh(result.message);
    if (apply && !result.points.empty() && !result.ops.empty() &&
        !commitOps(std::move(result.ops),QStringLiteral("配乐避让"),&seq)) return {};
    return result.points;
#else
    return {};
#endif
}

void Backend::cancelDuck() {
    if (duckCancel_) duckCancel_->store(true);
    duckCancel_.reset();duckOps_.clear();duckRevision_=-1;
}

void Backend::previewDuck(const QString& clip,const QString& speech,int reduction,int ramp,int rev) {
    cancelDuck();
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || revision()!=rev) {emit duckPreviewReady({},QStringLiteral("工程已变更，请重新预演"));return;}
    auto owner=session_;
    const auto seq=viewSequence();
    const auto token=duckCancel_=std::make_shared<std::atomic_bool>(false);
    auto* job=new QFutureWatcher<DuckPreview>(this);
    connect(job,&QFutureWatcher<DuckPreview>::finished,this,[this,job,token,owner,rev,clip,seqId=seq.sequenceId] {
        job->deleteLater();
        if (token!=duckCancel_) return;
        duckCancel_.reset();
        if (owner!=session_ || revision()!=rev || viewSequence().sequenceId!=seqId || selectedClipId_!=clip) {
            emit duckPreviewReady({},QStringLiteral("工程或选择已变化，请重新预演"));return;
        }
        auto preview=job->result();
        duckOps_=std::move(preview.ops);
        duckClip_=clip;duckRevision_=rev;duckProject_=projectPath();
        duckSequence_=QString::fromStdString(seqId);
        emit duckPreviewReady(preview.points,preview.message);
    });
    job->setFuture(QtConcurrent::run([owner,seq,clip,speech,reduction,ramp,token] {
        return duckPlan(owner->store(),seq,clip,speech,reduction,ramp,token.get());
    }));
#else
    emit duckPreviewReady({},QStringLiteral("缺少音频组件"));
#endif
}

bool Backend::applyDuck(const QString& clip,int rev,bool bypass) {
    if (!session_ || revision()!=rev || selectedClipId_!=clip) {
        refresh(QStringLiteral("工程或选择已变化，请重新预演"));return false;
    }
    const auto& seq=viewSequence();
    const auto* music=manduo::findClip(seq,clip.toStdString());
    if (!music) return false;
    if (bypass) {
        if (music->audio.duck.empty()) return true;
        auto audio=music->audio;audio.duck.clear();
        return commitOps({manduo::SetAudioParams{music->clipId,audio}},QStringLiteral("移除配乐避让"),&seq);
    }
    if (duckRevision_!=rev || duckClip_!=clip || duckProject_!=projectPath() || duckSequence_.toStdString()!=seq.sequenceId)
        return false;
    return duckOps_.empty() || commitOps(duckOps_,QStringLiteral("配乐避让"),&seq);
}

bool Backend::setMix(bool track,const QString& id,double db,double pan,bool mute,int fadeIn,int fadeOut) {
    if (!session_ || id.isEmpty() || !std::isfinite(db) || !std::isfinite(pan) ||
        db < -96 || db>24 || pan<-1 || pan>1) return false;
    const auto key=id.toStdString();
    if (track) return commitOps({manduo::SetTrackGain{key,db},manduo::SetTrackMute{key,mute},
                                manduo::EditTrack{key,"pan",std::to_string(pan)}},QStringLiteral("轨道混音"));
    const auto* clip=manduo::findClip(viewSequence(),key);
    if (!clip) return false;
    auto audio=clip->audio;
    audio.gainDb=db;audio.fadeInFrames=fadeIn;audio.fadeOutFrames=fadeOut;audio.muted=mute;audio.pan=pan;
    return commitOps({manduo::SetAudioParams{key,audio,false,false,false}},QStringLiteral("片段混音"));
}

void Backend::cancelMixerEdit() {
#ifdef MANDUO_HAS_MEDIA
    if (session_ && listener_ && activeMonitor_=="program") listener_->setListenMix(viewSequence());
#endif
}

bool Backend::mixerEdit(const QString& track,const QString& field,double value,int rev,bool commit) {
    if (!session_ || !std::isfinite(value) || revision()!=rev) {
        cancelMixerEdit();return false;
    }
    const auto& seq=viewSequence();
    const auto key=track.toStdString();
    const auto* t=track.isEmpty()?nullptr:manduo::findTrack(seq,key);
    if (!t && !track.isEmpty()) return false;
    std::vector<manduo::Command> ops;
    double db=t?t->gainDb:seq.masterGainDb,pan=t?t->pan:0;
    if (field=="gain" && value>=-96 && value<=24 && (!t || !t->locked)) {
        if (commit && value==db) {cancelMixerEdit();return true;}
        db=value;
        if (t) ops.emplace_back(manduo::SetTrackGain{key,value});
        else ops.emplace_back(manduo::SetMasterGain{value});
    } else if (field=="pan" && t && !t->locked && value>=-1 && value<=1) {
        if (commit && value==pan) {cancelMixerEdit();return true;}
        pan=value;ops.emplace_back(manduo::EditTrack{key,"pan",std::to_string(value)});
    } else if (t && commit && field=="mute") ops.emplace_back(manduo::SetTrackMute{key,value!=0});
    else if (t && commit && field=="solo") ops.emplace_back(manduo::EditTrack{key,"solo",value!=0?"1":"0"});
    else return false;
    if (!commit) {
#ifdef MANDUO_HAS_MEDIA
        if (listener_ && activeMonitor_=="program") {
            if (t) listener_->setListenMix(seq,key,db,pan);
            else listener_->setListenMaster(db);
        }
#endif
        return true;
    }
    const bool ok=commitOps(std::move(ops),QStringLiteral("混音台"),&seq,true);
    cancelMixerEdit();
    return ok;
}
