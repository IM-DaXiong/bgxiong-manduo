#ifdef MANDUO_HAS_MEDIA
#include "media/Silence.h"
#endif

namespace {
std::vector<const manduo::Clip*> selectedSound(const manduo::Sequence& seq,
                                                const QStringList& selection,const QString& focus) {
    std::unordered_set<manduo::Id> ids,links;
    for (const auto& id:selection) ids.insert(id.toStdString());
    if (ids.empty() && !focus.isEmpty()) ids.insert(focus.toStdString());
    if (ids.empty()) return {};
    for (const auto& track:seq.videoTracks) for (const auto& c:track.clips)
        if (ids.contains(c.clipId) && c.linkGroupId) links.insert(*c.linkGroupId);
    std::vector<const manduo::Clip*> clips;
    for (const auto& track:seq.audioTracks) for (const auto& c:track.clips)
        if (ids.contains(c.clipId) || (c.linkGroupId && links.contains(*c.linkGroupId)))
            clips.push_back(&c);
    return clips;
}
}

struct Backend::SilenceJob {
    std::atomic_bool cancel{false};
    std::weak_ptr<manduo::application::Session> owner;
    manduo::Sequence snapshot;
    QStringList selection;
    QString focus;
    struct Source {
        QString path;
        qint64 size, modified;
    };
    std::vector<Source> sources;
    std::vector<manduo::Clip> clips;
    std::vector<manduo::Command> operations;
    int frames=0;
    bool ready=false;

    bool mediaCurrent() const {
        for (const auto& s:sources) {
            const QFileInfo info(s.path);
            if (!info.isFile() || info.size()!=s.size || info.lastModified().toMSecsSinceEpoch()!=s.modified)
                return false;
        }
        return true;
    }
};

int Backend::silenceSelectionCount() const {
    if (!session_ || (selectedClips_.empty() && selectedClipId_.isEmpty())) return 0;
    try {return int(selectedSound(viewSequence(),selectedClips_,selectedClipId_).size());}
    catch (const std::exception&) {return 0;}
}

bool Backend::silenceCurrent() const {
    if (!silenceJob_ || !session_ || session_!=silenceJob_->owner.lock() ||
        selectedClips_!=silenceJob_->selection || selectedClipId_!=silenceJob_->focus) return false;
    try {
        auto& store=session_->store();
        return store.resolveSequence()==silenceJob_->snapshot.sequenceId &&
               store.currentRevision()==silenceJob_->snapshot.revision;
    } catch (const std::exception&) {return false;}
}

void Backend::checkSilenceContext() {
    if (!silenceJob_ || silenceCurrent()) return;
    cancelSilence();
    emit silenceAnalyzed(0,0,tr("工程或选区已变化，请重新分析"));
}

void Backend::cancelSilence() {
    if (silenceJob_) silenceJob_->cancel.store(true);
    silenceJob_.reset();
}

void Backend::analyzeSilence(int track,int thresholdDb,int headFrames,int tailFrames,int minFrames) {
    cancelSilence();
#ifdef MANDUO_HAS_MEDIA
    auto fail=[this](const QString& message){emit silenceAnalyzed(0,0,message);};
    if (!session_) return fail(tr("请先打开工程"));
    auto job=std::make_shared<SilenceJob>();
    job->owner=session_;
    job->selection=selectedClips_;
    job->focus=selectedClipId_;
    try {
        auto& store=session_->store();
        job->snapshot=store.loadSequence(store.resolveSequence());
        for (const auto* c:selectedSound(job->snapshot,job->selection,job->focus)) {
            const auto* lane=manduo::findTrack(job->snapshot,c->trackId);
            if (lane->locked) return fail(tr("请先解锁音轨 %1").arg(QString::fromStdString(lane->trackId)));
            const auto record=store.getAsset(c->assetVersionId);
            if (!record || !record->originalPath) return fail(tr("素材离线，请先重新关联"));
            const auto path=QString::fromStdString(*record->originalPath);
            const QFileInfo info(path);
            if (!info.isFile()) return fail(tr("素材离线，请先重新关联"));
            job->sources.push_back({path,info.size(),info.lastModified().toMSecsSinceEpoch()});
            job->clips.push_back(*c);
        }
    } catch (const std::exception&) {return fail(tr("无法读取选区，请重新选择音频"));}
    if (job->clips.empty()) return fail(tr("请先选择音频片段"));
    const manduo::media::SilenceOptions options{track,thresholdDb,headFrames,tailFrames,minFrames};
    const auto prefix=newClipId("silence");
    silenceJob_=job;
    auto* watcher=new QFutureWatcher<QString>(this);
    connect(watcher,&QFutureWatcher<QString>::finished,this,[this,job,watcher] {
        watcher->deleteLater();
        if (silenceJob_!=job || job->cancel.load()) return;
        checkSilenceContext();
        if (silenceJob_!=job) return;
        auto error=watcher->result();
        if (error.isEmpty() && !job->mediaCurrent()) error=tr("源素材已变化，请重新分析");
        if (!error.isEmpty()) {
            cancelSilence();
            emit silenceAnalyzed(0,0,error);
            return;
        }
        job->ready=true;
        emit silenceAnalyzed(int(job->operations.size()),job->frames,{});
    });
    // Only immutable snapshots go to the decoder. The UI owns the database
    // and does not consume the plan until the watcher reports completion.
    watcher->setFuture(QtConcurrent::run([job,options,prefix]() -> QString {
        try {
            std::vector<std::vector<manduo::HalfOpenRange>> quiet;
            for (size_t i=0;i<job->clips.size();++i) {
                if (job->cancel.load()) return {};
                quiet.push_back(manduo::media::detectSilence(
                    std::filesystem::path(job->sources[i].path.toStdWString()),job->clips[i],
                    job->snapshot.frameRate,options,&job->cancel));
            }
            if (job->cancel.load()) return {};
            const auto cuts=manduo::commonSilenceRanges(job->clips,quiet);
            if (cuts.empty()) return tr("选区没有可移除的静音，时间线未改变");
            auto plan=manduo::planRippleDelete(job->snapshot,job->clips,prefix,&cuts);
            if (!plan.error.empty()) return QString::fromStdString(plan.error);
            if (job->cancel.load()) return {};
            const auto preview=manduo::applyBatch(job->snapshot,plan.ops);
            if (!preview.ok) return tr("无法同步收拢，请检查锁轨、关联片段和剪点");
            for (const auto& cut:cuts) job->frames+=int(cut.duration());
            job->operations=std::move(plan.ops);
            return {};
        } catch (const std::exception& e) {return QString::fromUtf8(e.what());}
    }));
#else
    emit silenceAnalyzed(0,0,tr("当前版本不支持音频分析"));
#endif
}

bool Backend::applySilence() {
    const auto job=silenceJob_;
    if (!job || !job->ready || job->operations.empty()) {
        refresh(tr("请先完成静音分析"));
        return false;
    }
    if (!silenceCurrent() || !job->mediaCurrent()) {
        cancelSilence();
        refresh(tr("工程、选区或素材已变化，请重新分析"));
        return false;
    }
    silenceJob_.reset();
    pause();
    if (!commitOps(std::move(job->operations),tr("去静音"),&job->snapshot)) return false;
    selectClip({});
    return true;
}
