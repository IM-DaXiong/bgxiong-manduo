#include "application/ClipProcess.h"
#include <iostream>
#include <QKeySequence>
#include "application/PrecisionEdit.h"
#include "domain/Placement.h"
#include "application/EditRevert.h"
#ifdef MANDUO_HAS_MEDIA
#include "application/Multicam.h"
#include "media/TransformLayers.h"
#include "application/TimelineExchange.h"
#endif
#include "Backend.h"
#include "MonitorClock.h"
#include "MonitorStart.h"
#include "AgentWorkspace.h"
#include "application/MotionProjectClient.h"
#ifdef MANDUO_HAS_MEDIA
#include "application/ShotAnalysis.h"
#endif
#include "domain/SpeedMap.h"
#include "domain/ClipEdge.h"
#include "media/AudioEnvelope.h"
#include "media/MediaProbe.h"
#include "media/ProxyFrame.h"
#ifdef MANDUO_HAS_MEDIA
#include "media/MonitorReader.h"
#include "PreviewCache.h"
#include "MonitorBuffer.h"
#include "media/PlaybackTrace.h"
#include <atomic>
#endif
#include <QThreadPool>
#include <QScreen>
#include "domain/RippleDelete.h"
#include <QtEndian>
#include "CaptionAsr.h"
#ifdef MANDUO_HAS_MEDIA
#include "application/SubtitleSource.h"
#include "application/SubtitleLayout.h"
#include "application/SpeechAnalysis.h"
#endif
#include "CanvasSyncCache.h"
#include "ProjectLibrary.h"
#include <QDirIterator>
#include <QSet>
#include <mutex>
#include <map>
#include <nlohmann/json.hpp>
#include "application/ProgramUpdate.h"
#include "application/RulePackUpdate.h"
#include "domain/IntMath.h"
#include "domain/Model.h"
#include "domain/Commands.h"
#include "domain/CommandApply.h"
#include "project/JsonCodec.h"
#include "project/Cube.h"
#include "project/Sha256.h"
#include "project/SourceIdentity.h"
#include "common/PathUtf8.h"
#include <QCoreApplication>
#include <QScopedValueRollback>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QSaveFile>
#include <QBuffer>
#include <QStorageInfo>
#include <QFontDatabase>
#include <QDataStream>
#include <QThread>
#include <set>
#include <QLockFile>
#include <QRegularExpression>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QProcess>
#include <QTemporaryFile>
#include <QStandardPaths>
#include <QDir>
#include <QDesktopServices>
#include <QDateTime>
#include <QColor>
#include <cmath>
#include <QPainter>
#include <QCryptographicHash>
#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include <QSettings>
#include <QClipboard>
#include <QMimeData>
#include <QGuiApplication>
#include <QWindow>
#include <QTextStream>
#include <QUrl>
#include <QUuid>
#include <QVariantList>
#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <cstdlib>
#include <fstream>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#include <shobjidl.h>
#ifdef max
#undef max
#endif
#ifdef min
#undef min
#endif
#endif

#ifdef MANDUO_HAS_MEDIA
namespace {
QImage rgbToImage(int w, int h, const std::vector<uint8_t>& rgb) {
    if (w <= 0 || h <= 0 || rgb.size() < static_cast<size_t>(w) * h * 3) return {};
    QImage img(w, h, QImage::Format_RGB888);
    for (int y = 0; y < h; ++y) {
        memcpy(img.scanLine(y), rgb.data() + static_cast<size_t>(y) * w * 3, static_cast<size_t>(w) * 3);
    }
    return img;
}

using manduo::media::proxyFrame;

bool writePpm(const QString& path, const QImage& img) {
    if (img.isNull()) return false;
    const QImage rgb = img.convertToFormat(QImage::Format_RGB888);
    const auto fsPath = std::filesystem::path(path.toStdWString());
    std::filesystem::create_directories(fsPath.parent_path());
    std::ofstream out(fsPath, std::ios::binary);
    out << "P6\n" << rgb.width() << " " << rgb.height() << "\n255\n";
    for (int y = 0; y < rgb.height(); ++y) {
        out.write(reinterpret_cast<const char*>(rgb.constScanLine(y)), static_cast<std::streamsize>(rgb.width()) * 3);
    }
    return out.good();
}
}  // namespace
#endif

static std::vector<manduo::Clip> linkGroupCopies(const manduo::Sequence& seq, const manduo::Clip& target) {
    std::vector<manduo::Clip> out;
    auto collect = [&](const std::vector<manduo::Track>& tracks) {
        for (const auto& tr : tracks) {
            for (const auto& c : tr.clips) {
                if (c.clipId == target.clipId) out.push_back(c);
                else if (target.linkGroupId && c.linkGroupId && *c.linkGroupId == *target.linkGroupId) out.push_back(c);
            }
        }
    };
    collect(seq.videoTracks);
    collect(seq.audioTracks);
    if (out.empty()) out.push_back(target);
    return out;
}

Backend::~Backend() {
    alive_->store(false);
    recognitionElapsedTimer_.stop();
    cancelSilence();
    if (agentHttp_) {
        agentHttp_->disconnect(this);
        agentHttp_->closeWriteChannel();
        agentHttp_->waitForFinished(3000);
    }
#ifdef MANDUO_HAS_MEDIA
    if (previewTask_) previewTask_->cancelled=true;
    discardAudioPreparation();
    listeningPool_.waitForDone();
#endif
    cancelProjectCopy();
    cancelRelink();
    if (recognition_) recognition_->store(true);
    recognitionToken_++;
    releaseInput();
    if (processing_) processing_->store(true);
    // A static pool could still be writing pending strips during Qt teardown.
    // Do not run a backlog of stale requests after this workspace closes.
    stripPool_.clear();
    waveformPool_.clear();
    thumbnails_->close();
    stripPool_.waitForDone();
    waveformPool_.waitForDone();
    proxyQueue_.close();
}

Backend::Backend(QObject* parent,bool prepareTrailer) : QObject(parent),preparingTrailer_(prepareTrailer) {
    if (auto* cb=QGuiApplication::clipboard())
        connect(cb,&QClipboard::dataChanged,this,[this] { clipsCopiedLast_=false; });
    connect(this,&Backend::selectionChanged,this,&Backend::checkSilenceContext);
    connect(this,&Backend::projectChanged,this,&Backend::timelineMetadataChanged);
    connect(this,&Backend::projectChanged,this,&Backend::timelineNotesChanged);
    connect(this,&Backend::projectChanged,this,&Backend::timelineColorsChanged);
    connect(this,&Backend::projectChanged,this,&Backend::timelineTrackFlagsChanged);
    visibilityTimer_.setSingleShot(true);
    connect(&visibilityTimer_,&QTimer::timeout,this,[this]{
        if (session_) rebuildEngine(true,false,true);
    });
    recognitionElapsedTimer_.setInterval(1000);
    connect(&recognitionElapsedTimer_,&QTimer::timeout,this,[this]{
        if (!recognitionTask_.active) { recognitionElapsedTimer_.stop(); return; }
        const int sec = static_cast<int>(recognitionClock_.elapsed() / 1000);
        if (sec != recognitionTask_.elapsedSec) {
            recognitionTask_.elapsedSec = sec;
            emit recognitionTaskChanged();
        }
    });
    connect(this,&Backend::timelineMetadataChanged,this,&Backend::checkSilenceContext);
    stripPool_.setMaxThreadCount(1);
    waveformPool_.setMaxThreadCount(1);
#ifdef MANDUO_HAS_MEDIA
    listeningPool_.setMaxThreadCount(1);
    prepareTimer_.setSingleShot(true);
    connect(&prepareTimer_,&QTimer::timeout,this,[this] {
        if (!playing_ && !shuttleRate_ && !sourceDragging_ && !programDragging_)
            prepareMonitorAudio(false);
    });
    connect(this,&Backend::activeMonitorChanged,this,&Backend::queueMonitorAudio);
    connect(this,&Backend::marksChanged,this,&Backend::queueMonitorAudio);
    connect(this,&Backend::projectChanged,this,&Backend::queueMonitorAudio);
#endif
    connect(&voiceTimer_,&QTimer::timeout,this,&Backend::voiceTick);
    agentPoll_.setInterval(200);
    if (!preparingTrailer_) new AgentWorkspace(*this);
    connect(this,&Backend::timelineMetadataChanged,this,[this]{
        if (session_) agentMonitor_.markDisplayed(revision());
    });
    connect(&agentPoll_, &QTimer::timeout, this, [this]() { agentMonitor_.poll(); });
    connect(&agentMonitor_, &AgentRunMonitor::changed, this, [this]() { emit agentRunChanged(); });
    connect(&agentMonitor_, &AgentRunMonitor::followLiveChanged, this, [this]() { emit agentFollowLiveChanged(); });
    connect(&agentMonitor_, &AgentRunMonitor::committedRevision, this, [this](qint64) {
        if (!session_) return;
        try { (void)session_->store().resolveSequence(); }
        catch (const std::exception&) {
            const auto ids=session_->store().sequenceIds();
            if (ids.empty()) return;
            sequenceParents_.clear();
            focusSequence(ids.front());
            refresh(tr("原序列已删除，已切换至 %1").arg(QString::fromStdString(viewSequence().name)));
            return;
        }
        stripRevision_=-1;
        refresh(QStringLiteral("时间线已更新"));
        // Keep the graph under manual playback immutable until playback ends.
        if (playing_) pendingAgentRefresh_=true;
        else rebuildEngine();
    });
    connect(&agentMonitor_,&AgentRunMonitor::recordsChanged,this,&Backend::agentRecordsChanged);
    connect(&agentMonitor_,&AgentRunMonitor::presentationChanged,this,[this] {
        const auto step=agentStep();
        if (!step.isEmpty() && agentWatching() && !playing_ &&
            (agentVisualRun() || step.value("locateOnly").toBool()))
            locateAgentStep(step);
        emit agentRunChanged();
        emit agentPresentationChanged();
    });
    connect(this,&Backend::playingChanged,this,[this] {
        if (playing_) agentMonitor_.pauseFollow(true);
        else if (pendingAgentRefresh_) {
            pendingAgentRefresh_=false;
            rebuildEngine();
        }
    });
    agentPoll_.start();
    auto* recovery = new QTimer(this);
    connect(recovery,&QTimer::timeout,this,[this]{ saveRecoveryPoint(true); });
    recovery->start(120000);
    auditionTimer_.setSingleShot(true);
    connect(&auditionTimer_, &QTimer::timeout, this, &Backend::pause);
    connect(this,&Backend::playingChanged,this,&Backend::previewCacheChanged);
    playTimer_.setTimerType(Qt::PreciseTimer);
    connect(&playTimer_, &QTimer::timeout, this, [this] {
        if (!monitorSync_ || !workspaceWindow_ || !workspaceWindow_->isExposed()) {
            tickPlayback();
            return;
        }
        // On an exposed window only the scene clock may publish a picture.
        // A delayed timer must not publish again before the scene acquires it.
        const auto elapsed=clock_.nsecsElapsed()-lastSync_;
        // An ordinary window update can wait for the platform's next
        // timer before dispatch. Keep at least two sync opportunities
        // per 50 fps frame, without advancing from this timer.
        if (elapsed>=7500000)
            QCoreApplication::postEvent(workspaceWindow_,new QEvent(QEvent::UpdateRequest),
                                        Qt::HighEventPriority);
    });
    loadActionCatalog();
    loadSkinFromStores();
    if (!preparingTrailer_) loadRecentProjects();
    const auto hostSkin = qEnvironmentVariable("MANDUO_HOST_SKIN");
    if (!hostSkin.isEmpty()) {
        refreshHostSkin(hostSkin);
        auto* watcher = new QTimer(this);
        connect(watcher, &QTimer::timeout, this, [this, hostSkin]() { refreshHostSkin(hostSkin); });
        watcher->start(750);
    }
}

void Backend::finishTrailerPreparation() {
    if (!preparingTrailer_ || !session_) return;
    preparingTrailer_=false;
    emit importThumbsPrepared({});
    emit preparingTrailerChanged();
    new AgentWorkspace(*this);
    loadRecentProjects();
}

QString Backend::projectPath() const { return session_ ? QString::fromStdString(manduo::pathToUtf8(session_->root())) : QString(); }
QString Backend::projectId() const { return session_ ? QString::fromStdString(session_->projectId()) : QString(); }
QString Backend::projectName() const {
    if (!liveCanvasName_.isEmpty()) return liveCanvasName_;
    if (!session_) return QStringLiteral("未打开");
    const auto name = QString::fromStdString(session_->store().projectName()).trimmed();
    if (!name.isEmpty()) return name;
    const auto id = QString::fromStdString(session_->projectId());
    return id.isEmpty() ? QStringLiteral("未命名") : id;
}
QString Backend::formatSummary() const {
    if (!session_) return QStringLiteral("24 FPS / 16:9 / 立体声");
    const auto& store = session_->store();
    const int num = store.frameRateNum();
    const int den = std::max(1, store.frameRateDen());
    const int w = std::max(1, store.pictureWidth());
    const int h = std::max(1, store.pictureHeight());
    const int ch = store.audioChannels();
    QString fps;
    if (den == 1) fps = QString::number(num) + QStringLiteral(" FPS");
    else fps = QString::number(static_cast<double>(num) / den, 'f', 3) + QStringLiteral(" FPS");
    auto gcd = [](int a, int b) {
        while (b) { const int t = a % b; a = b; b = t; }
        return a == 0 ? 1 : a;
    };
    const int g = gcd(w, h);
    const QString aspect = QString::number(w / g) + ":" + QString::number(h / g);
    const QString audio = (ch >= 2) ? QStringLiteral("立体声") : QStringLiteral("单声道");
    return fps + QStringLiteral(" / ") + aspect + QStringLiteral(" / ") + audio;
}
int Backend::revision() const { return session_ ? static_cast<int>(session_->store().currentRevision()) : -1; }

const manduo::Sequence& Backend::viewSequence() const {
    auto& store=session_->store();
    const auto revision=store.currentRevision();
    if (stripRevision_!=revision) {
        stripClips_.clear();
        stripSequence_=store.loadSequence(store.sequenceIds().front());
        for (const auto* lanes:{&stripSequence_.videoTracks,&stripSequence_.audioTracks})
            for (const auto& lane:*lanes) for (const auto& entry:lane.clips)
                stripClips_.emplace(entry.clipId,&entry);
        stripRevision_=revision;
        viewJson_.clear();
    }
    return stripSequence_;
}

QSize Backend::sequenceSize() const {
    if (!session_ || session_->store().sequenceIds().empty()) return {1920,1080};
    const auto& seq=viewSequence();
    return {seq.width,seq.height};
}

QString Backend::sequenceJson() const {
    if (!session_) return QStringLiteral("{}");
    const auto ids = session_->store().sequenceIds();
    if (ids.empty()) return QStringLiteral("{}");
    const auto& seq=viewSequence();
    if (viewJson_.isEmpty()) viewJson_=QString::fromStdString(manduo::toJson(seq).dump());
    return viewJson_;
}

QString Backend::activeContextAssetId() const {
    if (lastSelectionSource_ == QStringLiteral("clip") && !selectedClipId_.isEmpty() && session_) {
        const auto seq = viewSequence();
        if (const auto* clip = manduo::findClip(seq, selectedClipId_.toStdString())) {
            return QString::fromStdString(clip->assetVersionId);
        }
    }
    return selectedAssetId_;
}

void Backend::startShotAnalysisAsync(const QString& reqJson) {
    auto reject=[this](const QString& message) {
        emit shotAnalysisFinished(QString::fromUtf8(QJsonDocument(QJsonObject{
            {"ok",false},{"message",message}}).toJson(QJsonDocument::Compact)));
    };
    if (!session_) return reject(QStringLiteral("请先打开项目"));
    if (shotAnalysisBusy_) return reject(QStringLiteral("素材正在分析，请稍后重试"));
#ifdef MANDUO_HAS_MEDIA
    try {
        auto j = nlohmann::json::parse(reqJson.toStdString());
        manduo::application::ShotAnalysisStartRequest sreq;
        sreq.requestId = j.value("requestId", "");
        if (j.contains("items") && j["items"].is_array()) {
            for (const auto& it : j["items"]) {
                manduo::application::ShotAnalysisItemInput item;
                item.itemId = it.value("itemId", "");
                item.assetVersionId = it.value("assetVersionId", "");
                item.threshold = it.value("threshold", 0.35);
                item.includeAudio = it.value("includeAudio", true);
                sreq.items.push_back(std::move(item));
            }
        }
        if (sreq.items.empty()) return reject(QStringLiteral("请先选择视频素材"));
        const auto owner=session_;
        const int total=static_cast<int>(sreq.items.size());
        auto* watcher=new QFutureWatcher<QString>(this);
        connect(watcher,&QFutureWatcher<QString>::progressValueChanged,this,[this,owner,total](int done){
            if (session_==owner) emit agentAnalysisProgress(QStringLiteral("正在分析素材"),done,total);
        });
        connect(watcher,&QFutureWatcher<QString>::finished,this,[this,watcher,owner]{
            watcher->deleteLater();
            shotAnalysisBusy_=false;
            emit agentAnalysisProgress({},0,0);
            emit shotAnalysisFinished(session_==owner ? watcher->result() : QString{});
        });
        shotAnalysisBusy_=true;
        emit agentAnalysisProgress(QStringLiteral("正在分析素材"),0,total);
        watcher->setFuture(QtConcurrent::run([path=owner->root(),id=owner->projectId(),total,
                                             sreq=std::move(sreq)](QPromise<QString>& result) mutable {
            try {
                auto store=manduo::project::ProjectStore::open(path);
                if (store.projectId()!=id) throw std::runtime_error("project changed");
                result.setProgressRange(0,total);
                sreq.onProgress=[&result](size_t done){result.setProgressValue(static_cast<int>(done));};
                const auto report=manduo::application::startShotAnalysis(store,sreq);
                result.addResult(QString::fromStdString(report.dump()));
            } catch (const std::exception& ex) {
                qWarning()<<"[MANDUO_ANALYSIS]"<<ex.what();
                result.addResult(QStringLiteral(R"({"ok":false,"message":"请检查素材是否可读，稍后重试"})"));
            }
        }));
    } catch (const std::exception& e) {
        qWarning()<<"[MANDUO_ANALYSIS]"<<e.what();
        shotAnalysisBusy_=false;
        emit agentAnalysisProgress({},0,0);
        reject(QStringLiteral("无法开始分析，请重新选择素材"));
    }
#else
    Q_UNUSED(reqJson);
    reject(QStringLiteral("当前版本不支持镜头分析"));
#endif
}

QString Backend::readShotAnalysisJson(const QString& analysisRef, int revision, const QString& view, const QString& cursor, int limit) const {
    if (!session_) return QStringLiteral("{\"ok\":false,\"code\":\"no_project\"}");
#ifdef MANDUO_HAS_MEDIA
    manduo::application::ShotAnalysisReadRequest rreq;
    rreq.analysisRef = analysisRef.toStdString();
    rreq.revision = revision;
    rreq.view = view.toStdString();
    rreq.cursor = cursor.toStdString();
    rreq.limit = limit > 0 ? limit : 50;
    try {
        return QString::fromStdString(manduo::application::readShotAnalysis(session_->store(), rreq).dump());
    } catch (const std::exception& e) {
        qWarning()<<"[MANDUO_ANALYSIS]"<<e.what();
        return QStringLiteral(R"({"ok":false,"message":"请重新打开项目后重试"})");
    }
#else
    Q_UNUSED(analysisRef); Q_UNUSED(revision); Q_UNUSED(view); Q_UNUSED(cursor); Q_UNUSED(limit);
    return QStringLiteral("{\"ok\":false,\"code\":\"media_unavailable\"}");
#endif
}

QString Backend::reviseShotAnalysisJson(const QString& reqJson) {
    if (!session_) return QStringLiteral("{\"ok\":false,\"code\":\"no_project\"}");
#ifdef MANDUO_HAS_MEDIA
    try {
        auto j = nlohmann::json::parse(reqJson.toStdString());
        manduo::application::ShotAnalysisReviseRequest vreq;
        vreq.analysisRef = j.value("analysisRef", "");
        vreq.baseRevision = j.value("baseRevision", int64_t{1});
        vreq.requestId = j.value("requestId", "");
        if (j.contains("actions")) vreq.actions = j["actions"];
        return QString::fromStdString(manduo::application::reviseShotAnalysis(session_->store(), vreq).dump());
    } catch (const std::exception& e) {
        return QString::fromStdString(nlohmann::json({{"ok", false}, {"code", "bad_request"}, {"message", e.what()}}).dump());
    }
#else
    Q_UNUSED(reqJson);
    return QStringLiteral("{\"ok\":false,\"code\":\"media_unavailable\"}");
#endif
}

QString Backend::exportShotFramesJson(const QString& reqJson) {
    if (!session_) return QStringLiteral("{\"ok\":false,\"code\":\"no_project\"}");
#ifdef MANDUO_HAS_MEDIA
    try {
        auto j = nlohmann::json::parse(reqJson.toStdString());
        manduo::application::ShotAnalysisExportFramesRequest ereq;
        ereq.analysisRef = j.value("analysisRef", "");
        ereq.revision = j.value("revision", int64_t{0});
        ereq.itemId = j.value("itemId", "");
        ereq.format = j.value("format", "png");
        ereq.maxWidth = j.value("maxWidth", 1280);
        if (j.contains("shotIds") && j["shotIds"].is_array()) for (const auto& s : j["shotIds"]) ereq.shotIds.push_back(s.get<std::string>());
        if (j.contains("roles") && j["roles"].is_array()) for (const auto& r : j["roles"]) ereq.roles.push_back(r.get<std::string>());
        if (j.contains("explicitFrames") && j["explicitFrames"].is_array()) for (const auto& f : j["explicitFrames"]) ereq.explicitFrames.push_back(f.get<int64_t>());
        if (j.contains("explicitTimesMs") && j["explicitTimesMs"].is_array()) for (const auto& t : j["explicitTimesMs"]) ereq.explicitTimesMs.push_back(t.get<double>());
        return QString::fromStdString(manduo::application::exportShotAnalysisFrames(session_->store(), ereq).dump());
    } catch (const std::exception& e) {
        return QString::fromStdString(nlohmann::json({{"ok", false}, {"code", "bad_request"}, {"message", e.what()}}).dump());
    }
#else
    Q_UNUSED(reqJson);
    return QStringLiteral("{\"ok\":false,\"code\":\"media_unavailable\"}");
#endif
}

QString Backend::episodeContextListJson() const {
    if (!session_) return QString::fromStdString(nlohmann::json({{"ok", true}, {"items", nlohmann::json::array()}}).dump());
    return QString::fromStdString(session_->store().listEpisodeContexts().dump());
}

QString Backend::episodeContextSectionJson(const QString& contextId, const QString& section, const QString& cursor, int limit) const {
    if (!session_) return QString::fromStdString(nlohmann::json({{"ok", false}, {"error", {{"code", "no_project"}}}}).dump());
    return QString::fromStdString(session_->store().readEpisodeContextSection(
        contextId.toStdString(), section.toStdString(), cursor.toStdString(), limit).dump());
}

QString Backend::assetDetailJson(const QString& assetVersionId, bool includeAnalysis) const {
    if (!session_) return QString::fromStdString(nlohmann::json({{"ok", false}, {"error", {{"code", "no_project"}}}}).dump());
    return QString::fromStdString(session_->store().getAssetDetail(assetVersionId.toStdString(), includeAnalysis).dump());
}

QString Backend::saveAssetEditorNotes(const QString& assetVersionId, int expectedRevision, const QString& editorNotes) {
    if (!session_) return QString::fromStdString(nlohmann::json({{"ok", false}, {"errorCode", "no_project"}, {"message", "未打开工程"}}).dump());
    const auto r = session_->store().updateAssetEditorNotes(
        assetVersionId.toStdString(), expectedRevision, editorNotes.toStdString(), "user");
    nlohmann::json out = {{"ok", r.ok}, {"conflict", r.conflict}, {"changed", r.changed},
                          {"revision", r.revision}, {"editorNotes", r.editorNotes}};
    if (!r.errorCode.empty()) out["errorCode"] = r.errorCode;
    if (!r.message.empty()) out["message"] = r.message;
    if (r.ok && r.changed) emit projectChanged();
    return QString::fromStdString(out.dump());
}

bool Backend::copyPlainText(const QString& text) const {
    if (text.isEmpty()) return false;
    if (auto* cb = QGuiApplication::clipboard()) {
        cb->setText(text);
        return cb->text().replace("\r\n", "\n") == QString(text).replace("\r\n", "\n");
    }
    return false;
}

QString Backend::selectedClipJson() const {
    if (!session_ || selectedClipId_.isEmpty()) return QStringLiteral("{}");
    const auto ids = session_->store().sequenceIds();
    if (ids.empty()) return QStringLiteral("{}");
    viewSequence();
    const auto entry=stripClips_.find(selectedClipId_.toStdString());
    const auto* clip=entry==stripClips_.end()?nullptr:entry->second;
    if (!clip) return QStringLiteral("{}");
    return QString::fromStdString(manduo::toJson(*clip).dump());
}

void Backend::refresh(const QString& status) {
    status_ = status;
    emit projectChanged();
    emit selectionChanged();
}

#ifdef MANDUO_HAS_MEDIA
struct Backend::ScrubGraph {
    manduo::media::MonitorReader reader;
    MonitorBuffer buffer[2]{{false},{true}};
    std::atomic<quint64> generation[2]{};
    std::atomic_int preparingSeek{-1};
    manduo::Sequence sequence;
    manduo::media::MediaInputs paths,originals;
    int64_t length = 0;
    std::vector<manduo::HalfOpenRange> videoRanges;
    QImage black;

    const manduo::HalfOpenRange* pictureRangeAt(int frame) const {
        const auto next = std::upper_bound(videoRanges.begin(), videoRanges.end(), frame,
            [](int position, const auto& range) { return position < range.begin; });
        if (next == videoRanges.begin() || frame >= std::prev(next)->end) return nullptr;
        return &*std::prev(next);
    }
    std::unique_ptr<manduo::media::Engine> engine;
    bool programReady = false;
    int64_t windowBegin=0,windowEnd=0;
    // A cut transition also samples the next clip's pre-roll. Retain that
    // input for this window without pulling in its own outgoing transition.
    // Audio playback and export continue to use the full immutable graph.
    void preparePicture(int frame) {
        if (programReady && frame>=windowBegin && frame<windowEnd) return;
        windowBegin=0;windowEnd=length;
        auto picture=sequence;
        picture.audioTracks.clear();
        for (auto& track:picture.videoTracks) {
            manduo::Id incoming;
            std::erase_if(track.clips,[&](auto& clip) {
                if (!clip.enabled || track.hidden) return true;
                auto a=clip.timeline.begin,b=clip.timeline.end;
                if (b<=frame) {windowBegin=std::max(windowBegin,b);return true;}
                if (!incoming.empty() && clip.clipId==incoming) {
                    clip.transform.transition={};
                    return false;
                }
                if (a>frame) {windowEnd=std::min(windowEnd,a);return true;}
                incoming=clip.transform.transition.incoming;
                windowBegin=std::max(windowBegin,a);
                windowEnd=std::min(windowEnd,b);
                return false;
            });
        }
        engine->setMediaInputs(paths);
        engine->setMinFrames(length);
        // A caption over a gap needs the continuous black bed from the full
        // project. An empty media graph is intentionally invalid for export.
        const bool hasPicture=std::any_of(picture.videoTracks.begin(),picture.videoTracks.end(),
            [](const auto& track){return !track.clips.empty();});
        programReady=engine->buildGraph(hasPicture?picture:sequence);
    }
};
#endif

void Backend::rebuildEngine(bool deferProgram,bool proxyOnly,bool visibilityOnly) {
    visibilityTimer_.stop();
    bool keepClock=false;
#ifdef MANDUO_HAS_MEDIA
    // A visibility change leaves the listener's audio graph and clock intact.
    // Only swap the immutable picture graph once rapid toggles have settled.
    keepClock=visibilityOnly && playing_ && !audioPreparation_ && asyncMonitor(true)
              && scrubGraph_ && std::max(scrubGraph_->sequence.width,scrubGraph_->sequence.height)>=3840;
#endif
    const int resumeRate=visibilityOnly && playing_ && !keepClock ? shuttleRate_ : 0;
    if (playing_ && !keepClock) pause();
#ifdef MANDUO_HAS_MEDIA
    try {
    if (!proxyOnly) resetPreviewCache();
    deferProgram = deferProgram && session_ && media_ && media_->ok();
    ++scrubContext_;
    pendingProgramScrub_ = pendingSourceScrub_ = false;
    if (scrubGraph_) for (auto& epoch:scrubGraph_->generation) ++epoch;
    if (!keepClock) discardAudioPreparation();
    scrubGraph_.reset();
    // A proxy can change without an edit, selection or playhead change.
    if (transformWanted_) emit transformPreviewInvalidated();
    programGainEdits_.clear();
    programGainCurves_.clear();
    marqueeListening_.clear();
    programGraphReady_ = false;
    programBuildPending_ = false;
    if (!deferProgram) {
        framesReady_ = false;
        programUrl_.clear();
        sourceUrl_.clear();
        programFrame_ = {};
        programBlank_ = false;
        sourceFrame_ = {};
        media_.reset();
        sourceMedia_.clear();
    }
    if (!session_) {
        emit framesChanged();
        return;
    }
    if (!media_) media_ = std::make_unique<manduo::media::Engine>();
    if (!media_->ok()) {
        refresh(QString::fromStdString(media_->error()));
        emit framesChanged();
        return;
    }
    auto& store = session_->store();
    const auto ids = store.sequenceIds();
    if (ids.empty()) {
        emit framesChanged();
        return;
    }
    auto seq = viewSequence();
    if (!seq.nested.empty()) {
        try {seq=store.expandSequence(seq);}
        catch (const std::exception& e) {refresh(QString::fromUtf8(e.what()));emit framesChanged();return;}
    }
    manduo::media::MediaInputs map;
    auto add = [&](const manduo::Track& track) {
        for (const auto& clip : track.clips) {
            if (map.contains(clip.assetVersionId)) continue;
            if (auto rec = store.getAsset(clip.assetVersionId)) {
                if (rec->originalPath && !rec->originalPath->empty()) {
                    map[clip.assetVersionId] = {manduo::pathFromUtf8(*rec->originalPath),rec->kindName(),!rec->kind || rec->hasAudio};
                    if (sourceMedia_.empty() && track.kind == manduo::TrackKind::Video)
                        sourceMedia_ = manduo::pathFromUtf8(*rec->originalPath);
                }
            }
        }
    };
    for (const auto& t : seq.videoTracks) add(t);
    for (const auto& t : seq.audioTracks) add(t);
    if (selectedAssetId_.isEmpty() && sourceMedia_.empty()) {
        manduo::project::SearchQuery candidates;
        candidates.scope="current";
        candidates.limit=32;
        for (const auto& item : store.search(candidates)) {
            auto record=store.getAsset(item.assetVersionId);
            if (!record || !record->originalPath ||
                !QFileInfo(QString::fromStdString(*record->originalPath)).isFile()) continue;
            selectedAssetId_=QString::fromStdString(item.assetVersionId);
            emit selectionChanged();
            break;
        }
    }
    if (!selectedAssetId_.isEmpty()) {
        if (auto rec = store.getAsset(selectedAssetId_.toStdString())) {
            if (rec->originalPath && !rec->originalPath->empty()) sourceMedia_ = manduo::pathFromUtf8(*rec->originalPath);
        }
    }
    int64_t maxFrames = 0;
    for (const auto& t : seq.videoTracks)
        for (const auto& c : t.clips) if (c.enabled) maxFrames = std::max(maxFrames, c.timeline.end);
    for (const auto& t : seq.audioTracks)
        for (const auto& c : t.clips) if (c.enabled) maxFrames = std::max(maxFrames, c.timeline.end);
    scrubGraph_ = std::make_shared<ScrubGraph>();
    scrubGraph_->sequence = std::move(seq);
    scrubGraph_->originals = map;
    for (auto& [id,input]:map) {
        const auto proxy=programProxies_.find(id);
        if (proxy==programProxies_.end()) continue;
        const auto rec=store.getAsset(id);
        if (rec && rec->sha256==proxy->second.sourceHash && std::filesystem::is_regular_file(proxy->second.file))
            input.proxy=proxy->second;
        else {
            programProxies_.erase(proxy);
            if (selectedAssetId_.toStdString()==id) proxyFile_.clear();
            refresh("代理或素材版本已变更，已切回原片，请重建代理");
            emit proxyChanged();
        }
    }
    scrubGraph_->paths = std::move(map);
    proxyRefresh_=false;
    scrubGraph_->length = maxFrames;
    programLength_ = int(std::min<int64_t>(INT_MAX,maxFrames));
    if (programOut_>programLength_) {
        programOut_=programLength_;
        if (programIn_>=programOut_) programIn_=programOut_=monitor_[1].loop=0;
        emit marksChanged();
    }
    auto& ranges = scrubGraph_->videoRanges;
    for (const auto& track : scrubGraph_->sequence.videoTracks) {
        for (const auto& clip : track.clips) {
            if (!track.hidden && clip.enabled) ranges.push_back(clip.timeline);
        }
    }
    for (const auto& cue:scrubGraph_->sequence.captions)
        if (cue.visible && cue.begin<maxFrames) ranges.push_back({cue.begin,std::min(cue.end,maxFrames)});
    std::sort(ranges.begin(), ranges.end(),
        [](const auto& left, const auto& right) { return left.begin < right.begin; });
    size_t merged = 0;
    for (const auto range : ranges) {
        if (merged > 0 && range.begin <= ranges[merged - 1].end)
            ranges[merged - 1].end = std::max(ranges[merged - 1].end, range.end);
        else
            ranges[merged++] = range;
    }
    ranges.resize(merged);
    programBuildPending_ = true;
    // Composite only the drop point. Transport can request the full graph.
    if (deferProgram && droppingImage()) {
        requestPicture(true,false);
        return;
    }
    // The async monitor already reads just the current picture window and
    // prepares its own audio. Leave the full graph pending for synchronous
    // consumers (e.g. an explicit frame grab), even across rapid undo/redo.
    if (workspaceWindow_ && !preparingTrailer_ && asyncMonitor(true) && !ranges.empty() && !keepClock) {
        if (!deferProgram) {
            updateSourceLength();
            if (asyncMonitor(false)) requestPicture(false,false);
            else pullSourceFrame();
            emit framesChanged();
        }
        requestPicture(true,false);
        if (resumeRate) { shuttleRate_=resumeRate; applyShuttleTimer(); }
        return;
    }
    if (deferProgram) {
        if (!scrubGraph_->pictureRangeAt(playhead_) && !programBlank_) {
            publishMonitorFrame(true, blankProgramFrame());
            programBlank_ = framesReady_ = !programFrame_.isNull();
            emit framesChanged();
        }
        buildPendingProgram();
        if (keepClock && activeMonitor_=="program") requestPicture(true,true);
        if (resumeRate) { shuttleRate_=resumeRate; applyShuttleTimer(); }
        return;
    }
    // Race the two visible monitor heads with the required graph build.
    // Never wait for these workers on project open or on asset selection.
    if (workspaceWindow_ && workspaceWindow_->isExposed() && !preparingTrailer_ &&
        asyncMonitor(true) && scrubGraph_->sequence.frameRate.toDouble()>=48) {
        if (activeMonitor_=="program" && programLength_>0) {
            prepareMonitorAudio(false);
            primeMonitor(true,playhead_,true);
        }
        prepareSourceWindow();
    }
    ensureProgramGraph();
    updateSourceLength();
    // An empty program has nothing to play. Arm the source without autoplay.
    if (!playing_ && !programLength_ && sourceLength_ > 0 && !selectedAssetId_.isEmpty())
        activateMonitor(QStringLiteral("source"));
    const bool hasTimelineClips = maxFrames > 0 || std::any_of(scrubGraph_->sequence.audioTracks.begin(), scrubGraph_->sequence.audioTracks.end(),
        [](const auto& track) { return !track.clips.empty(); });
    if (!programGraphReady_ && hasTimelineClips)
        refresh(QString::fromStdString(media_->error()));
    // Prepare the same decoder used by transport while displaying the
    // opening frame. Do not reopen the first GOP on the first play command.
    if (asyncMonitor(true) && asyncMonitor(false) && (programGraphReady_ || !hasTimelineClips)) {
        // Selection can change again in the same event turn. Do not
        // submit a texture from the opening selection after that change.
        for (bool program : {true,false}) {
            const auto serial=program ? programScrubSerial_ : sourceScrubSerial_;
            QTimer::singleShot(0,this,[this,program,serial,context=scrubContext_] {
                if (context!=scrubContext_ || !asyncMonitor(program) ||
                    serial!=(program ? programScrubSerial_ : sourceScrubSerial_)) return;
                if (playing_ && program==(activeMonitor_=="program")) return;
                requestPicture(program,false);
            });
        }
    } else pullFrames();
    } catch (const std::exception& ex) {
        framesReady_ = false;
        refresh(QStringLiteral("Media engine error: %1").arg(QString::fromUtf8(ex.what())));
        emit framesChanged();
    }
#else
    Q_UNUSED(deferProgram);
    framesReady_ = false;
    emit framesChanged();
#endif
}

#ifdef MANDUO_HAS_MEDIA
void Backend::ensureProgramGraph() {
    if (!programBuildPending_ || !scrubGraph_ || !media_) return;
    programBuildPending_ = false;
    media_->setMediaInputs(scrubGraph_->paths);
    media_->setMinFrames(scrubGraph_->length);
    programGraphReady_ = media_->buildGraph(scrubGraph_->sequence,{},false,-1,true);
}

void Backend::buildPendingProgram() {
    if (programBuildRunning_ || !programBuildPending_ || !scrubGraph_) return;
    struct Prepared {
        std::unique_ptr<manduo::media::Engine> engine;
        bool ready = false;
        QImage frame;
        QImage sourceFrame;
    };
    const auto graph = scrubGraph_;
    const auto frame = playhead_;
    const auto source = sourceMedia_;
    const auto sourcePosition = sourcePlayhead_;
    const auto sourceUrl = sourceUrl_;
    const int limit=previewLimit_;
    programBuildRunning_ = true;
    auto* watcher = new QFutureWatcher<std::shared_ptr<Prepared>>(this);
    connect(watcher, &QFutureWatcher<std::shared_ptr<Prepared>>::finished, this, [=, this] {
        const auto prepared = watcher->result();
        watcher->deleteLater();
        programBuildRunning_ = false;
        if (graph == scrubGraph_ && programBuildPending_) {
            programBuildPending_ = false;
            if (prepared->engine && prepared->engine->ok()) media_ = std::move(prepared->engine);
            programGraphReady_ = prepared->ready;
            if (playhead_ == frame && limit==previewLimit_) {
                const bool blank = !graph->pictureRangeAt(frame);
                publishMonitorFrame(true, blank ? blankProgramFrame() : prepared->frame);
                programBlank_ = blank;
                framesReady_ = !programFrame_.isNull();
            }
            if (proxyFile_.isEmpty() && source == sourceMedia_ && sourcePosition == sourcePlayhead_ && sourceUrl == sourceUrl_
                && !prepared->sourceFrame.isNull())
                publishMonitorFrame(false, prepared->sourceFrame);
            emit framesChanged();
        }
        buildPendingProgram();
    });
    watcher->setFuture(QtConcurrent::run([graph, frame, source, sourcePosition, limit, rate=sourceRate_] {
        auto prepared = std::make_shared<Prepared>();
        try {
            prepared->engine = std::make_unique<manduo::media::Engine>();
            prepared->engine->setMediaInputs(graph->paths);
            prepared->engine->setMinFrames(graph->length);
            prepared->ready = prepared->engine->buildGraph(graph->sequence,{},false,-1,true);
            int width = 0, height = 0;
            std::vector<uint8_t> rgb;
            if (prepared->ready && graph->pictureRangeAt(frame)
                && prepared->engine->getFrameRgb(frame, width, height, rgb,limit))
                prepared->frame = rgbToImage(width, height, rgb);
            if (!source.empty() && prepared->engine->getMediaFrameRgb(source, sourcePosition, width, height, rgb, 0, 0, rate))
                prepared->sourceFrame = rgbToImage(width, height, rgb);
        } catch (const std::exception&) {
            prepared->ready = false;
        }
        return prepared;
    }));
}
#endif

void Backend::publishMonitorFrame(bool program, QImage frame, int index) {
    monitorIndex_[program]=frame.isNull() ? -1 : index;
    auto& image = program ? programFrame_ : sourceFrame_;
    auto& url = program ? programUrl_ : sourceUrl_;
    image = std::move(frame);
    url = image.isNull() ? QString{} : QStringLiteral("image://monitor/%1/%2")
        .arg(program ? QStringLiteral("program") : QStringLiteral("source"))
        .arg(++monitorFrameRevision_);
}

QImage Backend::blankProgramFrame() {
#ifdef MANDUO_HAS_MEDIA
    if (scrubGraph_) {
        const auto& seq = scrubGraph_->sequence;
        auto& black = scrubGraph_->black;
        if (black.isNull()) {
            black = QImage(seq.width, seq.height, QImage::Format_RGB888);
            black.fill(Qt::black);
        }
        return black;
    }
#endif
    return {};
}

#ifdef MANDUO_HAS_MEDIA
void Backend::pullSourceFrame() {
    int w=0,h=0;
    std::vector<uint8_t> rgb;
    if (selectedMediaKind()=="audio") {
        if (audioDemand_!=selectedAssetId_) {
            requestThumb(audioDemand_,false);
            audioDemand_=selectedAssetId_;
            requestThumb(audioDemand_,true);
        }
        const auto audio=session_->store().getAsset(selectedAssetId_.toStdString());
        const auto url=audio?cachedThumbUrl(*audio):QString{};
        sourceFrame_=url.isEmpty()?QImage{}:QImage(QUrl(url).toLocalFile());
    } else if (!proxyFile_.isEmpty()) {
        sourceFrame_=proxyFrame(proxyFile_,sourcePlayhead_,sourceLength_);
        if (sourceFrame_.isNull()) {
            proxyFile_.clear();
            programProxies_.erase(selectedAssetId_.toStdString());
            if (!sourceMedia_.empty() && media_->getMediaFrameRgb(sourceMedia_, sourcePlayhead_, w, h, rgb, 0, 0, sourceRate_))
                sourceFrame_=rgbToImage(w,h,rgb);
            emit proxyChanged();
            refresh("代理帧损坏，已切回原片，请重建代理");
        }
    } else if (!sourceMedia_.empty() && media_->getMediaFrameRgb(sourceMedia_, sourcePlayhead_, w, h, rgb, 0, 0, sourceRate_)) {
        sourceFrame_ = rgbToImage(w, h, rgb);
    } else {
        sourceFrame_ = blankProgramFrame();
    }
    if (sourceFrame_.isNull()) sourceFrame_ = blankProgramFrame();
    publishMonitorFrame(false, sourceFrame_);
}
#endif

void Backend::pullFrames(bool playback,bool fullResolution) {
#ifdef MANDUO_HAS_MEDIA
    ++scrubContext_;
    pendingProgramScrub_ = pendingSourceScrub_ = false;
    if (scrubGraph_) for (auto& epoch:scrubGraph_->generation) ++epoch;
    try {
    if (!media_ || !media_->ok()) {
        framesReady_ = false;
        emit framesChanged();
        return;
    }
    ensureProgramGraph();
    int w = 0, h = 0;
    std::vector<uint8_t> rgb;
    // During transport only the active monitor advances. Reopening the stationary
    // source (especially a waveform on disk) here can block the device clock.
    if (!playback || activeMonitor_ == "program") {
    const bool blank = scrubGraph_ && !scrubGraph_->pictureRangeAt(playhead_);
    programFrame_ = blank ? blankProgramFrame() : QImage{};
    programBlank_ = blank;
    if (!blank && programGraphReady_ && media_->getFrameRgb(playhead_, w, h, rgb, playback ? 960 : (fullResolution ? 0 : previewLimit_)))
        programFrame_ = rgbToImage(w, h, rgb);
    publishMonitorFrame(true, programFrame_);
    }
    if (!playback || (activeMonitor_ == "source" && selectedMediaKind()!="audio")) {
        pullSourceFrame();
    }
    framesReady_ = !programFrame_.isNull();
    emit framesChanged();
    } catch (const std::exception& ex) {
        framesReady_ = false;
        programBlank_ = false;
        publishMonitorFrame(true, {});
        refresh(QStringLiteral("Preview error: %1").arg(QString::fromUtf8(ex.what())));
        emit framesChanged();
    }
#endif
}

bool Backend::grabEvidence(int frame, const QString& programPpm, const QString& sourcePpm) {
#ifdef MANDUO_HAS_MEDIA
    setPlayhead(frame);
    pullFrames(false,true);
    const bool okP = writePpm(programPpm, programFrame_);
    const bool okS = writePpm(sourcePpm, sourceFrame_);
    return okP && okS && framesReady_;
#else
    (void)frame;
    (void)programPpm;
    (void)sourcePpm;
    return false;
#endif
}

static QString canvasProjectsPath() {
    const auto storage = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return storage.isEmpty() ? QString() : QDir(storage).filePath("projects");
}

static bool isCanvasProjectId(const QString& id) {
    static const QRegularExpression validId(QStringLiteral("^[a-f0-9]{64}$"));
    return validId.match(id).hasMatch();
}

#include "BackendSequences.inc"

void Backend::activateProject(std::shared_ptr<manduo::application::Session> next, std::shared_ptr<QLockFile> lease) {
    const auto incoming = QString::fromStdString(manduo::pathToUtf8(next->root()));
    const auto key = manduo::library::managedKey(incoming);
    if (!key.isEmpty() && !lease)
        lease = sameProjectDir(projectPath(),incoming) && libraryLease_ ? libraryLease_ : manduo::library::acquire(key);
    endTimelineGesture();
    cancelGainMarquee();
    endThumbBatch();
    invalidateNames();
    stripRevision_=-1;
    stripClips_.clear();
    requestThumb(audioDemand_,false);
    audioDemand_.clear();
    cancelRecognitionForLeave();
    endVoice(false);
    priorVoice_.clear();
    cancelRangeEdit();
    cancelProcessing();
    ++sessionGen_;
    QString clipId;
    QString assetId;
    sequenceParents_.clear();
    const auto prior=appSettings().value(sequencePreference(incoming)).toString().toStdString();
    auto ids = next->store().sequenceIds();
    if (!ids.empty()) {
        next->store().preferSequence(std::find(ids.begin(),ids.end(),prior)!=ids.end()?prior:ids.front());
        ids=next->store().sequenceIds();
    }
    if (!ids.empty()) {
        const auto seq = next->store().loadSequence(ids.front());
        for (const auto& track : seq.videoTracks) {
            if (track.clips.empty()) continue;
            clipId = QString::fromStdString(track.clips.front().clipId);
            assetId = QString::fromStdString(track.clips.front().assetVersionId);
            break;
        }
    }
    if (!ids.empty() && assetId.isEmpty()) {
        const auto seq = next->store().loadSequence(ids.front());
        for (const auto& track : seq.audioTracks) {
            if (track.clips.empty()) continue;
            clipId = QString::fromStdString(track.clips.front().clipId);
            assetId = QString::fromStdString(track.clips.front().assetVersionId);
            break;
        }
    }
    const auto path = QDir(QString::fromStdString(manduo::pathToUtf8(next->root())));
    const auto storage = canvasProjectsPath();
    const bool canvasProject = !storage.isEmpty() && path.absolutePath() == QDir(storage).filePath(path.dirName())
        && isCanvasProjectId(path.dirName());
    const auto name = canvasProject ? QString::fromStdString(next->store().projectName()) : QStringLiteral("未选画布");

    pause();
    cancelImport();
    endThumbBatch();
    indexedSource_.clear();
    ++indexRequest_;
    for(const auto& token : std::as_const(toolTokens_)) token->store(true);
    resetPreviewCache();
    proxyQueue_.close();
    session_ = std::move(next);
    // SQLite's default 1000-page autocheckpoint otherwise performs the WAL
    // sync on the input thread, including during a rapid series of M presses.
    // Keep transactions synchronous. Only copy *committed* pages in the
    // background, on an independent connection, never using a dangling session.
    sqlite3_wal_hook(session_->store().raw(),[](void*,sqlite3* db,const char* schema,int pages) noexcept {
        if (pages<1000 || std::string_view(schema)!="main") return SQLITE_OK;
        try {
            static QThreadPool pool;
            static const bool configured=[] {pool.setMaxThreadCount(1);return true;}();
            (void)configured;
            const std::string path=sqlite3_db_filename(db,"main");
            if (!path.empty() && pool.tryStart([path] {
                sqlite3* raw=nullptr;
                const int rc=sqlite3_open_v2(path.c_str(),&raw,SQLITE_OPEN_READWRITE|SQLITE_OPEN_NOMUTEX,nullptr);
                manduo::project::DbPtr local(raw);
                if (rc!=SQLITE_OK) return;
                // Open the schema before asking SQLite to discover its WAL.
                if (sqlite3_exec(raw,"PRAGMA schema_version",nullptr,nullptr,nullptr)!=SQLITE_OK)return;
                const auto code=sqlite3_wal_checkpoint_v2(raw,"main",SQLITE_CHECKPOINT_PASSIVE,nullptr,nullptr);
                if (code!=SQLITE_OK && code!=SQLITE_BUSY) qWarning()<<"timeline checkpoint"<<code;
            })) return SQLITE_OK;
            if (pages<4096) return SQLITE_OK; // busy worker, retry on the next commit
        } catch (...) { /* A committed edit must never be reported as failed. */ }
        sqlite3_wal_checkpoint_v2(db,schema,SQLITE_CHECKPOINT_PASSIVE,nullptr,nullptr);
        return SQLITE_OK;
    },nullptr);
    libraryLease_ = std::move(lease);
    lastRecoveryRevision_=-1;
    lastRecoveryEdits_=-1;
    pendingAgentRefresh_=false;
    agentMonitor_.setSession(session_);
    canvasName_ = name;
    {
        if (key.isEmpty() || !isCanvasProjectId(key)) {
            liveCanvasId_.clear();
            liveCanvasName_.clear();
            savedCanvasRevision_ = -1;
            savedCanvasMediaEdits_ = 0;
            canvasMediaEdits_ = 0;
            pendingCanvas_ = {};
        } else {
            liveCanvasId_ = key;
            liveCanvasName_ = canvasName_ = QString::fromStdString(session_->store().projectName());
            savedCanvasRevision_ = revision();
            savedCanvasMediaEdits_ = canvasMediaEdits_ = 0;
            appliedContentFingerprint_.clear();
            appliedGraphFingerprint_.clear();
        }
    }
    clearProxySelection();
#ifdef MANDUO_HAS_MEDIA
    programProxies_.clear();
    lightProxyIds_.clear();
    proxyRefresh_=false;
    proxyQueue_.open(projectPath(),[this](const QString& id){return proxyRequest(id);},
        [this](const auto& request,const auto& result){proxyFinished(request,result);},
        [this]{emit proxyChanged();});
#endif
    sourceLength_ = programLength_ = 0;
    programIn_=programOut_=monitor_[1].loop=0;
    marked_ = false;
    monitor_[0].loop = 0;
    playhead_ = sourcePlayhead_ = markIn_ = markOut_ = 0;
    clipsCopiedLast_=false;
    clipboard_.clear();
    clipboardCues_.clear();
    clipboardMarks_.clear();
    resetCaptionEditState();
    selectedClips_.clear();
    if (!clipId.isEmpty()) selectedClips_.append(clipId);
    selectedClipId_ = clipId;
    referenceClipId_ = clipId;
    editTargetKind_ = clipId.isEmpty() ? QString() : QStringLiteral("clip");
    selectedAssetId_ = assetId;
    emit editTargetChanged();
    emit referenceClipChanged();
    emit captionSelectionChanged();
    activateMonitor(QStringLiteral("program"));
    programUrl_.clear();
    sourceUrl_.clear();
    rebuildEngine();
    emit playheadChanged();
    emit sourcePlayheadChanged();
    emit marksChanged();
    refresh(QStringLiteral("就绪"));
}

bool Backend::createProject(const QString& path, const QString& id, const QString& name,int width,int height,int num,int den) {
    try {
        activateProject(manduo::application::SessionRegistry::instance().create(
            manduo::pathFromUtf8(path.toStdString()), id.toStdString(), name.toStdString(), manduo::Rational{num,den},width,height));
        return true;
    } catch (const std::exception& ex) {
        refresh(mapProjectError(QString::fromUtf8(ex.what())));
        return false;
    }
}

void Backend::requestMotion(int token,const QString& request) {
#ifdef MANDUO_HAS_MEDIA
    if (session_) {
        auto session = session_;
        manduo::Id target;
        try {target=session->store().resolveSequence();}
        catch (const std::exception&) {
            emit motionFinished(token,QStringLiteral(R"({"ok":false,"code":"motion_sequence_changed"})"));
            return;
        }
        auto watcher = new QFutureWatcher<QString>(this);
        connect(watcher,&QFutureWatcher<QString>::finished,this,[this,session,watcher,token,target] {
            watcher->deleteLater();
            const auto result = QJsonDocument::fromJson(watcher->result().toUtf8()).object();
            if (session_==session && session->store().sequenceIds().front()!=target) {
                emit motionFinished(token,QStringLiteral(R"({"ok":false,"code":"motion_sequence_changed"})"));
                return;
            }
            if (session_ == session && result.value("timelineChanged").toBool()) {
                refresh(QStringLiteral("已添加动态模板"));
                rebuildEngine();
            }
            emit motionFinished(token,session_ == session ? watcher->result()
                : QStringLiteral(R"({"ok":false,"code":"motion_project_changed"})"));
        });
        watcher->setFuture(QtConcurrent::run([session,request,target] {
            auto input = nlohmann::json::parse(request.toStdString(),nullptr,false);
            if (input.is_object()) {
                if (input.contains("sequenceId") && input["sequenceId"]!=target)
                    return QStringLiteral(R"({"ok":false,"code":"motion_sequence_changed"})");
                const auto action=input.find("action");
                if (action!=input.end() && (*action=="capabilities" || *action=="local.media" || *action=="local.references"
                    || *action=="local.changes" || *action=="local.changesAck" || *action=="local.sync"))
                    input["sequenceId"]=target;
            }
            return QString::fromStdString(manduo::MotionProjectClient::request(session->store(),input).dump());
        }));
        return;
    }
#endif
    emit motionFinished(token,QStringLiteral(R"({"ok":false,"code":"motion_no_project"})"));
}

bool Backend::openProject(const QString& path) {
    try {
        activateProject(manduo::application::SessionRegistry::instance().openExisting(
            manduo::pathFromUtf8(path.toStdString())));
        return true;
    } catch (const std::exception& ex) {
        refresh(mapProjectError(QString::fromUtf8(ex.what())));
        if (QFileInfo(QDir(path).filePath(".recovery")).isDir()) inspectBackups(path);
        return false;
    }
}

QString Backend::search(const QString& text) const {
    QJsonArray arr;
    if (!session_) return QStringLiteral("[]");
    manduo::project::SearchQuery q;
    q.text = text.toStdString();
    for (const auto& hit : session_->store().search(q)) {
        QJsonObject o;
        o.insert("assetVersionId", QString::fromStdString(hit.assetVersionId));
        o.insert("alias", QString::fromStdString(hit.alias));
        arr.append(o);
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

static QString projectWriteFailure(const manduo::project::SqliteError& e) {
    if ((e.code & 255) == SQLITE_FULL)
        return QStringLiteral("工程空间不足，请释放磁盘空间后重试");
    return QStringLiteral("无法写入工程，请检查目录权限和磁盘连接后重试");
}

bool Backend::undo() {
    if (!session_) return false;
    manduo::CommitResult result;
    try {
        result = session_->store().undo({}, newClipId("ui-undo"));
    } catch (const manduo::project::SqliteError& e) {
        refresh(projectWriteFailure(e));
        return false;
    }
    invalidateNames();
    if (result.ok && !stripSequence_.sequenceId.empty() && stripSequence_.sequenceId!=session_->store().resolveSequence()) {
        sequenceParents_.clear();
        focusSequence(session_->store().resolveSequence());
        refresh("已撤销 · "+QString::fromStdString(viewSequence().name));
        return true;
    }
    refresh(result.ok ? QStringLiteral("已撤销") : QStringLiteral("没有可撤销的操作"));
    if (result.ok) rebuildEngine();
    return result.ok;
}

bool Backend::redo() {
    if (!session_) return false;
    manduo::CommitResult result;
    try {
        result = session_->store().redo({}, newClipId("ui-redo"));
    } catch (const manduo::project::SqliteError& e) {
        refresh(projectWriteFailure(e));
        return false;
    }
    invalidateNames();
    if (result.ok && !stripSequence_.sequenceId.empty() && stripSequence_.sequenceId!=session_->store().resolveSequence()) {
        sequenceParents_.clear();
        focusSequence(session_->store().resolveSequence());
        refresh("已重做 · "+QString::fromStdString(viewSequence().name));
        return true;
    }
    refresh(result.ok ? QStringLiteral("已重做") : QStringLiteral("没有可重做的操作"));
    if (result.ok) rebuildEngine();
    return result.ok;
}

void Backend::startAudition() {
    auditionPending_=false;
    auditionTimer_.start(400);
#ifdef MANDUO_HAS_MEDIA
    if (listener_) refresh(monitor_[activeMonitor_=="program"].level() > 0
        ? QStringLiteral("正在试听当前片段") : QStringLiteral("当前监听已静音，请点击扬声器恢复"));
#endif
}

void Backend::togglePlay() {
    if (playing_ || shuttleRate_ != 0) {
        pause();
        return;
    }
    shuttleRate_ = 1;
    applyShuttleTimer();
}

void Backend::pause() {
    shuttleRate_ = 0;
    applyShuttleTimer();
}

void Backend::stop() {
    shuttleRate_ = 0;
    applyShuttleTimer();
}

QStringList Backend::outputDevices() const {
    QStringList devices;
#ifdef MANDUO_HAS_MEDIA
    for (const auto& device : manduo::media::Engine::outputDevices())
        devices.append(QString::fromStdString(device));
#endif
    return devices;
}

void Backend::selectOutputDevice(const QString& name) {
    outputDevice_ = name;
    emit outputDeviceChanged();
    if (playing_) applyShuttleTimer();
}

void Backend::monitorOptions(bool program, int loop, int volume, bool muted) {
    if (loop==2 && (program ? programOut_<=programIn_ : !marked_)) loop=0;
    auto& option = monitor_[program];
    bool restart = option.loop != loop;
    option = {loop, std::clamp(volume, 0, 100), muted};
#ifdef MANDUO_HAS_MEDIA
    if (restart && !playing_) queueMonitorAudio();
#endif
    if (!playing_ || program != (activeMonitor_ == "program")) return;
    if (restart) applyShuttleTimer();
#ifdef MANDUO_HAS_MEDIA
    else if (listener_) listener_->setListenVolume(option.level());
#endif
}

bool Backend::markProgram(bool out) {
    if (playhead_<0 || playhead_>=programLength_) return false;
    if (out) {
        programOut_=playhead_+1;
        if (programIn_>=programOut_) programIn_=0;
    } else {
        programIn_=playhead_;
        if (programOut_<=programIn_) programOut_=programLength_;
    }
    emit marksChanged();
    if (playing_ && activeMonitor_=="program" && monitor_[1].loop==2) applyShuttleTimer();
    return true;
}

void Backend::clearProgramMarks() {
    programIn_=programOut_=0;
    if (monitor_[1].loop==2) {
        monitor_[1].loop=0;
        if (playing_ && activeMonitor_=="program") applyShuttleTimer();
    }
    emit marksChanged();
}

void Backend::clearMarks() {
    marked_ = false;
    if (monitor_[0].loop==2) monitor_[0].loop=0;
    markIn_ = 0;
    markOut_ = sourceLength_;
    emit marksChanged();
    if (playing_ && activeMonitor_=="source") applyShuttleTimer();
}

#ifdef MANDUO_HAS_MEDIA
manduo::Sequence Backend::listeningSequence(bool program,int end) const {
    auto seq = scrubGraph_->sequence;
    if (program) {
        const auto& saved=viewSequence();
        seq.masterGainDb=saved.masterGainDb;
        for (auto* tracks:{&seq.audioTracks,&seq.videoTracks}) for (auto& t:*tracks)
            if (auto* applied=manduo::findTrack(saved,t.trackId)) {
                t.gainDb=applied->gainDb;t.pan=applied->pan;t.solo=applied->solo;t.muted=applied->muted;
            }
        // A later play, seek or device change needs the saved gains without
        // modifying a snapshot that the picture workers may still be using.
        if (!programGainEdits_.empty() || !programGainCurves_.empty()) {
            for (auto& track : seq.audioTracks) for (auto& clip : track.clips) {
                const auto edit = programGainEdits_.find(clip.clipId);
                if (edit != programGainEdits_.end()) clip.audio.gainDb = edit->second;
                const auto curve = programGainCurves_.find(clip.clipId);
                if (curve != programGainCurves_.end()) clip.transform = curve->second;
            }
        }
    }
    else {
        seq.frameRate = sourceRate_;
        seq.masterGainDb=0;
        seq.videoTracks.clear();
        seq.audioTracks.clear();
        manduo::Track audio;
        audio.trackId = "A1";
        audio.kind = manduo::TrackKind::Audio;
        audio.clips.push_back({"source","input","A1",{0,end},sourceFromFrames(0,seq.frameRate),
                               sourceFromFrames(end,seq.frameRate)});
        audio.clips.front().audio=sourceRoute(selectedAssetId_.toStdString());
        seq.audioTracks.push_back(audio);
    }
    return seq;
}

struct Backend::AudioPreparation : QTimer {
    explicit AudioPreparation(Backend* owner) : QTimer(owner) {}
    MonitorStart key;
    std::weak_ptr<ScrubGraph> graph;
    std::shared_ptr<std::atomic_bool> cancelled=std::make_shared<std::atomic_bool>(false);
    QFuture<std::unique_ptr<manduo::media::Engine>> result;
    QFuture<void> resident;
    QElapsedTimer elapsed;
    std::unique_ptr<manduo::media::Engine> ready;
    bool requested=false,headReady=false,claimed=false,opened=false;
};

void Backend::discardAudioPreparation(bool replacing) {
    prepareTimer_.stop();
    auto* job=std::exchange(audioPreparation_,nullptr);
    if (!job) return;
    job->stop();
    job->cancelled->store(true);
    if (!replacing) thumbnails_->setPlaying(false);
    // Destroy even a completed, unclaimed graph away from the UI. Serialize
    // teardown with the next build because MLT closes under its cache lock.
    if (job->ready)
        (void)QtConcurrent::run(&listeningPool_,[old=std::move(job->ready)]() mutable { old.reset(); });
    else if (!job->claimed && job->result.isValid())
        (void)QtConcurrent::run(&listeningPool_,[old=std::move(job->result)]() mutable {
            if (old.isFinished() && !old.isCanceled()) old.takeResult();
        });
    job->deleteLater();
}

void Backend::queueMonitorAudio() {
    // Coalesce selection/seek signals and let the current edit commit its
    // gain/automation overlays before taking an immutable snapshot.
    if (!playing_ && !shuttleRate_ && workspaceWindow_ && !preparingTrailer_)
        prepareTimer_.start(24);
}

void Backend::prepareMonitorAudio(bool play) {
    const bool program=activeMonitor_=="program";
    if (!session_ || !asyncMonitor(program) || (!program && selectedMediaKind()=="image")) {
        discardAudioPreparation();
        return;
    }
    const auto rate=program ? scrubGraph_->sequence.frameRate : sourceRate_;
    const auto loop=monitor_[program].loop;
    const auto range=MonitorStart::range(program?programLength_:sourceLength_,
        program?programIn_:markIn_,program?programOut_:markOut_,loop);
    if (range.end<=range.begin || (!play && ((!program && rate.toDouble()<48) || !workspaceWindow_ ||
                                              !workspaceWindow_->isExposed()))) {
        discardAudioPreparation();
        return;
    }
    const int pos=play ? clockStart_ : range.forward(program ? playhead_ : sourcePlayhead_);
    const auto asset=program ? std::string{} : selectedAssetId_.toStdString();
    MonitorStart key{range,pos,program,loop!=0,session_->store().currentRevision(),asset,
                     program ? std::filesystem::path{} : sourceMedia_,rate,
                     program ? manduo::AudioParams{} : sourceRoute(asset)};
    auto* job=audioPreparation_;
    if (job && (job->graph.lock()!=scrubGraph_ || job->key!=key ||
                (play && (job->claimed || job->result.isCanceled())))) {
        discardAudioPreparation(true);
        job=nullptr;
    }
    if (!outputDriverPrepared_) {
        outputDriverPrepared_=true;
        if (!play) {
            (void)QtConcurrent::run(&listeningPool_,[device=outputDevice_.toStdString()] {
                manduo::media::Engine::prepareOutputDriver(device);
            });
        }
    }
    if (!job) {
        job=audioPreparation_=new AudioPreparation(this);
        job->key=key;
        job->graph=scrubGraph_;
        auto seq=listeningSequence(program,range.end);
        auto inputs=program ? scrubGraph_->originals :
            manduo::media::MediaInputs{{"input",{sourceMedia_,"audio",true}}};
        job->result=QtConcurrent::run(&listeningPool_,[seq=std::move(seq),inputs=std::move(inputs),key,cancelled=job->cancelled]() mutable
            -> std::unique_ptr<manduo::media::Engine> {
            if (cancelled->load()) return {};
            auto engine=std::make_unique<manduo::media::Engine>();
            if (!key.program && !key.frame && !key.loop && key.route==manduo::AudioParams{} &&
                engine->ok() && engine->primeMp4Stereo(key.path,key.bounds.end,key.rate))
                return engine;
            engine->setMediaInputs(std::move(inputs));
            engine->setMinFrames(key.bounds.end);
            if (!engine->ok() || !engine->buildGraph(seq,{},key.program,key.frame) ||
                cancelled->load() || !engine->primeListening(key.frame,key.bounds.begin,key.bounds.end,key.loop)) return {};
            return engine;
        });
        connect(job,&QTimer::timeout,this,[this,job] {
            if (audioPreparation_==job) pollMonitorAudio(job);
        });
        job->setTimerType(Qt::PreciseTimer);
    } else {
        if (!play) return;
    }
    if (play && workspaceWindow_ && workspaceWindow_->isExposed())
        job->resident=scrubGraph_->buffer[program].prepareResident(pos,clockEnd_,job->cancelled);
    job->requested=play;
    job->elapsed.start();
    thumbnails_->setPlaying(true);
    job->start(play?4:8);
    // Use the next event-loop turn when already prepared. Keep the periodic
    // check for real work in flight, and let a synchronous pause win.
    if (play) QTimer::singleShot(0,job,[this,job] {
        if (audioPreparation_==job) pollMonitorAudio(job);
    });
}

void Backend::pollMonitorAudio(AudioPreparation* job) {
    const auto& key=job->key;
    const bool program=key.program;
    const bool visible=workspaceWindow_ && workspaceWindow_->isExposed();
    if (!job->requested) {
        // A short warm-up is enough. Leave the exact paused image in place,
        // then allow background work even if the user never presses Play.
        if (job->elapsed.elapsed()>=650 || !visible) {
            job->stop();
            thumbnails_->setPlaying(false);
        } else workspaceWindow_->update();
        return;
    }
    const auto restart=[this] {
        const bool audition=auditionPending_;
        applyShuttleTimer();
        if (audition && playing_) {
            if (audioPreparation_ && audioPreparation_->requested) auditionPending_=true;
            else startAudition();
        }
    };
    if (!playing_) { discardAudioPreparation(); return; }
    if (!session_ || job->graph.lock()!=scrubGraph_ || !asyncMonitor(program) ||
        program!=(activeMonitor_=="program")) {
        restart();
        return;
    }
    auto& buffer=scrubGraph_->buffer[program];
    if (visible) {
        if (!job->headReady) {
            const auto first=buffer.lookup(key.frame,false);
            if (!first.isNull()) {
                job->headReady=true;
                const auto& current=program ? programFrame_ : sourceFrame_;
                // Keep an exact still until the playback clock publishes
                // its first live texture. Do not upload that texture twice.
                if (monitorIndex_[program]!=key.frame || current.isNull())
                    requestPicture(program,true);
            }
        }
        workspaceWindow_->update();
    }

    using Trace=manduo::media::PlaybackTrace;
    auto* trace=Trace::capture.load();
    if (!job->claimed && job->result.isFinished()) {
        job->claimed=true;
        job->ready=job->result.takeResult();
        if (job->ready) {
            const auto stamp=trace ? Trace::now() : 0;
            job->opened=job->ready->openListeningDevice(outputDevice_.toStdString());
            if (trace) trace->closes.put({stamp,"deviceOpen",key.frame,0,Trace::now()-stamp,0,0});
        }
    }
    const bool graph=!job->ready || job->ready->listeningUsesGraph();
    const bool blocked=thumbnails_->blocksPlayback(graph);
    const bool runway=!job->resident.isRunning() && buffer.ready(key.frame,clockEnd_);
    // A composited frame may never appear in the direct-decode queue
    // (different geometry, grades or overlapping layers). The exact still
    // already on screen is also a valid start at the same position.
    const bool onScreen=monitorIndex_[program]==key.frame &&
                        !(program ? programFrame_ : sourceFrame_).isNull();
    const bool needImage=visible && !job->headReady && !onScreen;
    if (trace) {
        const int pending=(!job->claimed) | (blocked<<1) | (!runway<<2) | (needImage<<3);
        trace->closes.put({Trace::now(),"prepareWait",key.frame,pending,
            job->elapsed.nsecsElapsed()/1000,graph,!thumbnails_->idle()});
    }
    if (!job->claimed || blocked) return;
    // A cached head and contiguous pictures are the actual inputs to
    // the sync latch. Counting unrelated window swaps delayed warm starts.
    if (job->elapsed.elapsed()<500 && (!runway || needImage)) return;
    if (session_->store().currentRevision()!=key.revision ||
        (!program && (key.asset!=selectedAssetId_.toStdString() || key.path!=sourceMedia_ ||
                      key.rate!=sourceRate_ || key.route!=sourceRoute(key.asset)))) {
        restart();
        return;
    }
    job->stop();
    audioPreparation_=nullptr;
    auto ready=std::move(job->ready);
    const bool opened=job->opened;
    job->deleteLater();
    if (!ready) {
        refresh(tr("无法读取声音，请检查原片并重新选择音流与声道"));
    } else if (opened && ready->resumeListening(monitor_[program].level())) {
        listener_=std::move(ready);
        if (program) {
            listener_->setListenMix(viewSequence());
            for (const auto& [id,gain]:programGainEdits_) listener_->setListenClipGain(id,gain);
            for (const auto& [id,curve]:programGainCurves_) listener_->setListenClipAutomation(id,curve);
        }
    } else refresh(QStringLiteral("无法监听，请在「更多播放选项 → 音频输出」中选择设备"));
    startPlaybackClock();
    if (auditionPending_) startAudition();
}
#endif

void Backend::applyShuttleTimer() {
    auditionPending_=false;
    auditionTimer_.stop();
    playTimer_.stop();
    disconnect(monitorLatch_);
    disconnect(monitorPresented_);
    disconnect(monitorSync_);
    monitorSync_={};
#ifdef MANDUO_HAS_MEDIA
    prepareTimer_.stop();
    if (playing_ || shuttleRate_!=1) discardAudioPreparation();
    const bool wasPlaying=playing_;
    if (proxyRefresh_ && !wasPlaying && shuttleRate_ && session_) rebuildEngine(false,true);
    if (media_) media_->stopPreview();
    if (listener_ && (activeMonitor_=="program" || clockFps_>=48) && asyncMonitor(activeMonitor_=="program")) {
        // Stop callbacks and join the decoder before reporting pause. Only
        // release the detached MLT graph in the background, ahead of any
        // subsequent pre-roll on the same serial worker.
        using Trace=manduo::media::PlaybackTrace;
        auto* trace=Trace::capture.load();
        const auto stamp=trace ? Trace::now() : 0;
        listener_->stopListening();
        if (trace) trace->closes.put({stamp,"deviceClose",0,0,Trace::now()-stamp,0,0});
        (void)QtConcurrent::run(&listeningPool_,[old=std::move(listener_),trace]() mutable {
            const auto stamp=trace ? Trace::now() : 0;
            old.reset();
            if (trace) trace->closes.put({stamp,"graphClose",0,0,Trace::now()-stamp,0,0});
        });
    } else listener_.reset();
    if (!audioPreparation_) thumbnails_->setPlaying(false);
    busPeak_=0;busLufs_=-200;
    mixLevels_.clear();meterClock_.invalidate();emit mixLevelsChanged();
    peaks_[0] = peaks_[1] = 0;
    emit levelsChanged();
#endif
    const bool program = activeMonitor_ == "program";
    auto& pos = program ? playhead_ : sourcePlayhead_;
    const auto& option = monitor_[program];
    const int first=program ? programIn_ : markIn_;
    const int last=program ? programOut_ : markOut_;
    const int duration=program ? programLength_ : sourceLength_;
    const auto range=MonitorStart::range(duration,first,last,option.loop);
    clockBegin_=range.begin;
    clockEnd_=range.end;
    if (!session_ || !shuttleRate_ || clockEnd_ <= clockBegin_) {
        playing_ = false;
        shuttleRate_ = 0;
#ifdef MANDUO_HAS_MEDIA
        discardAudioPreparation();
        if (wasPlaying && session_ && proxyRefresh_) rebuildEngine(false,true);
        else if (wasPlaying && session_ && asyncMonitor(program))
            requestPicture(program,false);
#endif
        emit playingChanged();
        return;
    }
    if (shuttleRate_<0 && pos==clockBegin_ && !option.loop) {
        shuttleRate_=0;
        playing_=false;
        emit playingChanged();
        return;
    }
    if (pos < clockBegin_ || pos >= clockEnd_ || (shuttleRate_ > 0 && pos == clockEnd_-1)
        || (shuttleRate_ < 0 && pos == clockBegin_)) {
        pos = shuttleRate_ > 0 ? clockBegin_ : clockEnd_-1;
        if (program) emit playheadChanged(); else emit sourcePlayheadChanged();
#ifdef MANDUO_HAS_MEDIA
        if (!asyncMonitor(program))
#endif
            pullFrames();
    }
    auto& store = session_->store();
    clockFps_ = program ? double(store.frameRateNum()) / store.frameRateDen() : sourceFps();
    clockStart_ = pos;
    playedSamples_ = 0;
#ifdef MANDUO_HAS_MEDIA
    if (shuttleRate_==1 && asyncMonitor(program)) {
        scrubGraph_->buffer[!program].suspend(-1,true);
        if (program && !previewPath_.isEmpty() && !previewValid()) {
            resetPreviewCache();
            refresh(tr("预览缓存或原片已变化，请重新生成"));
        }
        playingPreview_=program ? previewPath_ : QString{};
        if (program) scrubGraph_->buffer[true].select(manduo::pathFromUtf8(playingPreview_.toStdString()),scrubGraph_->sequence.frameRate,previewLimit_);
        else selectMonitorBuffer(false);
        primeMonitor(program,pos,true);
    }
    if (shuttleRate_ == 1 && scrubGraph_ && (program || (!sourceMedia_.empty() && selectedMediaKind()!="image"))) {
        if (program && !asyncMonitor(true) && !scrubGraph_->videoRanges.empty()) {
            ensureProgramGraph();
            if (programGraphReady_) media_->startPreview(pos+1,clockEnd_,960);
        }
        // The listening graph excludes picture-only tracks. Preparing it on
        // the GUI thread made every 24/25/30 fps resume reopen all the video files.
        if ((program || clockFps_>=48) && asyncMonitor(program) && workspaceWindow_) {
            prepareMonitorAudio(true);
            playing_=true;
            emit playingChanged();
            return;
        }
        discardAudioPreparation();
        auto engine = std::make_unique<manduo::media::Engine>();
        auto seq=listeningSequence(program,clockEnd_);
        if (program) engine->setMediaInputs(scrubGraph_->originals);
        else engine->setMediaInputs({{"input",{sourceMedia_,"audio",true}}});
        engine->setMinFrames(clockEnd_);
        if (engine->ok() && !engine->buildGraph(seq, {}, program, pos))
            refresh(tr("无法读取声音，请检查原片并重新选择音流与声道"));
        else if (engine->ok() && engine->listen(pos, clockBegin_, clockEnd_, option.loop != 0, option.level(), outputDevice_.toStdString()))
            listener_ = std::move(engine);
        else refresh(QStringLiteral("无法监听，请在「更多播放选项 → 音频输出」中选择设备"));
    }
#endif
    playing_=true;
    startPlaybackClock();
    emit playingChanged();
}

void Backend::startPlaybackClock() {
    clock_.restart();
#ifdef MANDUO_HAS_MEDIA
    const bool program=activeMonitor_=="program";
    // Avoid rendering the paused frame twice before the first clock tick.
    if (asyncMonitor(program) && (monitorIndex_[program]!=clockStart_ ||
        (program ? programFrame_ : sourceFrame_).isNull())) requestPicture(program,true);
    if (shuttleRate_==1 && clockFps_>=48 && asyncMonitor(program) && workspaceWindow_) {
        videoSamples_=sampleAt_=lastSync_=0;
        // Sample the device just before Qt synchronizes the scene. Keep a
        // timer for minimized/occluded windows where animation may stop.
        auto pending=std::make_shared<std::atomic_bool>(true);
        monitorLatch_=connect(workspaceWindow_,&QQuickWindow::beforeSynchronizing,this,[pending] {
            pending->store(false);
        },Qt::DirectConnection);
        // During a slow presentation (including window activation), a
        // request from afterAnimating can be folded into that same frame.
        // Re-arm from the GUI queue after the swap. Only afterAnimating
        // samples the clock, so this cannot consume another picture.
        monitorPresented_=connect(workspaceWindow_,&QQuickWindow::frameSwapped,this,[this] {
            if (playing_ && monitorSync_ && workspaceWindow_ && workspaceWindow_->isExposed() &&
                clock_.nsecsElapsed()-lastSync_>=5000000)
                workspaceWindow_->update();
        },Qt::QueuedConnection);
        monitorSync_=connect(workspaceWindow_,&QQuickWindow::afterAnimating,this,[this,pending,program] {
            lastSync_=clock_.nsecsElapsed();
            // More than one animation callback may precede a scene sync.
            // Don't overwrite the image waiting to be sampled by Qt.
            if (!pending->exchange(true)) tickPlayback();
            // An early sync with no new texture need not schedule another
            // immediately. The timer covers empty swaps and occlusion.
            if (playing_ && pending->load() && workspaceWindow_ && workspaceWindow_->isExposed() &&
                (monitor_[program].loop || playedSamples_>(1LL+(program ? playhead_ : sourcePlayhead_)-clockStart_)*48000./clockFps_))
                workspaceWindow_->update();
        });
        workspaceWindow_->update();
    }
#endif
    playTimer_.start(4);
    emit playbackStarted();
}

qint64 Backend::deviceSamples() const {
#ifdef MANDUO_HAS_MEDIA
    if (listener_) return listener_->listenSamples();
#endif
    return -1;
}

qint64 Backend::lastPulse() const {
#ifdef MANDUO_HAS_MEDIA
    if (listener_) return listener_->lastPulse();
#endif
    return -1;
}

void Backend::tickPlayback() {
    if (!playing_) return;
    const bool program = activeMonitor_ == "program";
    auto& pos = program ? playhead_ : sourcePlayhead_;
    qint64 next = clockStart_ + qint64(clock_.elapsed() * clockFps_ * std::abs(shuttleRate_) / 1000.) * (shuttleRate_ > 0 ? 1 : -1);
#ifdef MANDUO_HAS_MEDIA
    if (listener_) {
        const auto samples = listener_->listenSamples();
        if (samples >= 0) {
            auto visible=samples;
            if (monitorSync_) {
                // Smooth the 512-sample device callbacks. Follow actual
                // consumption, never advance through a starved audio buffer.
                const auto now=clock_.nsecsElapsed();
                const auto elapsed=std::llround((now-sampleAt_)*48000./1.e9);
                sampleAt_=now;
                videoSamples_=std::clamp<qint64>(videoSamples_+elapsed,
                    std::max<qint64>(0,samples-1024),samples);
                const auto* screen=workspaceWindow_ ? workspaceWindow_->screen() : nullptr;
                visible=MonitorStart::presentationSamples(videoSamples_,samples,
                    screen && workspaceWindow_->isExposed() ? screen->refreshRate() : 0.,clockFps_);
            }
            playedSamples_ = samples;
            // A callback ending exactly on a boundary has not read the next frame yet.
            const auto span = std::llround((clockEnd_-clockStart_) * 48000. / clockFps_);
            next = !monitor_[program].loop && samples>=span ? clockEnd_ :
                clockStart_ + qint64(std::max<qint64>(0,visible-1) * clockFps_ / 48000.);
            busPeak_=listener_->busPeak();busLufs_=listener_->momentaryLufs();
            if (program && (!meterClock_.isValid() || meterClock_.elapsed()>=40)) {
                meterClock_.start();
                for (const auto& [id,p]:listener_->takeMixPeaks()) {
                    auto& row=mixLevels_[QString::fromStdString(id)];
                    auto prev=row.toList();
                    row=QVariantList{std::max(double(p[0]),prev.value(0).toDouble()*.70),
                                     std::max(double(p[1]),prev.value(1).toDouble()*.70)};
                }
                emit mixLevelsChanged();
            }
            if (clockFps_<48 || !levelClock_.isValid() || levelClock_.elapsed()>=20) {
                levelClock_.restart();
                for (int i=0;i<2;++i) peaks_[i] = listener_->listenPeak(i);
                emit levelsChanged();
            }
        } else {
            listener_.reset();
            refresh(QStringLiteral("监听已中断，请在「更多播放选项 → 音频输出」中重选设备"));
            mixLevels_.clear();emit mixLevelsChanged();
            busPeak_=0;busLufs_=-200;
            peaks_[0] = peaks_[1] = 0;
            emit levelsChanged();
            clockStart_ = pos;
            clock_.restart();
            next = pos;
        }
    }
#endif
    const qint64 length = clockEnd_ - clockBegin_;
    if (monitor_[program].loop && length > 0)
        next = clockBegin_ + ((next - clockBegin_) % length + length) % length;
    if (monitorSync_) {
        bool nextReady=false;
#ifdef MANDUO_HAS_MEDIA
        if (next>pos+1 && pos<clockEnd_-1 && asyncMonitor(program))
            nextReady=!scrubGraph_->buffer[program].lookup(pos+1,false).isNull();
#endif
        next=manduo::monitor::nextPicture(pos,next,clockStart_,clockEnd_,clockFps_,
                                         monitor_[program].loop,nextReady);
    }
    const bool done = next >= clockEnd_ || next < clockBegin_;
    const int target = int(std::clamp<qint64>(next, clockBegin_, clockEnd_-1));
    if (pos != target) {
#ifdef MANDUO_HAS_MEDIA
        // If a sequential decode is a frame late, retry on the next
        // scene sync rather than racing a second decoder through its GOP.
        // Keep the audio clock running and allow catch-up after a stall.
        if (monitorSync_ && !done && !monitor_[program].loop && target==pos+1 &&
            next==target && deviceSamples()>=0 && asyncMonitor(program) &&
            deviceSamples()<(target-clockStart_+3)*48000./clockFps_ &&
            scrubGraph_->buffer[program].waitingFor(target)) return;
        const int previous=pos;
#endif
        pos = target;
        if (program) emit playheadChanged(); else emit sourcePlayheadChanged();
#ifdef MANDUO_HAS_MEDIA
        if (asyncMonitor(program)) {
            // On loop wrap an older picture must never replace the new head.
            if ((shuttleRate_>0 && target<previous) || (shuttleRate_<0 && target>previous))
                ++scrubGraph_->generation[program];
            if (!done) requestPicture(program,true);
        } else
#endif
            pullFrames(true);
    }
    if (done) pause();
}

void Backend::pressJ() {
    if (shuttleRate_ > 0 || shuttleRate_ == 0) shuttleRate_ = -1;
    else if (shuttleRate_ == -1) shuttleRate_ = -2;
    else shuttleRate_ = -4;
    applyShuttleTimer();
}

void Backend::pressK() { pause(); }

void Backend::pressL() {
    if (shuttleRate_ < 0 || shuttleRate_ == 0) shuttleRate_ = 1;
    else if (shuttleRate_ == 1) shuttleRate_ = 2;
    else shuttleRate_ = 4;
    applyShuttleTimer();
}

void Backend::step(int frames) {
    if (!presentingAgent_) agentMonitor_.pauseFollow(true);
    if (playing_) pause();
    if (activeMonitor_ == "source") {
        sourcePlayhead_ = pts_.empty() ? std::clamp(sourcePlayhead_ + frames, 0, std::max(0, sourceLength_-1))
            : frameSlot(std::clamp(displayIndex(sourcePlayhead_)+frames,0,int(pts_.size())-2));
        emit sourcePlayheadChanged();
    } else {
        playhead_ = std::max(0, playhead_ + frames);
        emit playheadChanged();
    }
#ifdef MANDUO_HAS_MEDIA
    const bool program = activeMonitor_=="program";
    if (asyncMonitor(program)) {
        requestPicture(program,false);
        return;
    }
#endif
    pullFrames();
}

QVariantList Backend::timelineMarkers() const {
    QVariantList markers;
    if (!session_ || session_->store().sequenceIds().empty()) return markers;
    for (const auto& m:viewSequence().markers) {
        markers.append(QVariantMap{{"frame",int(m.frame)},{"name",QString::fromStdString(m.name)},
                                   {"binding",QString::fromStdString(m.binding)},{"id",QString::fromStdString(m.id)},
                                   {"clipId",QString::fromStdString(m.clipId)}});
    }
    return markers;
}

QVariantList Backend::timelineNotes() const {
    QVariantList out;
    if (!session_ || session_->store().sequenceIds().empty()) return out;
    auto notes = viewSequence().notes;
    manduo::sortNotes(notes);
    out.reserve(static_cast<int>(notes.size()));
    for (int i = 0; i < static_cast<int>(notes.size()); ++i) {
        const auto& n = notes[static_cast<size_t>(i)];
        out.append(QVariantMap{
            {"id", QString::fromStdString(n.id)},
            {"index", i + 1},
            {"begin", static_cast<int>(n.begin)},
            {"end", static_cast<int>(n.end)},
            {"text", QString::fromStdString(n.text)}
        });
    }
    return out;
}

QVariantMap Backend::addTimelineNote(int begin, int end, const QString& text, int expectedRevision) {
    if (!session_ || session_->store().sequenceIds().empty())
        return {{"ok", false}, {"error", tr("请先打开工程")}};
    const auto& seq = viewSequence();
    if (expectedRevision >= 0 && seq.revision != expectedRevision)
        return {{"ok", false}, {"error", tr("工程已更新，请重试")}};
    if (!manduo::validNoteRange(begin, end))
        return {{"ok", false}, {"error", tr("范围无效：开始需 ≥ 0 且至少保留 1 帧")}};
    const std::string rawText = text.toStdString();
    if (rawText.size() > manduo::kMaxNoteTextBytes)
        return {{"ok", false}, {"error", tr("修改意见超出长度限制")}};
    const auto id = newClipId("note");
    const bool ok = commitOps({manduo::AddNote{id, begin, end, rawText}}, tr("已添加便签"), &seq);
    if (!ok) return {{"ok", false}, {"error", status_}};
    return {{"ok", true}, {"id", QString::fromStdString(id)}, {"error", QString{}}};
}

QVariantMap Backend::setTimelineNoteRange(const QString& id, int begin, int end, int expectedRevision) {
    if (!session_ || session_->store().sequenceIds().empty())
        return {{"ok", false}, {"error", tr("请先打开工程")}};
    const auto& seq = viewSequence();
    if (expectedRevision >= 0 && seq.revision != expectedRevision)
        return {{"ok", false}, {"error", tr("工程已更新，请重试")}};
    if (!manduo::validNoteRange(begin, end))
        return {{"ok", false}, {"error", tr("范围无效：开始需 ≥ 0 且至少保留 1 帧")}};
    const auto noteId = id.toStdString();
    const auto it = std::find_if(seq.notes.begin(), seq.notes.end(), [&](const manduo::TimelineNote& n){ return n.id == noteId; });
    if (it == seq.notes.end())
        return {{"ok", false}, {"error", tr("便签不存在或已被删除")}};
    if (it->begin == begin && it->end == end)
        return {{"ok", true}, {"id", id}, {"error", QString{}}};
    const bool ok = commitOps({manduo::SetNoteRange{noteId, begin, end}}, tr("已调整便签范围"), &seq);
    if (!ok) return {{"ok", false}, {"error", status_}};
    return {{"ok", true}, {"id", id}, {"error", QString{}}};
}

QVariantMap Backend::setTimelineNoteText(const QString& id, const QString& text, int expectedRevision) {
    if (!session_ || session_->store().sequenceIds().empty())
        return {{"ok", false}, {"error", tr("请先打开工程")}};
    const auto& seq = viewSequence();
    if (expectedRevision >= 0 && seq.revision != expectedRevision)
        return {{"ok", false}, {"error", tr("工程已更新，请重试")}};
    const auto rawText = text.toStdString();
    if (rawText.size() > manduo::kMaxNoteTextBytes)
        return {{"ok", false}, {"error", tr("修改意见超出长度限制")}};
    const auto noteId = id.toStdString();
    const auto it = std::find_if(seq.notes.begin(), seq.notes.end(), [&](const manduo::TimelineNote& n){ return n.id == noteId; });
    if (it == seq.notes.end())
        return {{"ok", false}, {"error", tr("便签不存在或已被删除")}};
    if (it->text == rawText)
        return {{"ok", true}, {"id", id}, {"error", QString{}}};
    const bool ok = commitOps({manduo::SetNoteText{noteId, rawText}}, rawText.empty() ? tr("已清空便签意见") : tr("已更新便签意见"), &seq);
    if (!ok) return {{"ok", false}, {"error", status_}};
    return {{"ok", true}, {"id", id}, {"error", QString{}}};
}

QVariantMap Backend::updateTimelineNote(const QString& id, int begin, int end, const QString& text, int expectedRevision) {
    if (!session_ || session_->store().sequenceIds().empty())
        return {{"ok", false}, {"error", tr("请先打开工程")}};
    const auto& seq = viewSequence();
    if (expectedRevision >= 0 && seq.revision != expectedRevision)
        return {{"ok", false}, {"error", tr("工程已更新，请重试")}};
    if (!manduo::validNoteRange(begin, end))
        return {{"ok", false}, {"error", tr("范围无效：开始需 ≥ 0 且至少保留 1 帧")}};
    const auto rawText = text.toStdString();
    if (rawText.size() > manduo::kMaxNoteTextBytes)
        return {{"ok", false}, {"error", tr("修改意见超出长度限制")}};
    const auto noteId = id.toStdString();
    const auto it = std::find_if(seq.notes.begin(), seq.notes.end(), [&](const manduo::TimelineNote& n){ return n.id == noteId; });
    if (it == seq.notes.end())
        return {{"ok", false}, {"error", tr("便签不存在或已被删除")}};
    std::vector<manduo::Command> ops;
    if (it->begin != begin || it->end != end) ops.emplace_back(manduo::SetNoteRange{noteId, begin, end});
    if (it->text != rawText) ops.emplace_back(manduo::SetNoteText{noteId, rawText});
    if (ops.empty()) return {{"ok", true}, {"id", id}, {"error", QString{}}};
    const bool ok = commitOps(std::move(ops), tr("已更新便签"), &seq);
    if (!ok) return {{"ok", false}, {"error", status_}};
    return {{"ok", true}, {"id", id}, {"error", QString{}}};
}

QVariantMap Backend::deleteTimelineNote(const QString& id, int expectedRevision) {
    if (!session_ || session_->store().sequenceIds().empty())
        return {{"ok", false}, {"error", tr("请先打开工程")}};
    const auto& seq = viewSequence();
    if (expectedRevision >= 0 && seq.revision != expectedRevision)
        return {{"ok", false}, {"error", tr("工程已更新，请重试")}};
    const auto noteId = id.toStdString();
    const auto it = std::find_if(seq.notes.begin(), seq.notes.end(), [&](const manduo::TimelineNote& n){ return n.id == noteId; });
    if (it == seq.notes.end())
        return {{"ok", false}, {"error", tr("便签不存在或已被删除")}};
    const bool ok = commitOps({manduo::DeleteNote{noteId}}, tr("已删除便签"), &seq);
    if (!ok) return {{"ok", false}, {"error", status_}};
    return {{"ok", true}, {"id", id}, {"error", QString{}}};
}

QVariantMap Backend::timelineColors() const {
    QVariantMap colors;
    if (!session_ || session_->store().sequenceIds().empty()) return colors;
    const auto& seq=viewSequence();
    for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks})
        for (const auto& track:*tracks) for (const auto& c:track.clips)
            if (!c.labelColor.empty())
                colors.insert(QString::fromStdString(c.clipId),QString::fromStdString(c.labelColor));
    return colors;
}

bool Backend::quickMarker() {
    if (!session_ || session_->store().sequenceIds().empty()) return false;
    const int frame=playhead_;
    const auto& seq=viewSequence();
    for (const auto& marker:seq.markers)
        if (marker.frame==frame) return true;
    return commitOps({manduo::SetMarker{frame,tr("标记 %1").arg(frame).toStdString(),{},"timeline",{}}},
                     tr("已添加标记"),&seq);
}

bool Backend::setMarker(int frame,const QString& name,const QString& binding,const QString& clipId) {
    if (!session_ || session_->store().sequenceIds().empty()) return false;
    return commitOps({manduo::SetMarker{frame,name.trimmed().toStdString(),{},binding.toStdString(),clipId.toStdString()}},
                     name.trimmed().isEmpty()?tr("已移除标记"):tr("已设置标记"),&viewSequence());
}

bool Backend::setSelectionColor(const QString& labelColor) {
    if (!session_ || session_->store().sequenceIds().empty()) return false;
    const auto color=labelColor.toStdString();
    if (!manduo::isClipLabelColor(color)) return false;
    const auto& seq=viewSequence();
    auto selected=selectedClips_;
    if (selected.isEmpty() && !selectedClipId_.isEmpty()) selected.append(selectedClipId_);
    if (selected.isEmpty()) return false;
    std::vector<manduo::Command> ops;
    for (const auto& key:selected) {
        const auto it=stripClips_.find(key.toStdString());
        if (it==stripClips_.end()) return false;
        const auto& clip=*it->second;
        if (manduo::findTrack(seq,clip.trackId)->locked) {
            status_=tr("选区含锁定轨道，请解锁后再标色");
            emit timelineMetadataChanged();
            return false;
        }
        if (clip.labelColor!=color) ops.emplace_back(manduo::SetClipColor{clip.clipId,color});
    }
    if (ops.empty()) return true;
    return commitOps(std::move(ops),color.empty()?tr("已恢复片段默认颜色"):tr("已设置片段颜色"),&seq);
}

void Backend::setPlayhead(int frame) {
    if (!presentingAgent_) agentMonitor_.pauseFollow(true);
    if (playing_) pause();
    playhead_ = std::max(0, frame);
    emit playheadChanged();
#ifdef MANDUO_HAS_MEDIA
    if (asyncMonitor(true)) { requestPicture(true,false); return; }
#endif
    pullFrames();
}

void Backend::setSourcePlayhead(int frame) {
    if (!presentingAgent_) agentMonitor_.pauseFollow(true);
    if (playing_) pause();
    sourcePlayhead_ = sourceLength_ > 0 ? std::clamp(frame, 0, sourceLength_-1) : std::max(0,frame);
    emit sourcePlayheadChanged();
#ifdef MANDUO_HAS_MEDIA
    if (asyncMonitor(false)) { requestPicture(false,false); return; }
#endif
    pullFrames();
}

void Backend::scrubMonitor(bool program, int frame, bool dragging) {
    if (!presentingAgent_) agentMonitor_.pauseFollow(true);
    if (playing_) pause();
    const int requested = program ? std::max(0,frame) : std::clamp(frame, 0, std::max(0, sourceLength_-1));
    auto& position = program ? playhead_ : sourcePlayhead_;
    bool finishedDrag = false;
#ifdef MANDUO_HAS_MEDIA
    auto& wasDragging=program ? programDragging_ : sourceDragging_;
    auto& lastDirection=program ? programScrubDirection_ : sourceDirection_;
    finishedDrag=wasDragging && !dragging;
    const int direction=(requested>position)-(requested<position);
    // Pressing the handle sets wasDragging before the first motion.
    const bool beginReverse=!wasDragging || !lastDirection;
    const bool reversed=direction && lastDirection && direction!=lastDirection;
    const bool crossedGap=program && scrubGraph_ &&
        scrubGraph_->pictureRangeAt(requested)!=scrubGraph_->pictureRangeAt(position);
    if (scrubGraph_ && dragging && (!wasDragging || reversed || crossedGap))
        ++scrubGraph_->generation[program];
    if (direction || !dragging) lastDirection=dragging?direction:0;
    wasDragging=dragging;
#else
    Q_UNUSED(dragging);
#endif
    if (!program && selectedMediaKind()=="audio") {
        position = requested;
        emit sourcePlayheadChanged();
        return;
    }
    if (position == requested) {
        if (!finishedDrag) return;
    } else {
        position = requested;
        if (program) emit playheadChanged();
        else emit sourcePlayheadChanged();
    }
#ifdef MANDUO_HAS_MEDIA
    if (scrubGraph_ && reversed) scrubGraph_->preparingSeek=-1;
    requestPicture(program,dragging);
    // The final drag position is known. Do not wait for another UI turn
    // before submitting its exact picture behind the cached thumbnail.
    if (finishedDrag && !program && pendingSourceScrub_ && !playing_) renderPendingScrub();
    // A cached draft leaves the serial interactive reader free. On a
    // backwards turn prepare the start of a long GOP while the user drags.
    if (!program && (beginReverse || reversed) && direction<0 && dragging && proxyFile_.isEmpty() && asyncMonitor(false) &&
        !scrubInFlight_ && !pendingSourceScrub_ && !pendingProgramScrub_ &&
        monitorIndex_[false]==requested) {
        scrubInFlight_=true;
        scrubGraph_->preparingSeek=requested;
        auto* worker=new QFutureWatcher<void>(this);
        connect(worker,&QFutureWatcher<void>::finished,this,[this,worker] {
            worker->deleteLater();
            scrubInFlight_=false;
            renderPendingScrub();
        });
        worker->setFuture(QtConcurrent::run([graph=scrubGraph_,file=sourceMedia_,rate=sourceRate_,requested,
                                            history=scrubGraph_->buffer[false].history()] {
            graph->reader.prepareReverseSeek(file,rate,requested,[&]{return graph->preparingSeek.load()!=requested;},
                                             history);
            graph->preparingSeek=-1;
        }));
    }
#endif
}

#ifdef MANDUO_HAS_MEDIA
bool Backend::asyncMonitor(bool program) const {
    if (!scrubGraph_) return false;
    const auto& seq=scrubGraph_->sequence;
    return program ? (std::max(seq.width,seq.height)>=3840 || !previewPath_.isEmpty()) :
        !sourceMedia_.empty() && (largeCfr_ || !proxyFile_.isEmpty());
}

void Backend::selectMonitorBuffer(bool program) {
    auto& buffer=scrubGraph_->buffer[program];
    if (program) {
        const auto& path=playing_ ? playingPreview_ : previewPath_;
        buffer.select(manduo::pathFromUtf8(path.toStdString()),scrubGraph_->sequence.frameRate,previewLimit_);
    } else {
        buffer.select(proxyFile_.isEmpty() ? sourceMedia_ :
            manduo::pathFromUtf8(proxyFile_.toStdString()),sourceRate_);
    }
}

void Backend::prepareSourceWindow() {
    if (!session_ || !scrubGraph_ || sourceMedia_.empty() || !proxyFile_.isEmpty() ||
        !workspaceWindow_ || !workspaceWindow_->isExposed() || preparingTrailer_) return;
    const auto rate=scrubGraph_->sequence.frameRate;
    const auto rec=session_->store().getAsset(selectedAssetId_.toStdString());
    if (!rec || rate.toDouble()<48 || std::max(rec->width.value_or(0),rec->height.value_or(0))<3840)
        return;
    // Speculate only for the selected file. MonitorReader verifies the CFR
    // and buffer.select discards the window if the real probe disagrees.
    auto& buffer=scrubGraph_->buffer[false];
    buffer.select(sourceMedia_,rate);
    buffer.prime(sourcePlayhead_,rec->frames(rate),true,
        [file=sourceMedia_,rate,history=buffer.history()](auto& reader,int n,int limit,const auto& obsolete) {
            return reader.source(file,rate,n,limit,obsolete,{},history);
        });
}

void Backend::primeMonitor(bool program,int frame,bool forward) {
    auto& buffer=scrubGraph_->buffer[program];
    const auto cache=program ? (forward ? playingPreview_ : previewPath_) : proxyFile_;
    if (!cache.isEmpty()) {
        const int count=program ? programLength_ : sourceLength_;
        buffer.prime(frame,count,forward,[cache,count](auto&,int n,int,const auto& obsolete) {
            return obsolete() ? QImage{} : proxyFrame(cache,n,count);
        });
    } else if (program) {
        buffer.prime(frame,programLength_,forward,
            [weak=std::weak_ptr(scrubGraph_)](auto& reader,int n,int limit,const auto& obsolete) {
                auto graph=weak.lock();
                return graph ? reader.program(graph->sequence,graph->paths,n,limit,obsolete) : QImage{};
            });
    } else {
        buffer.prime(frame,sourceLength_,forward,
            [file=sourceMedia_,rate=sourceRate_,history=buffer.history()](auto& reader,int n,int limit,const auto& obsolete) {
                return reader.source(file,rate,n,limit,obsolete,{},history);
            });
    }
}

void Backend::requestPicture(bool program,bool draft) {
    if (!scrubGraph_) return;
    if (!playing_ && program==(activeMonitor_=="program")) {
        if (!draft) queueMonitorAudio();
        else if (sourceDragging_ || programDragging_) discardAudioPreparation();
    }
    // Release over the same thumbnail can consume the worker's exact
    // frame. A different target must not wait for the obsolete GOP.
    if (playing_ || program || scrubGraph_->preparingSeek.load()!=sourcePlayhead_)
        scrubGraph_->preparingSeek=-1;
    if (!draft || !draftPicture_[program]) ++scrubGraph_->generation[program];
    draftPicture_[program]=draft;
    ++(program ? programScrubSerial_ : sourceScrubSerial_);
    if (program && !scrubGraph_->pictureRangeAt(playhead_)) {
        pendingProgramScrub_ = false;
        if (!programBlank_) {
            publishMonitorFrame(true, blankProgramFrame());
            programBlank_ = framesReady_ = !programFrame_.isNull();
            emit framesChanged();
        }
        return;
    }
    auto& pending=program ? pendingProgramScrub_ : pendingSourceScrub_;
    if (asyncMonitor(program)) {
        const int frame=program ? playhead_ : sourcePlayhead_;
        auto& buffer=scrubGraph_->buffer[program];
        selectMonitorBuffer(program);
        const bool forward=playing_ && shuttleRate_==1 && program==(activeMonitor_=="program");
        if (forward) primeMonitor(program,frame,true);
        else if (!draft) buffer.suspend(frame);
        auto image=buffer.lookup(frame,!playing_);
        const bool keepStill=!program && !playing_ && !draft && monitorIndex_[false]==frame &&
            std::max(sourceFrame_.width(),sourceFrame_.height())>960;
        if (!image.isNull() && !keepStill) {
            // An older in-flight draft must not paint over this cache hit.
            ++scrubGraph_->generation[program];
            pending=false;
            publishMonitorFrame(program,std::move(image),frame);
            if (program) { programBlank_=false; framesReady_=true; }
            emit framesChanged();
            if (draft) return;
        }
    }
    pending=true;
    if (!draft && !playing_ && asyncMonitor(program)) {
        QTimer::singleShot(0,this,&Backend::renderPendingScrub);
    } else renderPendingScrub();
}

void Backend::renderPendingScrub() {
    if (scrubInFlight_ || !scrubGraph_ || (!pendingProgramScrub_ && !pendingSourceScrub_)) return;
    const bool program = pendingProgramScrub_ && (!pendingSourceScrub_ || activeMonitor_ == "program");
    // Keep the other monitor's cached preview during playback. Its exact
    // still is pending and will be serviced on pause.
    if (playing_ && program!=(activeMonitor_=="program") && asyncMonitor(program) &&
        !draftPicture_[program] && monitorIndex_[program]==(program?playhead_:sourcePlayhead_)) return;
    if (playing_ && audioPreparation_ && !draftPicture_[program] &&
        program==(activeMonitor_=="program")) return;
    (program ? pendingProgramScrub_ : pendingSourceScrub_) = false;
    const int frame = program ? playhead_ : sourcePlayhead_;
    const auto context = scrubContext_;
    const auto serial = program ? programScrubSerial_ : sourceScrubSerial_;
    const auto epoch = scrubGraph_->generation[program].load();
    const bool draft=draftPicture_[program];
    const bool native=playing_ && shuttleRate_==1 && asyncMonitor(program);
    const int previewLimit = draft && !native && (program || largeCfr_) ? 960 :
                             (program ? previewLimit_ : 0);
    const auto cache=program ? (draft ? (playing_?playingPreview_:previewPath_) : QString{}) : proxyFile_;
    const int count=program?programLength_:sourceLength_;
    scrubInFlight_ = true;
    auto* worker = new QFutureWatcher<QImage>(this);
    connect(worker, &QFutureWatcher<QImage>::finished, this, [this, worker, context, serial, epoch, program, draft, frame, cache] {
        const auto image = worker->result();
        worker->deleteLater();
        scrubInFlight_ = false;
        const bool latest = serial == (program ? programScrubSerial_ : sourceScrubSerial_);
        // In order within a drag, show completed frames while decoding catches up.
        // A reversal, a gap, or release requires a frame from the new request.
        const bool valid=context==scrubContext_ && scrubGraph_ &&
            epoch==scrubGraph_->generation[program];
        if (valid && latest && image.isNull() && !cache.isEmpty() &&
            cache==(program?previewPath_:proxyFile_)) {
            if (playing_) pause();
            if (program) {
                resetPreviewCache();
                requestPicture(true,false);
            } else proxyAction("original");
            refresh(tr("缓存帧损坏，已停用缓存，请重新生成"));
            return;
        }
        if (valid && (latest || (draft && !image.isNull()))) {
            if (!draft && !playing_ && !image.isNull() && asyncMonitor(program)) {
                // Start only after exact presentation. Racing a second reader
                // through the same GOP makes a long seek dramatically slower.
                QTimer::singleShot(32,this,[this,program,serial,context,frame] {
                    if (!playing_ && context==scrubContext_ && asyncMonitor(program) &&
                        serial==(program ? programScrubSerial_ : sourceScrubSerial_))
                        primeMonitor(program,frame,false);
                });
            }
            // Re-selecting the same asset may return the same cached still.
            // Suppress only an identical source texture, never a new seek.
            if (!program && !draft && !image.isNull() && monitorIndex_[false]==frame &&
                sourceFrame_.cacheKey()==image.cacheKey()) {
                renderPendingScrub();
                return;
            }
            publishMonitorFrame(program, image, frame);
            if (program) {
                programBlank_ = false;
                framesReady_ = !image.isNull();
            }
            emit framesChanged();
        }
        renderPendingScrub();
    });
    worker->setFuture(QtConcurrent::run([graph = scrubGraph_, source = sourceMedia_, program, frame, previewLimit, rate=sourceRate_,cache,count,randomAccess=largeCfr_,epoch,history=scrubGraph_->buffer[false].history()]() -> QImage {
        try {
            if (!cache.isEmpty()) return proxyFrame(cache,frame,count);
            const auto obsolete=[&]{return graph->generation[program].load()!=epoch;};
            if (obsolete()) return {};
            QImage image;
            if (program && manduo::media::MonitorReader::supportsSize(graph->sequence.width,graph->sequence.height))
                image=graph->reader.program(graph->sequence,graph->paths,frame,previewLimit,obsolete);
            else if (!program && randomAccess)
                image=graph->reader.source(source,rate,frame,previewLimit,obsolete,{},history);
            if (!previewLimit && image.format()==QImage::Format_RGB888 &&
                std::max(image.width(),image.height())>=3840 && !obsolete())
                return image.convertToFormat(QImage::Format_RGB32);
            if (!image.isNull() || obsolete()) return image;
            if (!graph->engine) graph->engine = std::make_unique<manduo::media::Engine>();
            if (program) graph->preparePicture(frame);
            int width = 0, height = 0;
            std::vector<uint8_t> pixels;
            const bool decoded = program
                ? graph->programReady && graph->engine->getFrameRgb(frame, width, height, pixels, previewLimit)
                : !source.empty() && graph->engine->getMediaFrameRgb(source, frame, width, height, pixels, previewLimit, previewLimit, rate,randomAccess);
            return decoded ? rgbToImage(width, height, pixels) : QImage{};
        } catch (const std::exception&) {
            return {};
        }
    }));
}
#endif

void Backend::activateMonitor(const QString& which) {
    const QString w = (which == "source") ? QStringLiteral("source") : QStringLiteral("program");
    if (w == activeMonitor_) return;
    if (playing_) pause();
    activeMonitor_ = w;
    emit activeMonitorChanged();
}

void Backend::selectClip(const QString& clipId) {
    selectedClipId_=clipId;
    selectedClips_.clear();
    if (!clipId.isEmpty()) {
        selectedClips_<<clipId;
        referenceClipId_ = clipId;
        editTargetKind_ = QStringLiteral("clip");
        selectedCaptionIds_.clear();
        activeCaptionId_.clear();
        lastSelectionSource_ = QStringLiteral("clip");
        emit editTargetChanged();
        emit referenceClipChanged();
        emit captionSelectionChanged();
    } else if (editTargetKind_ == QLatin1String("clip")) {
        editTargetKind_.clear();
        emit editTargetChanged();
    }
    emit selectionChanged();
}

void Backend::chooseClip(const QString& id,bool toggle,bool extend) {
    if (!presentingAgent_) agentMonitor_.pauseFollow(true);
    if (!session_ || id.isEmpty()) return;
    auto& store=session_->store();
    const auto seq=store.loadSequence(store.resolveSequence());
    auto* hit=manduo::findClip(seq,id.toStdString());
    if (!hit) return;
    const auto* anchor=selectedClips_.empty()?nullptr:manduo::findClip(seq,selectedClips_.first().toStdString());
    if (extend && anchor) {
        selectRange({QString::fromStdString(hit->trackId),QString::fromStdString(anchor->trackId)},
                    int(std::min(anchor->timeline.begin,hit->timeline.begin)),
                    int(std::max(anchor->timeline.end,hit->timeline.end)),true);
        selectedClipId_=id;
    } else {
        bool remove=toggle && selectedClips_.contains(id);
        if (!toggle) selectedClips_.clear();
        for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks}) for (const auto& t:*tracks)
            for (const auto& c:t.clips) {
                if (c.clipId!=hit->clipId && (!hit->groupId || c.groupId!=hit->groupId)) continue;
                const auto key=QString::fromStdString(c.clipId);
                selectedClips_.removeAll(key);
                if (!remove) selectedClips_<<key;
            }
        selectedClipId_=remove?selectedClips_.value(0):id;
    }
    selectedCaptionIds_.clear();
    activeCaptionId_.clear();
    if (!selectedClipId_.isEmpty()) {
        referenceClipId_ = selectedClipId_;
        editTargetKind_ = QStringLiteral("clip");
    } else if (editTargetKind_ == QLatin1String("clip")) {
        editTargetKind_.clear();
    }
    emit selectionChanged();
    emit captionSelectionChanged();
    emit referenceClipChanged();
    emit editTargetChanged();
}

void Backend::selectRange(const QStringList& tracks,int begin,int end,bool additive,bool unlockedOnly) {
    if (!session_) return;
    const auto& seq=viewSequence();
    if (!additive) selectedClips_.clear();
    const QSet<QString> previous(selectedClips_.cbegin(),selectedClips_.cend());
    for (const auto* rows:{&seq.videoTracks,&seq.audioTracks}) for (const auto& t:*rows) {
        if (begin>=end || (unlockedOnly && t.locked)) continue;
        if (!tracks.empty() && !tracks.contains(QString::fromStdString(t.trackId))) continue;
        for (const auto& c:t.clips) if (c.timeline.end>begin && c.timeline.begin<end) {
            const auto key=QString::fromStdString(c.clipId);
            if (!previous.contains(key)) selectedClips_<<key;
        }
    }
    selectedClipId_=selectedClips_.value(0);
    selectedCaptionIds_.clear();
    activeCaptionId_.clear();
    if (!selectedClipId_.isEmpty()) {
        referenceClipId_ = selectedClipId_;
        editTargetKind_ = QStringLiteral("clip");
    } else if (editTargetKind_ == QLatin1String("clip")) {
        editTargetKind_.clear();
    }
    emit selectionChanged();
    emit captionSelectionChanged();
    emit referenceClipChanged();
    emit editTargetChanged();
}

bool Backend::pasteToTrack(const QString& id,bool push) {
    return selectionEdit(push?"pastePush":"paste",0,id);
}

bool Backend::selectionEdit(const QString& action,int begin,const QString& track,const QString& grabbed) {
    if (!session_) return false;
    if (action=="selectAll") {selectRange({},0,INT_MAX,false);return true;}
    if (action=="selectForward" || action=="selectBackward") {
        const bool forward=action=="selectForward";
        selectRange({},forward?playhead_:0,forward?INT_MAX:playhead_,false,true);
        return true;
    }
    auto& store=session_->store();
    const auto seq=store.loadSequence(store.resolveSequence());
    const bool paste=action=="paste" || action=="pastePush", move=action=="move";
    const bool dragCopy=action=="duplicate" && !grabbed.isEmpty();
    std::vector<manduo::Clip> clips;
    std::unordered_set<std::string> chosen,groups,links;
    if (paste) clips=clipboard_;
    else {
        if (dragCopy) chosen.insert(grabbed.toStdString());
        else for (const auto& key:selectedClips_)
            if (const auto* c=manduo::findClip(seq,key.toStdString())) chosen.insert(c->clipId);
        bool changed=true;
        while (changed) {
            changed=false;
            for (const auto* rows:{&seq.videoTracks,&seq.audioTracks}) for (const auto& t:*rows)
                for (const auto& c:t.clips) {
                    if (!chosen.contains(c.clipId) && !(c.groupId && groups.contains(*c.groupId))
                        && !(c.linkGroupId && links.contains(*c.linkGroupId))) continue;
                    changed|=chosen.insert(c.clipId).second;
                    if (c.groupId) changed|=groups.insert(*c.groupId).second;
                    if (c.linkGroupId) changed|=links.insert(*c.linkGroupId).second;
                }
        }
        for (const auto* rows:{&seq.videoTracks,&seq.audioTracks}) for (const auto& t:*rows)
            for (const auto& c:t.clips) if (chosen.contains(c.clipId)) clips.push_back(c);
    }
    if (clips.empty()) {refresh(paste?QStringLiteral("请先复制片段"):QStringLiteral("请先选择片段"));return false;}
    std::vector<manduo::Cue> cues;
    std::vector<manduo::Marker> marks;
    if (paste) {cues=clipboardCues_;marks=clipboardMarks_;}
    else if (action=="copy" || action=="cut" || action=="duplicate") {
        for (const auto& c:seq.captions)
            if (c.binding=="clip" && chosen.contains(c.clipId)) cues.push_back(c);
        for (const auto& m:seq.markers)
            if (m.binding=="clip" && chosen.contains(m.clipId)) marks.push_back(m);
    }
    auto remember=[&] {clipsCopiedLast_=true;clipboard_=clips;clipboardCues_=cues;clipboardMarks_=marks;};
    if (action=="copy") {remember();refresh(QStringLiteral("已复制 %1 个片段").arg(clips.size()));return true;}
    std::vector<manduo::Command> ops;
    QStringList next;
    if (action=="rippleDelete") {
        auto plan=manduo::planRippleDelete(seq,clips,newClipId("extract"));
        if (!plan.error.empty()) {refresh(QString::fromStdString(plan.error));return false;}
        ops=std::move(plan.ops);
    }
    if (action=="cut" || action=="delete" || move)
        for (const auto& c:clips) ops.emplace_back(manduo::DeleteClip{c.clipId});
    if (action=="group" || action=="ungroup" || action=="relink") {
        if (action=="group" && clips.size()<2) return false;
        if (action=="relink" && (clips.size()!=2 || clips.front().assetVersionId!=clips.back().assetVersionId
            || clips.front().timeline!=clips.back().timeline || clips.front().sourceStart!=clips.back().sourceStart
            || clips.front().sourceEnd!=clips.back().sourceEnd
            || findTrack(seq,clips.front().trackId)->kind==findTrack(seq,clips.back().trackId)->kind)) {
            refresh(QStringLiteral("请选择来自同一版本、源区间和位置一致的画面和声音"));
            return false;
        }
        for (auto c:clips) {
            if (action=="group") c.groupId=newClipId("group");
            if (action=="ungroup") c.groupId.reset();
            if (action=="relink") {c.linkGroupId=newClipId("link");c.pictureOnly=false;}
            ops.emplace_back(manduo::SetClipMembership{c.clipId,c.groupId,c.linkGroupId,c.pictureOnly,c.enabled});
            if (!c.labelColor.empty()) ops.emplace_back(manduo::SetClipColor{c.clipId,c.labelColor});
            next<<QString::fromStdString(c.clipId);
        }
    }
    if (paste || move || action=="duplicate") {
        int64_t first=INT64_MAX,last=0;
        for (const auto& c:clips) {first=std::min(first,c.timeline.begin);last=std::max(last,c.timeline.end);}
        const auto* anchor=manduo::findClip(seq,(dragCopy ? grabbed : selectedClipId_).toStdString());
        if ((move || dragCopy) && !anchor) return false;
        if (dragCopy && (!gestureCheck_ || track.isEmpty())) return false;
        const auto shift=(move || dragCopy) ? begin-anchor->timeline.begin : (paste ? playhead_:last)-first;
        if (first+shift<0 || last+shift>INT_MAX) {refresh(QStringLiteral("移动超出时间线范围"));return false;}
        if (paste && !track.isEmpty()) {
            const auto* dest=findTrack(seq,track.toStdString());
            const manduo::Track* origin=nullptr;
            for (const auto& c:clips) {
                const auto* from=findTrack(seq,c.trackId);
                if (dest && from && from->kind==dest->kind && (!origin || from->index<origin->index)) origin=from;
            }
            if (!origin) {refresh(tr("目标轨与剪贴板内容不匹配"));return false;}
            std::set<manduo::Id> lanes;
            for (auto& c:clips) {
                auto* from=findTrack(seq,c.trackId);
                if (!from) {refresh(tr("原轨已移除，请重新复制"));return false;}
                const auto& tracks=from->kind==manduo::TrackKind::Video?seq.videoTracks:seq.audioTracks;
                const int index=from->index+dest->index-origin->index;
                const auto it=std::find_if(tracks.begin(),tracks.end(),[&](const auto& t){return t.index==index;});
                if (it==tracks.end() || it->locked) {refresh(tr("请添加或解锁对应的音画目标轨"));return false;}
                c.trackId=it->trackId;
                lanes.insert(c.trackId);
            }
            if (action=="pastePush") ops.emplace_back(manduo::SpliceRange{{first+shift,last+shift},
                std::vector<manduo::Id>(lanes.begin(),lanes.end()),newClipId("paste"),true});
        }
        const auto prefix=QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        std::unordered_map<std::string,std::string> groupKeys,linkKeys,clipKeys,transitionKeys;
        int serial=0;
        auto fresh=[&]{return prefix+"-"+std::to_string(++serial);};
        if (!move) for (const auto& c:clips) clipKeys.emplace(c.clipId,fresh());
        // SetCaptions carries a full list. For a push, preserve the split and
        // shifted owners produced by the very same pending splice.
        std::optional<manduo::Sequence> pushed;
        if (action=="pastePush" && (!cues.empty() || !marks.empty())) {
            auto result=manduo::applyBatch(seq,ops);
            if (!result.ok) {refresh(QString::fromStdString(result.error.message));return false;}
            pushed=std::move(result.sequence);
        }
        for (auto c:clips) {
            if ((move || dragCopy) && !track.isEmpty()) {
                const auto* source=findTrack(seq,c.trackId);
                const auto* dest=c.trackId==anchor->trackId ? findTrack(seq,track.toStdString()) : source;
                if (!source || !dest || dest->kind!=source->kind) return false;
                if (dragCopy && (source->locked || dest->locked)) return false;
                c.trackId=dest->trackId;
            }
            if (!move) {
                c.clipId=clipKeys.at(c.clipId);
                auto& fx=c.transform.transition;
                if (!fx.id.empty()) {
                    if (auto it=clipKeys.find(fx.incoming);it!=clipKeys.end()) {
                        fx.incoming=it->second;
                        fx.id=transitionKeys.try_emplace(fx.id,c.clipId+"-fx").first->second;
                    } else fx={};
                }
                if (c.groupId) c.groupId=groupKeys.try_emplace(*c.groupId,c.clipId+"-g").first->second;
                if (c.linkGroupId) c.linkGroupId=linkKeys.try_emplace(*c.linkGroupId,c.clipId+"-l").first->second;
            }
            c.timeline.begin+=shift;
            c.timeline.end+=shift;
            ops.emplace_back(manduo::InsertClip{c.trackId,c.clipId,c.assetVersionId,c.timeline,c.sourceStart,c.sourceEnd,c.linkGroupId,c.pictureOnly,false,c.speed});
            if (c.transform!=manduo::Transform{}) ops.emplace_back(manduo::SetTransform{c.clipId,c.transform});
            if (c.audio!=manduo::AudioParams{}) ops.emplace_back(manduo::SetAudioParams{c.clipId,c.audio});
            ops.emplace_back(manduo::SetClipMembership{c.clipId,c.groupId,c.linkGroupId,c.pictureOnly,c.enabled});
            if (!c.labelColor.empty()) ops.emplace_back(manduo::SetClipColor{c.clipId,c.labelColor});
            next<<QString::fromStdString(c.clipId);
        }
        const auto& dest=pushed ? *pushed : seq;
        if (!cues.empty()) {
            auto merged=dest.captions;
            for (auto c:cues) {
                c.id=fresh();
                c.clipId=clipKeys.at(c.clipId);
                c.begin+=shift;
                c.end+=shift;
                merged.push_back(std::move(c));
            }
            ops.emplace_back(manduo::SetCaptions{std::move(merged)});
        }
        for (const auto& m:marks) {
            const auto frame=m.frame+shift;
            if (std::any_of(dest.markers.begin(),dest.markers.end(),[&](const auto& old){return old.frame==frame;})) {
                refresh(tr("目标位置已有标记，请调整粘贴位置"));
                return false;
            }
            ops.emplace_back(manduo::SetMarker{frame,m.name,fresh(),"clip",clipKeys.at(m.clipId)});
        }
    }
    if (ops.empty()) return false;
    if (!gestureCheck_ || !gestureCheck_->preview) pause();
    if (!commitOps(std::move(ops),dragCopy ? tr("复制片段") : action,&seq)) return false;
    if (gestureCheck_ && gestureCheck_->preview) return true;
    if (action=="cut") remember();
    selectedClips_=next;
    if (!next.contains(selectedClipId_)) selectedClipId_=next.value(0);
    emit selectionChanged();
    return true;
}

void Backend::setPreviewLimit(int limit) {
    if (limit==previewLimit_ || (limit!=0 && limit!=2560 && limit!=1920 && limit!=1280)) return;
    previewLimit_=limit;
    emit previewLimitChanged();
#ifdef MANDUO_HAS_MEDIA
    if (!scrubGraph_) return;
    ++scrubGraph_->generation[true];
    selectMonitorBuffer(true);
    if (!scrubGraph_->pictureRangeAt(playhead_)) programBlank_=false;
    requestPicture(true,playing_ && activeMonitor_=="program");
#endif
}

void Backend::resetPreviewCache() {
#ifdef MANDUO_HAS_MEDIA
    if (!previewTask_ && previewPath_.isEmpty()) return;
    if (previewTask_) previewTask_->cancelled=true;
    previewTask_.reset();
    previewPath_.clear();
    playingPreview_.clear();
    previewSources_.clear();
    previewRevision_=-1;
    if (scrubGraph_) {
        ++scrubGraph_->generation[true];
        scrubGraph_->buffer[true].select({},scrubGraph_->sequence.frameRate,previewLimit_);
    }
    emit previewCacheChanged();
#endif
}

QString Backend::previewCacheState() const {
#ifdef MANDUO_HAS_MEDIA
    if (previewTask_) return QString::number(previewTask_->progress.load())+"%";
    if (!previewPath_.isEmpty()) {
        if (playing_ && activeMonitor_=="program" && playingPreview_!=previewPath_) return "ready";
        return "active";
    }
#endif
    return {};
}

bool Backend::previewValid() const {
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || previewRevision_!=revision() || previewPath_.isEmpty() ||
        PreviewCache::path(projectPath())!=previewPath_) return false;
    const QFileInfo cached(previewPath_);
    if (!cached.isFile() || cached.size()!=previewBytes_ ||
        cached.lastModified().toMSecsSinceEpoch()!=previewModified_) return false;
    for (auto it=previewSources_.cbegin();it!=previewSources_.cend();++it) {
        const QFileInfo info(it.key());
        if (!info.isFile() || info.size()!=it->first ||
            info.lastModified().toMSecsSinceEpoch()!=it->second) return false;
    }
    return true;
#else
    return false;
#endif
}

void Backend::previewCacheAction(const QString& action) {
#ifdef MANDUO_HAS_MEDIA
    if (!session_) return;
    if (action=="cancel" || action=="off" || action=="clear") {
        if (!previewPath_.isEmpty() && playing_ && activeMonitor_=="program") pause();
        resetPreviewCache();
        if (action=="clear") {
            const auto path=PreviewCache::path(projectPath());
            if (path.isEmpty() || (QFileInfo::exists(path) && !QFile::remove(path)))
                refresh(tr("无法清理时间线缓存，请检查文件权限"));
            else refresh(tr("已清理时间线缓存"));
        }
        return;
    }
    if ((action!="use" && action!="build") || previewTask_ || !scrubGraph_ ||
        programLength_<1 || !previewPath_.isEmpty()) return;
    auto task=std::make_shared<PreviewCache>();
    task->root=projectPath();
    task->sequence=scrubGraph_->sequence;
    task->originals=scrubGraph_->originals;
    task->count=programLength_;
    auto frozen=manduo::toJson(task->sequence);
    nlohmann::json hashes=nlohmann::json::object();
    QMap<QString,QPair<qint64,qint64>> stamps;
    for (const auto& [id,input]:task->originals) {
        const auto rec=session_->store().getAsset(id);
        if (!rec || !rec->sha256 || rec->sha256->empty()) {
            refresh(tr("请先重新关联原片")); return;
        }
        const auto file=QString::fromStdString(manduo::pathToUtf8(input.path));
        const QFileInfo info(file);
        stamps[file]={info.size(),info.lastModified().toMSecsSinceEpoch()};
        hashes[id]=*rec->sha256;
        task->sources[file]=QByteArray::fromStdString(*rec->sha256);
    }
    task->identity=QCryptographicHash::hash(QByteArray::fromStdString(
        nlohmann::json::array({"timeline-960-v1",frozen,hashes,programLength_}).dump()),QCryptographicHash::Sha256);
    previewTask_=task;
    emit previewCacheChanged();
    auto* done=new QFutureWatcher<QString>(this);
    auto* progress=new QTimer(done);
    progress->setInterval(250);
    connect(progress,&QTimer::timeout,this,[this,task]{
        if (previewTask_==task) emit previewCacheChanged();
    });
    connect(done,&QFutureWatcher<QString>::finished,this,[this,done,task,stamps,rev=revision()] {
        done->deleteLater();
        if (previewTask_!=task) return;
        previewTask_.reset();
        const auto error=done->result();
        if (session_ && projectPath()==task->root && rev==revision() && error.isEmpty() && !task->cancelled) {
            previewPath_=PreviewCache::path(task->root);
            previewSources_=stamps;
            previewRevision_=rev;
            const QFileInfo info(previewPath_);
            previewBytes_=info.size();
            previewModified_=info.lastModified().toMSecsSinceEpoch();
            if (!previewValid()) {
                resetPreviewCache();
                refresh(tr("原片已变化，请重新生成缓存"));
            } else if (!playing_) {
                selectMonitorBuffer(true);
                primeMonitor(true,playhead_,false);
            }
        } else if (!error.isEmpty()) refresh(error);
        emit previewCacheChanged();
    });
    progress->start();
    done->setFuture(QtConcurrent::run([task,rebuild=action=="build"]{return task->run(rebuild);}));
#else
    Q_UNUSED(action);
#endif
}

QString Backend::proxyState() const {
    const auto state=proxyQueue_.state(proxyKey_);
    if (state=="building" || state=="queued") return "building";
    if (state=="paused") return "paused";
    return proxyFile_.isEmpty()?"original":lightProxyIds_.contains(selectedAssetId_)?"light":"proxy";
}

void Backend::clearProxySelection() {
    proxyFile_.clear();
    proxyKey_.clear();
    proxyCache_.clear();
    emit proxyChanged();
}

ProxyQueue::Request Backend::proxyRequest(const QString& id) const {
    ProxyQueue::Request request;
    if (!session_ || id.isEmpty()) return request;
    const auto rec=session_->store().getAsset(id.toStdString());
    if (!rec || (rec->kind && rec->kindName()!="video")) return request;
    request.id=id;
    request.label=QString::fromStdString(rec->alias);
    request.file=QString::fromStdString(rec->originalPath.value_or(""));
    request.hash=QString::fromStdString(rec->sha256.value_or(""));
    request.width=rec->width.value_or(0);
    request.height=rec->height.value_or(0);
    request.projectRate={session_->store().frameRateNum(),session_->store().frameRateDen()};
    const auto route=sourceRoute(id.toStdString());
    request.audio=route.audioStreamIndex;
    request.channel=QString::fromStdString(route.channel);
    return request;
}

void Backend::enqueueProxies(const QStringList& ids) { enqueueProxyBatch(ids,false); }
void Backend::enqueueLightProxies(const QStringList& ids) { enqueueProxyBatch(ids,true); }

void Backend::enqueueProxyBatch(const QStringList& ids,bool light) {
#ifdef MANDUO_HAS_MEDIA
    int skipped=0;
    for (const auto& id:ids) {
        auto request=proxyRequest(id);
        if (request.id.isEmpty()) {++skipped;continue;}
        request.light=light;
        if (id==selectedAssetId_) proxyKey_=request.key();
        proxyQueue_.enqueue(request,"auto");
    }
    if (skipped) refresh(tr("已跳过 %1 项非视频素材").arg(skipped));
#endif
}

bool Backend::proxyJobAction(const QString& key,const QString& action) {
#ifdef MANDUO_HAS_MEDIA
    if (action=="clear") {
        for (const auto& row:proxyJobs()) {
            const auto item=row.toMap();
            if (item["key"].toString()!=key) continue;
            const auto id=item["id"].toString();
            auto request=proxyRequest(id);
            request.light=item["light"].toBool();
            if (request.key()==key && lightProxyIds_.contains(id)==request.light &&
                programProxies_.erase(id.toStdString())) {
                lightProxyIds_.remove(id);
                if (id==selectedAssetId_) clearProxySelection();
                rebuildEngine(false,true);
            }
        }
    }
    if (proxyQueue_.action(key,action)) return true;
    refresh(tr("任务或缓存已变更，请检查原片和代理目录"));
#endif
    return false;
}

void Backend::proxyFinished(const ProxyQueue::Request& request,const ProxyQueue::Result& result) {
#ifdef MANDUO_HAS_MEDIA
    const auto version=request.id.toStdString();
    auto expected=proxyRequest(request.id);
    expected.light=request.light;
    if (expected.key()!=request.key()) return;
    const bool current=selectedAssetId_==request.id;
    if (!result.error.isEmpty()) {
        const bool same=lightProxyIds_.contains(request.id)==request.light;
        if (current) {
            if (same) proxyFile_.clear();
            else {
                // A failed request for the other profile must not redirect
                // cleanup or pause controls away from the active file.
                expected.light=!request.light;
                proxyKey_=expected.key();
            }
            refresh(result.error);
        }
        if (same && programProxies_.erase(version)) {
            lightProxyIds_.remove(request.id);
            proxyRefresh_=true;
            if (!playing_ && current) rebuildEngine(false,true);
        }
    } else {
        programProxies_[version]={manduo::pathFromUtf8(result.target.toStdString()),request.hash.toStdString(),
                                  result.rate,result.count};
        if (request.light) lightProxyIds_.insert(request.id);
        else lightProxyIds_.remove(request.id);
        // Keep the current graph stable during playback. Apply a batch on
        // pause or before the next play, without stealing another selection.
        proxyRefresh_=true;
        if (current && !playing_) {
            proxyFile_=proxyCache_=result.target;
            proxyKey_=request.key();
            rebuildEngine(false,true);
        }
    }
    emit proxyChanged();
#endif
}

void Backend::proxyAction(const QString& action) {
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || selectedAssetId_.isEmpty() || proxyKey_.isEmpty()) return;
    if (action=="pause" || action=="resume" || action=="cancel") {
        proxyQueue_.action(proxyKey_,action);
        return;
    }
    if (action=="original" || action=="clear") {
        if (playing_) pause();
        auto request=proxyRequest(selectedAssetId_);
        request.light=lightProxyIds_.contains(selectedAssetId_);
        const auto key=request.key();
        const auto cache=proxyFile_.isEmpty() ? proxyCache_ : proxyFile_;
        proxyFile_.clear();
        lightProxyIds_.remove(selectedAssetId_);
        const bool rebuild=programProxies_.erase(selectedAssetId_.toStdString())>0;
        if (action=="clear") {
            proxyQueue_.action(key,"cancel");
            if (!cache.isEmpty()) for (const QString& path:{cache,cache+".json"})
                if (QFileInfo::exists(path) && !QFile::remove(path))
                    refresh(tr("代理文件使用中，请稍后再清理"));
        }
        if (rebuild) rebuildEngine(false,true);
        else pullFrames();
        emit proxyChanged();
        return;
    }
    if (action=="build" || action=="use" || action=="light") {
        auto request=proxyRequest(selectedAssetId_);
        request.light=action=="light";
        proxyKey_=request.key();
        proxyQueue_.enqueue(request,request.light?"auto":action);
    }
#else
    Q_UNUSED(action);
#endif
}

void Backend::selectAsset(const QString& assetVersionId) {
    if (!presentingAgent_) agentMonitor_.pauseFollow(true);
    if (playing_) pause();
    const bool sameSelection=selectedAssetId_==assetVersionId;
    if (!sameSelection) {
        requestThumb(audioDemand_,false);
        audioDemand_.clear();
        clearProxySelection();
        sourcePlayhead_ = sourceLength_ = markIn_ = markOut_ = 0;
        emit sourcePlayheadChanged();
    }
    selectedAssetId_ = assetVersionId;
    if (!assetVersionId.isEmpty()) lastSelectionSource_ = QStringLiteral("asset");
#ifdef MANDUO_HAS_MEDIA
    if (scrubGraph_) scrubGraph_->preparingSeek=-1;
    const auto previousMedia=sourceMedia_;
    sourceMedia_.clear();
    if (session_) {
        if (auto rec = session_->store().getAsset(assetVersionId.toStdString()); rec && rec->originalPath)
            sourceMedia_ = manduo::pathFromUtf8(*rec->originalPath);
        const bool imageDrop=droppingImage();
        if (!imageDrop) prepareSourceWindow();
        updateSourceLength();
        if (imageDrop && scrubGraph_) {
            publishMonitorFrame(false,{});
            emit framesChanged();
            requestPicture(false,false);
        } else if (asyncMonitor(false)) {
            if (!sameSelection || previousMedia!=sourceMedia_) {
                publishMonitorFrame(false,{});
                emit framesChanged();
            }
            // A bin click immediately starts playback. Give the native
            // worker first ownership of that read instead of decoding the
            // opening GOP twice. A selection alone still requests a still.
            ++scrubGraph_->generation[false];
            const auto token=++sourceScrubSerial_;
            QTimer::singleShot(0,this,[this,token] {
                if (sourceScrubSerial_==token && (!playing_ || activeMonitor_!="source") && asyncMonitor(false))
                    requestPicture(false,false);
            });
        } else pullFrames();
    }
#endif
    emit selectionChanged();
}

static QString sourceRouteKey(const QString& path,const QString& asset) {
    return "sourceRoutes/"+QString::fromLatin1(QCryptographicHash::hash(
        QJsonDocument(QJsonArray{path,asset}).toJson(QJsonDocument::Compact),QCryptographicHash::Sha256).toHex());
}

manduo::AudioParams Backend::sourceRoute(const std::string& asset) const {
    if (!session_ || asset.empty()) return {};
    const auto key=sourceRouteKey(projectPath(),QString::fromStdString(asset));
    if (const auto it=sourceRoutes_.constFind(key);it!=sourceRoutes_.cend()) return it.value();
    const auto options=appSettings().value(key).toMap();
    manduo::AudioParams route;
    route.audioStreamIndex=options.value("ordinal",0).toInt();
    route.channel=options.value("channel","stereo").toString().toStdString();
    sourceRoutes_.insert(key,route);
    return route;
}

static const manduo::Clip* playableSound(const manduo::Sequence& seq,const QString& id) {
    const auto* clip=manduo::findClip(seq,id.toStdString());
    if (!clip) return nullptr;
    if (manduo::findTrack(seq,clip->trackId)->kind==manduo::TrackKind::Audio) return clip;
    if (!clip->linkGroupId) return clip->pictureOnly?nullptr:clip;
    const manduo::Clip* result=nullptr;
    for (const auto& track:seq.audioTracks) for (const auto& c:track.clips)
        if (c.linkGroupId==clip->linkGroupId && c.timeline.overlaps(clip->timeline)) {
            if (result) return nullptr;
            result=&c;
        }
    return result;
}

QVariantMap Backend::audioChoices(bool source) {
    QVariantMap result;
#ifdef MANDUO_HAS_MEDIA
    if (!session_) return result;
    const auto* clip=source?nullptr:playableSound(viewSequence(),selectedClipId_);
    if (!source && !clip) return result;
    const auto asset=clip?clip->assetVersionId:selectedAssetId_.toStdString();
    const auto rec=session_->store().getAsset(asset);
    if (!rec || !rec->originalPath) return result;
    const auto selection=clip?clip->audio:sourceRoute(asset);
    QVariantList choices;
    for (const auto& s:manduo::media::probeAudioStreams(manduo::pathFromUtf8(*rec->originalPath))) {
        for (const QString channel:{"stereo","left","right"}) {
            if (channel=="right" && s.channels<2) continue;
            const QString label=tr("音流 %1 · %2 %3").arg(s.ordinal+1).arg(QString::fromStdString(s.language),
                channel=="stereo"?tr("原声道"):channel=="left"?tr("仅左声道"):tr("仅右声道"));
            choices.push_back(QVariantMap{{"label",label},{"ordinal",s.ordinal},{"channel",channel},
                {"selected",selection.audioStreamIndex==s.ordinal && selection.channel==channel.toStdString()}});
        }
    }
    result={{"choices",choices},{"owner",clip?QString::fromStdString(clip->clipId):selectedAssetId_},{"revision",revision()}};
#endif
    return result;
}

bool Backend::chooseAudioRoute(bool source,const QString& owner,int rev,int ordinal,const QString& channel) {
    if (!session_ || owner.isEmpty() || rev!=revision()) return false;
    const auto choices=audioChoices(source);
    if (choices.value("owner").toString()!=owner) return false;
    bool valid=false;
    for (const auto& row:choices.value("choices").toList()) {
        const auto value=row.toMap();
        if (value["ordinal"].toInt()==ordinal && value["channel"].toString()==channel) valid=true;
    }
    if (!valid) {refresh(tr("音流或声道不可用，请重新选择"));return false;}
    pause();
    if (source) {
        const auto key=sourceRouteKey(projectPath(),owner);
        auto& route=sourceRoutes_[key];
        route.audioStreamIndex=ordinal;
        route.channel=channel.toStdString();
        appSettings().setValue(key,QVariantMap{{"ordinal",ordinal},{"channel",channel}});
        updateSourceLength();
        if (selectedMediaKind()=="audio") {
            // The bin and source monitor can both hold a request for this ID.
            // Changing channels does not change that visibility reference count.
            emit thumbReady(owner,{});
            pullFrames();
            thumbQueue_.removeAll(owner);
            thumbQueue_.prepend(owner);
            QTimer::singleShot(0,this,&Backend::nextThumb);
        }
        emit selectionChanged();
        refresh(tr("已切换原片音流"));
        return true;
    }
    const auto* clip=playableSound(viewSequence(),selectedClipId_);
    if (!clip) return false;
    auto audio=clip->audio;
    audio.audioStreamIndex=ordinal;
    audio.channel=channel.toStdString();
    return audio==clip->audio || commitOps({manduo::SetAudioParams{clip->clipId,audio}},tr("切换片段音流"));
}

void Backend::addSourceRoute(std::vector<manduo::Command>& ops,const manduo::Sequence& seq) const {
    std::vector<manduo::Command> extra;
    auto append=[&](const auto& op,bool linked) {
        const auto route=sourceRoute(op.assetVersionId);
        if (!route.audioStreamIndex && route.channel=="stereo") return;
        const auto* lane=manduo::findTrack(seq,op.trackId);
        if (lane && (lane->kind==manduo::TrackKind::Audio || linked))
            extra.emplace_back(manduo::SetAudioParams{op.clipId,route});
    };
    for (const auto& op:ops) {
        if (auto* ins=std::get_if<manduo::InsertClip>(&op)) append(*ins,ins->linkSourceAudio);
        if (auto* put=std::get_if<manduo::OverwriteClip>(&op)) append(*put,put->linkSourceAudio);
    }
    ops.insert(ops.end(),extra.begin(),extra.end());
}

void Backend::updateSourceLength() {
#ifdef MANDUO_HAS_MEDIA
    int frames = 0;
    largeCfr_=false;
    if (session_ && media_ && !sourceMedia_.empty()) {
        auto& store = session_->store();
        auto rec = store.getAsset(selectedAssetId_.toStdString());
        manduo::media::SourceInfo info;
        if (rec && rec->kind==manduo::project::MediaKind::Image && scrubGraph_ && droppingImage()) {
            // Imported stills already have a size and use the project clock.
            info.still=true;
            info.fps=scrubGraph_->sequence.frameRate;
            info.width=rec->width.value_or(0);
            info.height=rec->height.value_or(0);
        } else {
            auto indexed=manduo::media::MonitorReader::indexedTiming(sourceMedia_);
            info = indexed ? *indexed : media_->probeMedia(sourceMedia_);
        }
        sourceRate_ = info.fps;
        const auto hash=rec && rec->sha256?QString::fromStdString(*rec->sha256):QString{};
        auto request=proxyRequest(selectedAssetId_);
        request.light=lightProxyIds_.contains(selectedAssetId_);
        const auto identity=request.key();
        if (identity!=proxyKey_ || (proxyFile_.isEmpty() && programProxies_.contains(selectedAssetId_.toStdString()))) {
            clearProxySelection();
            proxyKey_=identity;
            proxyCache_=ProxyQueue::cache(projectPath(),request,info.fps,info.width,info.height);
            const auto active=programProxies_.find(selectedAssetId_.toStdString());
            if (active!=programProxies_.end() && active->second.sourceHash==hash.toStdString() &&
                active->second.file==manduo::pathFromUtf8(proxyCache_.toStdString())) proxyFile_=proxyCache_;
            emit proxyChanged();
        }
        sourceTimeBase_ = info.timeBase;
        variable_ = info.variable;
        largeCfr_ = info.video && !info.variable && std::max(info.width,info.height)>=3840;
        const auto key = selectedAssetId_ + "|" + QString::fromStdString(manduo::pathToUtf8(sourceMedia_));
        if (indexedSource_ != key) {
            indexedSource_ = key;
            pts_.clear();
            const auto request = ++indexRequest_;
            if (variable_) {
                using IndexJob = QFutureWatcher<std::vector<int64_t>>;
                auto* job = new IndexJob(this);
                connect(job,&IndexJob::finished,this,[this,job,request] {
                    job->deleteLater();
                    if (request!=indexRequest_) return;
                    pts_ = job->result();
                    if (pts_.empty()) {
                        indexedSource_.clear();
                        refresh(QStringLiteral("无法建立画面索引，请重新选择素材"));
                    } else emit selectionChanged();
                });
                job->setFuture(QtConcurrent::run([file=sourceMedia_,info] {
                    try { return manduo::media::presentationTimes(file,info); }
                    catch (...) { return std::vector<int64_t>{}; }
                }));
            }
        }
        frames = info.frames;
        if (rec && rec->kind && info.still) frames = rec->frames(sourceRate_);
    }
    if (frames != sourceLength_) {
        sourceLength_ = frames;
        sourcePlayhead_ = std::clamp(sourcePlayhead_, 0, std::max(0, frames-1));
        clearMarks();
        emit sourcePlayheadChanged();
        emit selectionChanged();
    }
#endif
}

int Backend::displayIndex(int frame) const {
    if (pts_.empty()) return frame;
    const auto ticks = manduo::mulDivRound(frame,sourceRate_.den*sourceTimeBase_.den,sourceRate_.num*sourceTimeBase_.num);
    return std::clamp(int(std::upper_bound(pts_.begin(),pts_.end(),ticks)-pts_.begin())-1,0,int(pts_.size())-2);
}

int Backend::frameSlot(int index) const {
    if (pts_.empty()) return index;
    if (index>=int(pts_.size())-1) return sourceLength_;
    const auto pts = pts_[std::max(0,index)];
    return int(manduo::mulDivRound(pts,sourceTimeBase_.num*sourceRate_.num,sourceTimeBase_.den*sourceRate_.den));
}

manduo::SourceTime Backend::sourceBoundary(int frame, bool exclusive) const {
    if (pts_.empty()) return sourceFromFrames(frame,sourceRate_);
    const int i = exclusive ? displayIndex(frame-1)+1 : displayIndex(frame);
    return {pts_[i],sourceTimeBase_};
}

bool Backend::setMarkIn() {
    if (sourceLength_<=0) return false;
    marked_ = true;
    markIn_ = frameSlot(displayIndex(sourcePlayhead_));
    if (markOut_ <= markIn_) markOut_ = sourceLength_;
    emit marksChanged();
    if (playing_ && activeMonitor_=="source" && monitor_[0].loop==2) applyShuttleTimer();
    refresh(tr("已标记入点 · 第 %1 帧").arg(markIn_+1));
    return true;
}

bool Backend::setMarkOut() {
    if (sourceLength_<=0) return false;
    marked_ = true;
    markOut_ = frameSlot(displayIndex(sourcePlayhead_)+1);
    if (markIn_ >= markOut_) markIn_ = 0;
    emit marksChanged();
    if (playing_ && activeMonitor_=="source" && monitor_[0].loop==2) applyShuttleTimer();
    refresh(tr("已标记出点 · 选中 %1 帧").arg(markOut_-markIn_));
    return true;
}

manduo::SourceTime Backend::sourceFromFrames(int64_t frames, const manduo::Rational& rate) const {
    manduo::SourceTime t;
    t.timeBase = manduo::Rational::reduced(rate.den, rate.num);
    t.pts = frames;
    return t;
}

manduo::SourceTime Backend::sourceAtFrame(const manduo::SourceTime& start, int64_t frames,
                                            const manduo::Rational& rate) const {
    manduo::SourceTime out = start;
    const int64_t mid = manduo::mulDivRound(frames, start.timeBase.den, start.timeBase.num);
    out.pts = start.pts + manduo::mulDivRound(mid, rate.den, rate.num);
    return out;
}

std::string Backend::newClipId(const std::string& prefix) const {
    const int rev = session_ ? static_cast<int>(session_->store().currentRevision()) : 0;
    return prefix + "-" + std::to_string(rev) + "-" + std::to_string(playhead_) + "-" + std::to_string(sourcePlayhead_);
}

const manduo::Clip* Backend::resolveTargetClip(const manduo::Sequence& seq, manduo::Track** trackOut,
                                                bool atPlayhead) const {
    if (!selectedClipId_.isEmpty()) {
        for (auto* tracks : {const_cast<std::vector<manduo::Track>*>(&seq.videoTracks),
                             const_cast<std::vector<manduo::Track>*>(&seq.audioTracks)}) {
            for (auto& t : *tracks) {
                for (auto& c : t.clips) {
                    if (c.clipId == selectedClipId_.toStdString() && (!atPlayhead || c.timeline.contains(playhead_))) {
                        if (trackOut) *trackOut = &t;
                        return &c;
                    }
                }
            }
        }
    }
    const manduo::Clip* found = nullptr;
    auto scan = [&](const std::vector<manduo::Track>& tracks) {
        for (auto& t : const_cast<std::vector<manduo::Track>&>(tracks)) {
            for (auto& c : t.clips) {
                if (c.timeline.contains(playhead_) && playhead_ != c.timeline.end) {
                    found = &c;
                    if (trackOut) *trackOut = &t;
                    return true;
                }
            }
        }
        return false;
    };
    if (scan(seq.videoTracks)) return found;
    scan(seq.audioTracks);
    return found;
}

bool Backend::commitOps(std::vector<manduo::Command> ops, const QString& label,
                        const manduo::Sequence* finishingTimelineGesture, bool liveGain,
                        const QString& expectedSequence, int expectedRevision) {
    if (!session_) {
        refresh(QStringLiteral("未打开"));
        return false;
    }
    auto& store = session_->store();
    const auto ids = store.sequenceIds();
    if (ids.empty()) return false;
    manduo::Id current;
    try { current=store.resolveSequence(); }
    catch (const std::exception&) {
        sequenceParents_.clear();
        focusSequence(ids.front());
        refresh(tr("原序列已删除，本次编辑未提交，请重新选择序列"));
        return false;
    }
    if (!expectedSequence.isEmpty() && expectedSequence.toStdString() != current) {
        refresh(tr("序列已切换，本次编辑未提交"));
        return false;
    }
    const auto seq = finishingTimelineGesture ? manduo::Sequence{} : store.loadSequence(current);
    const auto& before = finishingTimelineGesture ? *finishingTimelineGesture : seq;
    if (before.sequenceId!=current) {refresh(tr("序列已切换，本次编辑未提交"));return false;}
    if (expectedRevision >= 0 && before.revision != expectedRevision) {
        refresh(tr("工程或序列已变化，请刷新后重试"));
        return false;
    }
    manduo::EditBatch batch;
    batch.requestId = "ui-" + label.toStdString() + "-" + std::to_string(store.currentRevision() + 1);
    batch.projectId = session_->projectId();
    batch.sequenceId = before.sequenceId;
    batch.expectedRevision = expectedRevision >= 0 ? expectedRevision : before.revision;
    batch.operations = std::move(ops);
    if (gestureCheck_) {
        if (gestureCheck_->expected != before.revision) return false;
        if (gestureCheck_->preview) return store.preview(batch).ok;
    }
    QElapsedTimer traceTimer; traceTimer.start();
    manduo::CommitResult result;
    try {
        result = store.commit(batch);
    } catch (const manduo::project::SqliteError& e) {
        refresh(projectWriteFailure(e));
        return false;
    }
    const auto dbMs=traceTimer.restart();
    // Marker edits do not change any video frame or audio sample. Clip label
    // color edits preserve the playing graph, timeline delegates, and video
    // thumbnails while letting colored audio clips fetch color-keyed waveforms.
    const bool markerOnly=batch.operations.size()==1 && std::holds_alternative<manduo::SetMarker>(batch.operations.front());
    const bool captionsOnly=batch.operations.size()==1 && std::holds_alternative<manduo::SetCaptions>(batch.operations.front());
    const bool notesOnly=!batch.operations.empty() && std::all_of(batch.operations.begin(),batch.operations.end(),
        [](const auto& op){
            return std::holds_alternative<manduo::AddNote>(op) ||
                   std::holds_alternative<manduo::SetNoteRange>(op) ||
                   std::holds_alternative<manduo::SetNoteText>(op) ||
                   std::holds_alternative<manduo::DeleteNote>(op);
        });
    const bool colorsOnly=!batch.operations.empty() && std::all_of(batch.operations.begin(),batch.operations.end(),
        [](const auto& op){return std::holds_alternative<manduo::SetClipColor>(op);});
    const bool flagsOnly=!batch.operations.empty() && std::all_of(batch.operations.begin(),batch.operations.end(),
        [](const auto& op){
            if (const auto* edit=std::get_if<manduo::EditTrack>(&op))
                return edit->action=="solo" || edit->action=="hidden";
            return std::holds_alternative<manduo::SetTrackMute>(op);
        });
    if (result.ok && captionsOnly) {
        // Fast path for live caption edits: update in-memory sequence cache and re-render
        // current monitor frame without tearing down and rebuilding the entire video/audio graph.
        auto applied = manduo::applyBatch(before, batch.operations);
        if (applied.ok) {
            if (stripSequence_.sequenceId == current) {
                stripSequence_.captions = applied.sequence.captions;
                stripRevision_ = stripSequence_.revision = result.newRevision;
            }
#ifdef MANDUO_HAS_MEDIA
            resetPreviewCache();
            if (media_) media_->stopPreview();
            if (scrubGraph_ && scrubGraph_->sequence.sequenceId == current) {
                for (auto& epoch : scrubGraph_->generation) ++epoch;
                auto nextGraph = std::make_shared<ScrubGraph>();
                nextGraph->sequence = scrubGraph_->sequence;
                nextGraph->sequence.captions = applied.sequence.captions;
                nextGraph->sequence.revision = result.newRevision;
                nextGraph->paths = scrubGraph_->paths;
                nextGraph->originals = scrubGraph_->originals;
                nextGraph->length = scrubGraph_->length;
                nextGraph->black = scrubGraph_->black;
                auto& ranges = nextGraph->videoRanges;
                for (const auto& track : nextGraph->sequence.videoTracks) {
                    for (const auto& clip : track.clips) {
                        if (!track.hidden && clip.enabled) ranges.push_back(clip.timeline);
                    }
                }
                for (const auto& cue : nextGraph->sequence.captions) {
                    if (cue.visible && cue.begin < nextGraph->length)
                        ranges.push_back({cue.begin, std::min(cue.end, nextGraph->length)});
                }
                std::sort(ranges.begin(), ranges.end(),
                    [](const auto& left, const auto& right) { return left.begin < right.begin; });
                size_t merged = 0;
                for (const auto range : ranges) {
                    if (merged > 0 && range.begin <= ranges[merged - 1].end)
                        ranges[merged - 1].end = std::max(ranges[merged - 1].end, range.end);
                    else
                        ranges[merged++] = range;
                }
                ranges.resize(merged);
                auto oldGraph = std::exchange(scrubGraph_, std::move(nextGraph));
                (void)QtConcurrent::run([oldGraph = std::move(oldGraph)] {});
            }
            programBuildPending_ = true;
            programGraphReady_ = false;
#endif
            viewJson_.clear();
            (void)viewSequence();
            status_ = label;
            captionPreviewActive_ = false;
            emit captionsChanged();
            emit timelineMetadataChanged();
#ifdef MANDUO_HAS_MEDIA
            if (!baseProgramFrame_.isNull() && baseProgramFrameIndex_ == playhead_ &&
                baseProgramSequence_.toStdString() == current && baseProgramLimit_ == previewLimit_) {
                QImage composited = baseProgramFrame_.format() == QImage::Format_RGB32
                    ? baseProgramFrame_.copy()
                    : baseProgramFrame_.convertToFormat(QImage::Format_RGB32);
                if (!applied.sequence.captions.empty()) {
                    manduo::media::overlayMonitorCaptions(composited, applied.sequence.captions, playhead_);
                }
                baseProgramRevision_ = int(result.newRevision);
                publishMonitorFrame(true, composited, playhead_);
                emit framesChanged();
            } else {
                requestPicture(true, false);
            }
            if (playing_ && activeMonitor_ == "program" && asyncMonitor(true)) {
                selectMonitorBuffer(true);
                primeMonitor(true, playhead_, true);
            }
#endif
            return true;
        }
    }
    if (result.ok && (markerOnly || notesOnly || colorsOnly || flagsOnly) && finishingTimelineGesture==&stripSequence_) {
        bool visibility=false;
        if (notesOnly) {
            auto applied=manduo::applyBatch(stripSequence_,batch.operations);
            if (applied.ok) {
                stripSequence_.notes=std::move(applied.sequence.notes);
                stripRevision_=stripSequence_.revision=result.newRevision;
                viewJson_.clear();
            }
        }
        if (colorsOnly) {
            bool patched=true;
            for (const auto& op:batch.operations) {
                const auto& sc=std::get<manduo::SetClipColor>(op);
                if (auto* clip=manduo::findClip(stripSequence_,sc.clipId))
                    clip->labelColor=sc.labelColor;
                else
                    patched=false;
            }
            if (patched) {
                stripRevision_=stripSequence_.revision=result.newRevision;
                viewJson_.clear();
            }
        }
        if (flagsOnly) {
            // Patch scalar flags only after the revision-checked transaction.
            // No clips move, so the cached clip pointers stay valid.
            for (const auto& op:batch.operations) {
                if (const auto* mute=std::get_if<manduo::SetTrackMute>(&op))
                    manduo::findTrack(stripSequence_,mute->trackId)->muted=mute->muted;
                else {
                    const auto& edit=std::get<manduo::EditTrack>(op);
                    auto* track=manduo::findTrack(stripSequence_,edit.trackId);
                    if (edit.action=="solo") track->solo=edit.value=="1";
                    else { track->hidden=edit.value=="1"; visibility=true; }
                }
            }
            stripRevision_=stripSequence_.revision=result.newRevision;
            viewJson_.clear();
        }
        if (markerOnly) {
            // Apply the same ID and binding rules as the store, without reparsing the project.
            auto applied=manduo::applyCommand(stripSequence_,batch.operations.front(),0);
            if (applied.ok) {
                stripSequence_.markers=std::move(applied.sequence.markers);
                stripRevision_=stripSequence_.revision=result.newRevision;
                viewJson_.clear();
            }
        }
        // Populate the per-clip lookup even if no QML view is attached.
        (void)viewSequence();
        status_=label;
        if (colorsOnly) emit timelineColorsChanged();
        if (notesOnly) emit timelineNotesChanged();
        if (flagsOnly) {
            emit timelineTrackFlagsChanged();
#ifdef MANDUO_HAS_MEDIA
            resetPreviewCache();
            if (visibility) visibilityTimer_.start(60);
            else cancelMixerEdit();
#endif
        }
        emit timelineMetadataChanged();
        if (qEnvironmentVariableIsSet("MANDUO_PROFILE_GESTURE"))
            qWarning()<<"metadata-ms"<<label<<dbMs<<traceTimer.elapsed();
        return true;
    }
    // Bind the worker to the committed drop frame. A subsequent setPlayhead()
    // would synchronously build the entire sequence again on HD projects.
    if (result.ok && droppingImage()) {
        playhead_=gestureCheck_->imageDropFrame;
        emit playheadChanged();
    }
    if (result.ok && finishingTimelineGesture && !liveGain) rebuildEngine(true);
    const auto engineMs=traceTimer.restart();
    if (result.ok) refresh(label);
    else if (result.error && result.error->code=="collision" && result.error->message.starts_with("ordinary insert"))
        refresh(tr("目标位置已有片段，请移到空白处或使用覆盖"));
    else refresh(result.error ? QString::fromStdString(result.error->message) : tr("编辑失败，请刷新后重试"));
    if (result.ok && !finishingTimelineGesture) rebuildEngine();
    if (qEnvironmentVariableIsSet("MANDUO_PROFILE_GESTURE")) qWarning()<<"gesture-ms"<<label<<dbMs<<engineMs<<traceTimer.elapsed();
    return result.ok;
}

bool Backend::splitAtPlayhead() {
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().resolveSequence());
    std::vector<manduo::Command> ops;
    std::set<manduo::Id> chosen;
    bool skipped=false,lockedLink=false;
    auto include=[&](const manduo::Clip& c) {
        if (!c.timeline.contains(playhead_) || c.timeline.begin==playhead_) return;
        const auto* t=manduo::findTrack(seq,c.trackId);
        if (t->locked && !c.linkGroupId) {skipped=true;return;}
        for (const auto& member:linkGroupCopies(seq,c)) {
            // An L/J-cut can leave a locked partner outside the cut frame.
            // Check the whole link before filtering by its time span.
            if (manduo::findTrack(seq,member.trackId)->locked) {lockedLink=true;return;}
            if (member.timeline.contains(playhead_) && member.timeline.begin<playhead_ &&
                chosen.insert(member.clipId).second)
                ops.emplace_back(manduo::SplitClip{member.clipId,playhead_,newClipId("split-"+member.clipId)});
        }
    };
    bool targeted=false;
    for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks}) for (const auto& t:*tracks)
        if (selectedClips_.size()>1 || t.target) {
            targeted=true;
            for (const auto& c:t.clips)
                if (selectedClips_.size()<=1 || selectedClips_.contains(QString::fromStdString(c.clipId))) include(c);
        }
    if (!targeted) if (const auto* target=resolveTargetClip(seq,nullptr,true)) include(*target);
    if (lockedLink) {refresh(tr("请先解锁关联的音画轨道"));return false;}
    if (ops.empty()) { refresh(skipped ? tr("目标轨已锁定") : tr("播放头未在片段内部"));return false; }
    const bool ok=commitOps(std::move(ops),tr("分割"),&seq);
    if (ok && skipped) refresh(tr("已分割，跳过锁定的独立轨道"));
    return ok;
}

bool Backend::deleteSelected() {
    if (!session_) return false;
    // D1/P0: Route strictly by mutually exclusive editTargetKind BEFORE rippleTrim,
    // selectionEdit, or any playhead-based clip lookup.
    if (editTargetKind_ == QLatin1String("caption")) {
        if (selectedCaptionIds_.isEmpty()) {
            refresh(tr("没有选中的字幕可删除"));
            return false;
        }
        return deleteCaptions(selectedCaptionIds_, revision(), currentSequenceIdQml());
    }
    if (editTargetKind_ != QLatin1String("clip") || selectedClips_.isEmpty()) {
        refresh(tr("请先选择要删除的片段或字幕"));
        return false;
    }
    if (layoutValue("rippleTrim",false).toBool()) return rippleDeleteSelected();
    if (selectedClips_.size()>1) return selectionEdit("delete");
    auto seq = session_->store().loadSequence(session_->store().resolveSequence());
    const auto* target = manduo::findClip(seq, selectedClipId_.toStdString());
    if (!target) {
        refresh(tr("所选片段已不存在，未执行删除"));
        return false;
    }
    const auto id = target->clipId;
    std::vector<manduo::Command> ops;
    for (const auto& c : linkGroupCopies(seq, *target)) ops.emplace_back(manduo::DeleteClip{c.clipId});
    const bool ok = commitOps(std::move(ops), tr("已删除片段"), &seq);
    if (ok && selectedClipId_.toStdString() == id) {
        selectedClips_.clear();
        selectedClipId_.clear();
        if (editTargetKind_ == QLatin1String("clip")) editTargetKind_.clear();
        emit selectionChanged();
        emit editTargetChanged();
    }
    return ok;
}

#include "SilenceEdit.inc"

bool Backend::rippleDeleteSelected() {
    if (!session_) return false;
    // D1/P0: Ripple delete is forbidden in caption context and never falls back to playhead lookup.
    if (editTargetKind_ == QLatin1String("caption")) {
        refresh(tr("字幕不支持波纹删除"));
        return false;
    }
    if (editTargetKind_ != QLatin1String("clip") || selectedClips_.isEmpty()) {
        refresh(tr("请先选择要波纹删除的片段"));
        return false;
    }
    return selectionEdit("rippleDelete");
}

bool Backend::beginTimelineGesture() {
    if (!session_) return false;
    agentMonitor_.pauseFollow(true);
    if (timelineLease_) return true;
    try {
        timelineLease_ = session_->store().tryTimelineLease();
    } catch (const manduo::project::SqliteError& e) {
        refresh(projectWriteFailure(e));
        return false;
    }
    if (!timelineLease_) refresh(QStringLiteral("时间线正在写入，请稍后再拖动"));
    return bool(timelineLease_);
}

QVariantMap Backend::finishTimelineGesture(const QVariantMap& draft, int expected, bool preview) {
    endTimelineGesture();
    if (!session_ || draft.value("path").toString()!=projectPath()
        || draft.value("projectId").toString()!=projectId()) return {};
    const auto id=draft.value("clipId").toString(), edge=draft.value("edge").toString();
    const auto track=draft.value("trackId").toString(), asset=draft.value("asset").toString();
    const int begin=draft.value("begin").toInt(), end=draft.value("end").toInt();
    const auto& seq=viewSequence();
    const auto* clip=manduo::findClip(seq,id.toStdString());
    const bool same=clip && clip->assetVersionId==asset.toStdString();
    QVariantMap result{{"revision",int(seq.revision)},{"available",same || edge=="asset"}};
    if (same) {
        result.insert("range",QStringLiteral("%1  [%2, %3)").arg(QString::fromStdString(clip->trackId))
                      .arg(clip->timeline.begin).arg(clip->timeline.end));
    }
    if (expected!=seq.revision) {
        refresh(QStringLiteral("时间线已更新，已保留拖动草稿"));
        rebuildEngine(true);
        result.insert("conflict",true);
        return result;
    }
    GestureCheck check{expected,preview};
    if (edge=="asset" && draft.value("token").toString().isEmpty() && !asset.isEmpty()) {
        const auto record=session_->store().getAsset(asset.toStdString());
        if (record && record->kind==manduo::project::MediaKind::Image) check.imageDropFrame=begin;
    }
    QScopedValueRollback<const GestureCheck*> guard(gestureCheck_, &check);
    bool ok=false;
    if (same && (edge=="in" || edge=="out")) {
        if (draft.value("ripple").toBool()) {
            const int delta=edge=="in"?begin-int(clip->timeline.begin):end-int(clip->timeline.end);
            ok=precisionEdit("ripple",delta,false,edge=="in"?"start":"end",id);
        } else ok=trimSelected(begin,end,id,expected,projectPath());
    } else if (same && edge=="copy") {
        ok=selectionEdit("duplicate",begin,track,id);
    } else if (same && edge=="move" && selectedClipId_==id &&
               draft.value("selection").toStringList()==selectedClips_) {
        bool complete=true;
        for (const auto& key : selectedClips_)
            if (!manduo::findClip(seq,key.toStdString())) complete=false;
        if (complete) ok=moveSelected(begin,track);
    } else if (edge=="asset" && !asset.isEmpty()) {
        const auto token=draft.value("token").toString();
        if (token.isEmpty()) {
            ok=insertAssetAt(asset,begin,0,track,draft.value("paired").toString());
            if (ok && !preview) activateMonitor("program");
        } else {
            ok=dropSource(token,begin,track,draft.value("paired").toString());
        }
    }
    result.insert("ok",ok);
    if (!ok && revision()!=expected) {
        result.insert("conflict",true);
        result.insert("revision",revision());
        refresh(QStringLiteral("时间线已更新，已保留拖动草稿"));
        rebuildEngine(true);
    }
    return result;
}

QVariantMap Backend::trimBounds(const QString& clipId) const {
    if (!session_) return {};
    const auto& seq = viewSequence();
    const auto* target = manduo::findClip(seq, clipId.toStdString());
    if (!target) return {};
    int64_t begin = 0, end = INT32_MAX, rippleBegin = -INT32_MAX;
    for (const auto& c : linkGroupCopies(seq, *target)) {
        const auto asset = session_->store().getAsset(c.assetVersionId);
        if (!asset || !asset->kind || *asset->kind == manduo::project::MediaKind::Image ||
            (c.speed && !c.speed->keys.empty())) continue; // final validation uses the speed map
        const auto start = manduo::ticksToProjectFrame(c.sourceStart.pts, c.sourceStart.timeBase, seq.frameRate);
        const auto head = std::min(c.timeline.begin, start);
        rippleBegin = std::max(rippleBegin, target->timeline.begin - start);
        begin = std::max(begin, target->timeline.begin - head);
        end = std::min(end, target->timeline.begin + asset->frames(seq.frameRate) - start);
    }
    return {{"begin", int(begin)}, {"end", int(end)}, {"rippleBegin", int(rippleBegin)}};
}

bool Backend::trimSelected(int newBegin, int newEnd, const QString& clipId, int expectedRevision,
                           const QString& ownerPath) {
    if (!session_ || (!ownerPath.isEmpty() && ownerPath != projectPath())) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    if (expectedRevision >= 0 && seq.revision != expectedRevision) {
        refresh(QStringLiteral("时间线已更新，请重新裁切"));
        return false;
    }
    const auto* target = clipId.isEmpty() ? resolveTargetClip(seq) : manduo::findClip(seq, clipId.toStdString());
    if (!target) {
        refresh(tr("请先选择要修剪的片段"));
        return false;
    }
    manduo::HalfOpenRange next{newBegin, newEnd};
    if (!next.valid() || next.empty()) {
        refresh(tr("请检查修剪范围"));
        return false;
    }
    const auto deltaIn = next.begin - target->timeline.begin;
    const auto deltaOut=next.end-target->timeline.end;
    std::vector<manduo::Command> ops;
    for (const auto& c : linkGroupCopies(seq,*target)) {
        // An L/J-cut has different durations. Apply each edge delta to its
        // own old boundary instead of forcing the peer to the same length.
        manduo::HalfOpenRange rng{c.timeline.begin+deltaIn,c.timeline.end+deltaOut};
        if (!rng.valid() || rng.empty() || rng.begin<0 || rng.end>INT_MAX) {
            refresh(tr("关联片段超出边界"));return false;
        }
        const auto start=manduo::sourceEdge(c,deltaIn,seq.frameRate);
        const auto end=manduo::sourceEdge(c,c.timeline.duration()+deltaOut,seq.frameRate);
        if (start.pts<0 || end.pts<=start.pts) {refresh(tr("原片余量不足"));return false;}
        ops.emplace_back(manduo::TrimClip{c.clipId,rng,start,end});
    }
    return commitOps(std::move(ops), tr("已修剪片段"), &seq);
}

bool Backend::trimInToPlayhead() { 
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) return false;
    return trimSelected(static_cast<int>(playhead_), static_cast<int>(target->timeline.end));
}

bool Backend::trimOutToPlayhead() {
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) return false;
    return trimSelected(static_cast<int>(target->timeline.begin), static_cast<int>(playhead_));
}

bool Backend::slipSelected(int delta) { return precisionEdit("slip",delta); }
bool Backend::slideSelected(int delta) { return precisionEdit("slide",delta); }

int Backend::transitionFrames(int duration,const QString& type,int expected) {
#ifdef MANDUO_HAS_MEDIA
    if (!session_) return 0;
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    if (expected>=0 && expected!=seq.revision) {refresh(tr("剪点已变化，请重新选择"));return 0;}
    const auto* target=resolveTargetClip(seq);
    if (!target) return 0;
    manduo::application::TransitionRequest req;
    req.outgoingClipId=target->clipId;
    req.durationFrames=duration;
    req.type=type.toStdString();
    std::vector<manduo::Command> ops;
    const auto plan=manduo::application::planTransition(store,seq,req,ops);
    const int available=plan.value("availableFrames",0);
    if (!plan.value("ok",false)) {
        if (duration) refresh(tr("请检查剪点与锁轨，可用余量 %1 帧").arg(available));
        return 0;
    }
    if (!duration && type!="remove") return available;
    return commitOps(std::move(ops),tr("编辑转场"),&seq)?std::max(1,duration):0;
#else
    return 0;
#endif
}

QVariantMap Backend::rollLimits() {
    if (!session_) return {};
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    const auto* chosen=resolveTargetClip(seq);
    if (!chosen) return {};
    int64_t left=INT_MAX,right=INT_MAX;
    for (const auto& item:linkGroupCopies(seq,*chosen)) {
        auto* tr=findTrack(seq,item.trackId);
        if (!tr || tr->locked || item.timeline!=chosen->timeline) return {};
        auto after=std::find_if(tr->clips.begin(),tr->clips.end(),[&](const auto& c){return c.timeline.begin==item.timeline.end;});
        if (after==tr->clips.end()) return {};
        const auto asset=store.getAsset(item.assetVersionId);
        if (!asset) return {};
        auto start=manduo::ticksToProjectFrame(item.sourceStart.pts,item.sourceStart.timeBase,seq.frameRate);
        auto head=manduo::ticksToProjectFrame(after->sourceStart.pts,after->sourceStart.timeBase,seq.frameRate);
        left=std::min({left,item.timeline.duration()-1,head});
        right=std::min(right,after->timeline.duration()-1);
        if (asset->kind!=manduo::project::MediaKind::Image)
            right=std::min(right,asset->frames(seq.frameRate)-start-item.timeline.duration());
    }
    return {{"clip",QString::fromStdString(chosen->clipId)},{"revision",int(seq.revision)},
        {"in",int(std::max<int64_t>(0,left))},{"out",int(std::max<int64_t>(0,right))},{"cut",int(chosen->timeline.end)}};
}

bool Backend::rollAt(const QString& clip,int rev,int delta,bool preview) {
    if (clip!=selectedClipId_ || revision()!=rev) {refresh("工程或选择已变化，请重新选择剪点");return false;}
    return precisionEdit("roll",delta,preview);
}

int Backend::soundOffset(const QString& edge) const {
    if (!session_) return 0;
    const auto& seq=viewSequence();
    const auto* c=manduo::findClip(seq,selectedClipId_.toStdString());
    if (!c || !c->linkGroupId) return 0;
    const manduo::Clip* video=nullptr;
    const manduo::Clip* audio=nullptr;
    for (const auto* lanes:{&seq.videoTracks,&seq.audioTracks})
        for (const auto& t:*lanes) for (const auto& peer:t.clips) if (peer.linkGroupId==c->linkGroupId)
            (t.kind==manduo::TrackKind::Audio?audio:video)=&peer;
    if (!audio || !video) return 0;
    return int(edge=="start"?audio->timeline.begin-video->timeline.begin:audio->timeline.end-video->timeline.end);
}

bool Backend::setSoundOffset(const QString& edge,int frames,int expected,bool preview) {
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || expected!=revision()) {refresh(tr("剪点已变化，请重新选择"));return false;}
    const int delta=frames-soundOffset(edge);
    if (!delta) return false;
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    if (seq.revision!=expected) return false;
    manduo::application::PrecisionEditRequest req;
    req.mode="lj_cut"; req.edge=edge.toStdString(); req.deltaFrames=delta;
    req.clipId=selectedClipId_.toStdString(); req.previewOnly=preview;
    std::vector<manduo::Command> ops;
    auto plan=manduo::application::planPrecisionEdit(store,seq,req,ops);
    if (!plan.value("ok",false)) {refresh(tr("请检查声音余量、相邻剪点和关联轨锁定"));return false;}
    if (preview) {
        manduo::EditBatch batch;
        batch.projectId=session_->projectId();batch.sequenceId=seq.sequenceId;batch.expectedRevision=expected;
        batch.requestId=newClipId("sound");batch.operations=ops;
        return store.preview(batch).ok;
    }
    return commitOps(std::move(ops),tr("调整声音剪点"),&seq);
#else
    return false;
#endif
}

bool Backend::precisionEdit(const QString& mode,int delta,bool preview,const QString& edge,const QString& id) {
    if (!session_ || (!delta && !preview)) return false;
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    const auto* target=id.isEmpty()?resolveTargetClip(seq):manduo::findClip(seq,id.toStdString());
    if (!target) {refresh("请选择要精剪的片段");return false;}
    const auto cut=target->timeline.end;
    std::vector<manduo::Command> shrink;
    auto boundary=[&]{refresh("已到剪点边界，请检查相邻片段、关联轨和源余量");return false;};
#ifdef MANDUO_HAS_MEDIA
    manduo::application::PrecisionEditRequest req;
    req.mode=mode.toStdString();req.clipId=target->clipId;req.edge=edge.toStdString();
    req.deltaFrames=delta;req.previewOnly=preview;
    auto result=manduo::application::planPrecisionEdit(store,seq,req,shrink);
    if (!result.value("ok",false)) {
        if (mode=="ripple") refresh(QString::fromStdString(result.value("message","请检查剪点")));
        else boundary();
        return false;
    }
#else
    return boundary();
#endif
    if (preview) {
#ifdef MANDUO_HAS_MEDIA
        if (!scrubGraph_ || trimStatus_=="busy") return false;
        if (playing_) pause();
        if (delta) {
            manduo::EditBatch batch;
            batch.projectId=session_->projectId();
            batch.sequenceId=seq.sequenceId;
            batch.requestId=newClipId("roll-preview");
            batch.expectedRevision=seq.revision;
            batch.operations=shrink;
            if (!store.preview(batch).ok) return boundary();
            auto draft=manduo::applyBatch(seq,shrink);
            if (!draft.ok) return boundary();
            seq=std::move(draft.sequence);
        }
        const auto serial=++trimRequest_;
        trimStatus_="busy";emit trimChanged();
        auto* job=new QFutureWatcher<QPair<QImage,QImage>>(this);
        connect(job,&QFutureWatcher<QPair<QImage,QImage>>::finished,this,[this,job,serial,owner=session_,rev=seq.revision]{
            auto pair=job->result();
            job->deleteLater();
            if (serial!=trimRequest_) return;
            trimImages_[0]=pair.first;trimImages_[1]=pair.second;
            trimStatus_=owner==session_ && rev==revision() && !pair.first.isNull() && !pair.second.isNull()?
                QString::number(serial):QString("error");
            emit trimChanged();
        });
        job->setFuture(QtConcurrent::run([seq=std::move(seq),at=cut+delta,paths=scrubGraph_->paths]() -> QPair<QImage,QImage> {
            try {
                manduo::media::Engine engine;
                engine.setMediaInputs(paths);
                if (!engine.buildGraph(seq)) return {};
                auto frame=[&](int64_t pos) {
                    int w=0,h=0;
                    std::vector<uint8_t> rgb;
                    if (!engine.getFrameRgb(pos,w,h,rgb,640)) return QImage{};
                    return rgbToImage(w,h,rgb);
                };
                auto a=frame(at-1);
                return {a,frame(at)};
            } catch (...) {return {};}
        }));
        return true;
#else
        return false;
#endif
    }
    return commitOps(std::move(shrink),mode,&seq);
}

QString Backend::pairedDropTrack(const QString& videoTrack,int begin,int length) const {
    // sequenceJson populated this snapshot. No database or decoder in pointer moves.
    if (!session_ || begin<0 || length<=0 || begin>INT_MAX-length) return {};
    const auto* video=manduo::findTrack(stripSequence_,videoTrack.toStdString());
    if (!video || video->locked || video->kind!=manduo::TrackKind::Video) return {};
    const auto* audio=dropPartner(stripSequence_,*video,{begin,begin+length});
    return audio ? QString::fromStdString(audio->trackId) : QString{};
}

bool Backend::moveSelected(int toBegin, const QString& toTrackId) {
    if (selectedClips_.size()>1) return selectionEdit("move",toBegin,toTrackId);
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) {
        refresh(tr("请先选择要移动的片段"));
        return false;
    }
    const auto trackId = toTrackId.isEmpty() ? target->trackId : toTrackId.toStdString();
    const int delta = toBegin - static_cast<int>(target->timeline.begin);
    std::vector<manduo::Command> ops;
    for (const auto& c : linkGroupCopies(seq, *target)) {
        const auto destTrack = (c.clipId == target->clipId) ? trackId : c.trackId;
        const auto destBegin = c.timeline.begin + delta;
        if (destBegin<0) {refresh(QStringLiteral("链接片段不能移到时间线之前"));return false;}
        if (gestureCheck_) {
            const auto* dest=manduo::findTrack(seq,destTrack);
            if (!dest || dest->locked || destBegin>INT_MAX-c.timeline.duration()) return false;
            clearDropRange(ops,*dest,{destBegin,destBegin+c.timeline.duration()},newClipId("move"),&c);
        }
        ops.emplace_back(manduo::MoveClip{c.clipId, destTrack, destBegin});
    }
    return commitOps(std::move(ops), tr("已移动片段"), &seq);
}

QVariantMap Backend::previewRangeEdit(const QString& action) {
    cancelRangeEdit();
    const bool ripple=action=="timeline.leftRipple" || action=="timeline.rightRipple";
    if (!session_ || (!ripple && action!="push" && action!="extract" && action!="gap")) return {};
    pause();
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    rangeSession_=session_;
    rangeSequence_=seq.sequenceId;
    manduo::PlayheadRipple plan;
    if (ripple) {
        std::unordered_set<std::string> ids;
        for (const auto& id:selectedClips_) ids.insert(id.toStdString());
        if (!selectedClipId_.isEmpty()) ids.insert(selectedClipId_.toStdString());
        plan=manduo::planRipple(seq,playhead_,action=="timeline.leftRipple",ids,newClipId("ripple"));
        if (!plan.error.empty()) {refresh(QString::fromStdString(plan.error));return {};}
        rangeRevision_=seq.revision;
        rangeOps_=std::move(plan.ops);
    } else if (!(action=="push"?placeFromMarks(false,true,true):extractTimeline(action=="gap",true))) return {};
    manduo::EditBatch batch;
    batch.sequenceId=seq.sequenceId;
    batch.projectId=session_->projectId();
    batch.expectedRevision=rangeRevision_;
    batch.requestId=newClipId("range-preview");
    batch.operations=rangeOps_;
    const auto result=store.preview(batch);
    if (!result.ok || seq.revision!=rangeRevision_) {
        cancelRangeEdit();
        refresh("无法应用，请检查锁轨、源余量和工程修订");
        return {};
    }
    if (ripple) { applyRangeEdit();return {}; }
    auto draft=manduo::applyBatch(seq,rangeOps_);
    if (!draft.ok) {cancelRangeEdit();return {};}
    auto span=[](const auto& range) {return QString("[%1, %2)").arg(range.begin).arg(range.end);};
    const auto& op=std::get<manduo::SpliceRange>(rangeOps_.front());
    QStringList lines;
    if (plan.captions) lines<<QStringLiteral("同步调整字幕 %1 条").arg(plan.captions);
    if (plan.markers) lines<<QStringLiteral("同步调整标记 %1 个").arg(plan.markers);
    for (const auto* group:{&seq.videoTracks,&seq.audioTracks}) for (const auto& track:*group) {
        const auto label=QString::fromStdString(track.trackId)+"   ";
        const auto* after=manduo::findTrack(draft.sequence,track.trackId);
        for (const auto& clip:track.clips) {
            auto* changed=manduo::findClip(draft.sequence,clip.clipId);
            if (changed && changed->timeline==clip.timeline) continue;
            lines<<label+span(clip.timeline)+"  →  "+(changed?span(changed->timeline):"移除");
        }
        for (const auto& clip:after->clips) if (!manduo::findClip(seq,clip.clipId))
            lines<<label+"新增  "+span(clip.timeline);
    }
    return {{"range",span(op.timeline)},{"frames",int(op.timeline.duration())},{"changes",lines}};
}

bool Backend::applyRangeEdit() {
    if (!session_ || rangeOps_.empty()) return false;
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    if (session_!=rangeSession_.lock() || seq.sequenceId!=rangeSequence_ || seq.revision!=rangeRevision_) {cancelRangeEdit();refresh("工程已变更，请重新预演");return false;}
    const auto range=std::get<manduo::SpliceRange>(rangeOps_.front());
    auto ops=std::move(rangeOps_);cancelRangeEdit();
    if (!commitOps(std::move(ops),range.openSpace?"推移插入":range.gapsOnly?"删除空隙":"提取选区",&seq)) return false;
    if (!range.openSpace) {clearProgramMarks();setPlayhead(int(range.timeline.begin));}
    return true;
}

bool Backend::extractTimeline(bool gap,bool preview) {
    if (!session_) return false;
    auto seq=session_->store().loadSequence(session_->store().sequenceIds().front());
    manduo::HalfOpenRange range{programIn_,programOut_};
    if (gap) {
        range={0,INT32_MAX};
        for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks})
            for (const auto& t:*tracks) for (const auto& c:t.clips) {
                if (c.timeline.contains(playhead_)) { refresh(QStringLiteral("请把播放头放在各轨的公共空隙内")); return false; }
                if (c.timeline.end<=playhead_) range.begin=std::max(range.begin,c.timeline.end);
                else range.end=std::min(range.end,c.timeline.begin);
            }
        if (range.end==INT32_MAX) { refresh(QStringLiteral("后方没有片段")); return false; }
    } else if (range.end<=range.begin) { refresh(QStringLiteral("请先在时间线设置入出点")); return false; }
    pause();
    if (preview) {
        rangeOps_={manduo::SpliceRange{range,{},newClipId("cut"),false,gap}};
        rangeRevision_=seq.revision;
        return true;
    }
    if (!commitOps({manduo::SpliceRange{range,{},newClipId("cut"),false,gap}},
                   gap?QStringLiteral("删除空隙"):QStringLiteral("提取选区"),&seq)) return false;
    clearProgramMarks();
    setPlayhead(int(range.begin));
    return true;
}

static bool looksAudioPath(const QString& path);
static int64_t markedDuration(manduo::Rational rate,manduo::SourceTime start,manduo::SourceTime end) {
    if (start.timeBase!=end.timeBase || end.pts<=start.pts) return 0;
    const auto numerator=rate.num*start.timeBase.num;
    const auto denominator=rate.den*start.timeBase.den;
    if (numerator<=0 || denominator<=0) return 0;
    const auto ticks=end.pts-start.pts;
    return manduo::mulDivChecked(ticks,numerator,denominator,false)
        + (ticks%(denominator/std::gcd(numerator,denominator))!=0);
}

QVariantMap Backend::beginSourceDrag() {
    sourceDrag_={};
    if (!session_ || selectedAssetId_.isEmpty() || markOut_<=markIn_ || markOut_>sourceLength_) return {};
    if (variable_ && pts_.empty()) { refresh(QStringLiteral("请等待原片索引完成")); return {}; }
    auto& store=session_->store();
    const auto asset=store.getAsset(selectedAssetId_.toStdString());
    if (!asset || !asset->originalPath || !QFileInfo::exists(QString::fromStdString(*asset->originalPath))) {
        refresh(QStringLiteral("请先重新链接离线素材"));return {};
    }
    auto& drag=sourceDrag_;
    drag.audio=asset->kind ? asset->kind==manduo::project::MediaKind::Audio : looksAudioPath(QString::fromStdString(*asset->originalPath));
    drag.linked=!drag.audio && (!asset->kind || (asset->kind==manduo::project::MediaKind::Video && asset->hasAudio));
    drag.start=sourceBoundary(markIn_,false);
    drag.end=sourceBoundary(markOut_,true);
    if (drag.audio && asset->sampleRate && *asset->sampleRate>0) {
        const int hz=*asset->sampleRate;
        auto samples=[&](auto time){return manduo::mulDivRound(time.pts,time.timeBase.num*hz,time.timeBase.den);};
        const auto limit=samples(manduo::SourceTime{asset->durationTicks,asset->timeBase});
        drag.start={samples(drag.start),{1,hz}};
        drag.end={std::min(limit,samples(drag.end)),{1,hz}};
    }
    const auto seq=store.loadSequence(store.sequenceIds().front());
    const auto duration=markedDuration(seq.frameRate,drag.start,drag.end);
    if (duration<=0 || duration>INT_MAX) {refresh(QStringLiteral("请重新设置原片入出点"));return {};}
    drag.owner=session_;
    drag.asset=selectedAssetId_;
    drag.sequence=QString::fromStdString(seq.sequenceId);
    drag.revision=seq.revision;
    drag.length=int(duration);
    drag.token=QUuid::createUuid().toString(QUuid::WithoutBraces);
    return {{"token",drag.token},{"projectId",projectId()},{"revision",revision()},{"duration",drag.length},{"audio",drag.audio},{"linked",drag.linked},
            {"label",assetDisplayName(drag.asset)},{"id",drag.asset}};
}

bool Backend::dropSource(const QString& token,int frame,const QString& track,const QString& paired) {
    if (token.isEmpty() || token!=sourceDrag_.token) {refresh(QStringLiteral("拖动已失效，请重新拖入")); return false;}
    const auto drag=sourceDrag_;
    if (!gestureCheck_) sourceDrag_={};
    if (!session_ || drag.owner.lock()!=session_ || selectedAssetId_!=drag.asset ||
        frame<0 || frame>INT_MAX-drag.length) {refresh(QStringLiteral("原片或目标位置已变化，请重新拖入"));return false;}
    auto& store=session_->store();
    const auto seq=store.loadSequence(store.sequenceIds().front());
    auto asset=store.getAsset(drag.asset.toStdString());
    if ((!gestureCheck_ && drag.revision!=seq.revision) || seq.sequenceId!=drag.sequence.toStdString() ||
        !asset || !asset->originalPath || !QFileInfo::exists(QString::fromStdString(*asset->originalPath))) {
        refresh(QStringLiteral("工程或素材已变化，请重新拖入"));return false;
    }
    if (!placeDrop(seq,track,paired,asset->assetVersionId,{frame,frame+drag.length},
                   drag.start,drag.end,drag.audio,drag.linked)) return false;
    if (gestureCheck_ && gestureCheck_->preview) return true;
    sourceDrag_={};
    activateMonitor("program");
    return true;
}

bool Backend::placeDrop(const manduo::Sequence& seq,const QString& track,const QString& paired,
                        const std::string& asset,manduo::HalfOpenRange range,manduo::SourceTime start,
                        manduo::SourceTime end,bool audio,bool linked) {
    const auto* dest=manduo::findTrack(seq,track.toStdString());
    if (!dest || dest->locked || (dest->kind==manduo::TrackKind::Audio)!=audio) {
        refresh(tr("请拖到类型匹配的未锁定轨道"));
        return false;
    }
    const auto* partner=linked ? dropPartner(seq,*dest,range) : nullptr;
    if (linked && (!partner || ((!paired.isEmpty() || gestureCheck_) && paired.toStdString()!=partner->trackId))) {
        refresh(tr("原声音轨不可用，请检查音轨锁定和目标轨道"));
        return false;
    }
    std::vector<manduo::Command> ops;
    ops.emplace_back(manduo::OverwriteClip{dest->trackId,newClipId(audio?"drop-a":"drop-v"),
        asset,range,start,end,std::nullopt,false,linked});
    addSourceRoute(ops,seq);
    const bool preview=gestureCheck_ && gestureCheck_->preview;
    if (!preview) pause();
    if (!commitOps(std::move(ops),tr("拖入素材"),&seq)) return false;
    if (!preview && !droppingImage()) setPlayhead(int(range.begin));
    return true;
}

bool Backend::placeFromMarks(bool overwrite,bool push,bool preview,bool append) {
    if (variable_ && pts_.empty()) {
        refresh(QStringLiteral("等待素材画面索引完成后重试"));
        return false;
    }
    if (!session_) return false;
    if (markOut_ <= markIn_) {
        refresh(tr("请先在素材监视器标记入点和出点"));
        return false;
    }
    auto& store = session_->store();
    auto seq = store.loadSequence(store.sequenceIds().front());
    std::string assetId = selectedAssetId_.toStdString();
    if (assetId.empty()) {
        manduo::project::SearchQuery q;
        const auto hits = store.search(q);
        if (!hits.empty()) assetId = hits.front().assetVersionId;
    }
    if (assetId.empty()) {
        refresh(tr("请先选择素材"));
        return false;
    }
    const auto asset=store.getAsset(assetId);
    const bool audio=asset && asset->kind==manduo::project::MediaKind::Audio;
    manduo::Track* dest = nullptr;
    for (auto& t : (audio ? seq.audioTracks : seq.videoTracks)) {
        if (t.target) { dest=t.locked?nullptr:&t; break; }
        if (!dest && !t.locked) dest=&t;
    }
    if (!dest) {
        refresh(audio ? QStringLiteral("没有可用的音轨") : QStringLiteral("没有可用的视频轨"));
        return false;
    }
    const auto srcStart = sourceBoundary(markIn_,false);
    const auto srcEnd = sourceBoundary(markOut_,true);
    const auto dur=markedDuration(seq.frameRate,srcStart,srcEnd);
    int64_t at=playhead_;
    if (append) {
        at=0;
        for (const auto& c:dest->clips) at=std::max(at,c.timeline.end);
        if (!audio) for (const auto& ref:seq.nested) at=std::max(at,ref.end);
    }
    if (dur<=0 || dur>INT_MAX-at) {refresh(tr("请检查素材选区和插入位置"));return false;}
    manduo::HalfOpenRange timeline{at,at+dur};
    auto place=[&](std::vector<manduo::Command> operations,const QString& label) {
        addSourceRoute(operations,seq);
        const bool ok=commitOps(std::move(operations),append ? tr("已追加到轨尾") : label,&seq);
        if (ok && append) setPlayhead(int(at));
        return ok;
    };
    const auto clipId = newClipId(overwrite ? "ow" : "ins");
    const auto audioTarget=std::find_if(seq.audioTracks.begin(),seq.audioTracks.end(),[](const auto& t){return t.target;});
    if (push) {
        std::vector<manduo::Command> ops{manduo::SpliceRange{timeline,{},newClipId("push"),true}};
        std::optional<manduo::Id> group;
        if (asset && asset->kind==manduo::project::MediaKind::Video && asset->hasAudio) {
            const auto it=audioTarget!=seq.audioTracks.end()?audioTarget:std::find_if(seq.audioTracks.begin(),seq.audioTracks.end(),[](const auto& t){return !t.locked;});
            if (it==seq.audioTracks.end() || it->locked) { refresh(QStringLiteral("请解锁或添加音轨")); return false; }
            group=newClipId("link");
            ops.emplace_back(manduo::InsertClip{it->trackId,newClipId("ins-a"),assetId,timeline,srcStart,srcEnd,group});
        }
        ops.emplace_back(manduo::InsertClip{dest->trackId,clipId,assetId,timeline,srcStart,srcEnd,group});
        pause();
        addSourceRoute(ops,seq);
        if (preview) {rangeOps_=std::move(ops);rangeRevision_=seq.revision;return true;}
        return commitOps(std::move(ops),QStringLiteral("推移插入"),&seq);
    }
    if (!overwrite && asset && asset->kind == manduo::project::MediaKind::Video && asset->hasAudio) {
        for (const auto& track : seq.audioTracks) {
            if (audioTarget!=seq.audioTracks.end() && !track.target) continue;
            if (track.locked || manduo::hasCollision(track, timeline)) continue;
            const auto group = newClipId("link");
            return place({manduo::InsertClip{dest->trackId,clipId,assetId,timeline,srcStart,srcEnd,group},
                              manduo::InsertClip{track.trackId,newClipId("ins-a"),assetId,timeline,srcStart,srcEnd,group}},
                             tr("已插入画面和原声"));
        }
        refresh(QStringLiteral("没有可用的音轨，请添加音轨或清空目标区间"));
        return false;
    }
    if (overwrite) {
        return place({manduo::OverwriteClip{dest->trackId, clipId, assetId, timeline, srcStart, srcEnd, std::nullopt,
                          false,asset && asset->kind==manduo::project::MediaKind::Video && asset->hasAudio}},
                         tr("已覆盖选区"));
    }
    return place({manduo::InsertClip{dest->trackId, clipId, assetId, timeline, srcStart, srcEnd, std::nullopt}},
                     tr("已插入素材"));
}



bool Backend::insertFromMarks() { return placeFromMarks(false); }
bool Backend::appendFromMarks() { return placeFromMarks(false,false,false,true); }
bool Backend::overwriteFromMarks() { return placeFromMarks(true); }

bool Backend::replaceSelected(const QString& component) {
    if (variable_ && pts_.empty()) {
        refresh(QStringLiteral("等待素材画面索引完成后重试"));
        return false;
    }
    if (!session_) return false;
    if (markOut_ <= markIn_) {
        refresh(tr("请先在素材监视器标记入点和出点"));
        return false;
    }
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) {
        refresh(tr("请先选择要换条的片段"));
        return false;
    }
    std::string assetId = selectedAssetId_.toStdString();
    if (assetId.empty()) {
        refresh(tr("请先选择替换素材"));
        return false;
    }
    const auto needed=target->speed ? manduo::ticksToProjectFrame(target->sourceEnd.pts-target->sourceStart.pts,
        target->sourceStart.timeBase,seq.frameRate) : target->timeline.duration();
    const auto replacement=session_->store().getAsset(assetId);
    if ((!replacement || replacement->kind!=manduo::project::MediaKind::Image) && (markOut_ - markIn_) * seq.frameRate.toDouble() + 1e-9 < needed * sourceFps()) {
        refresh(tr("替换素材选区过短，请重新标记入点和出点"));
        return false;
    }
    const auto srcStart = sourceBoundary(markIn_,false);
    const auto srcEnd = sourceAtFrame(srcStart,needed,seq.frameRate);
    const auto mode=component.isEmpty() ?
        (manduo::findTrack(seq,target->trackId)->kind==manduo::TrackKind::Video?"video":"audio"):component.toStdString();
    if (!replacement || (mode!="audio" && replacement->kind==manduo::project::MediaKind::Audio) ||
        (mode!="video" && replacement->kind!=manduo::project::MediaKind::Audio && !replacement->hasAudio)) {
        refresh(tr("原素材缺少所选画面或声音"));return false;
    }
    std::vector<manduo::Command> ops{manduo::ReplaceClip{target->clipId,assetId,srcStart,srcEnd,mode}};
    if (mode=="av" || mode=="audio") {
        const auto route=sourceRoute(assetId);
        auto owner=target->clipId;
        auto params=target->audio;
        const bool video=manduo::findTrack(seq,target->trackId)->kind==manduo::TrackKind::Video;
        if (video && !target->linkGroupId && mode=="audio") owner+="-source-audio";
        if (target->linkGroupId) for (const auto& track:seq.audioTracks) for (const auto& c:track.clips)
            if (c.linkGroupId==target->linkGroupId) {owner=c.clipId;params=c.audio;}
        if (params.audioStreamIndex!=route.audioStreamIndex || params.channel!=route.channel) {
            params.audioStreamIndex=route.audioStreamIndex;
            params.channel=route.channel;
            ops.emplace_back(manduo::SetAudioParams{owner,params});
        }
    }
    return commitOps(std::move(ops),tr("换条"),&seq);
}

int Backend::visualFrame() const {
    if (!session_) return 0;
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    auto* c=resolveTargetClip(seq);
    if (!c) return 0;
    const int64_t rel = std::clamp<int64_t>(playhead_ - c->timeline.begin, 0, std::max<int64_t>(0, c->timeline.duration() - 1));
    if (c->speed && !c->speed->keys.empty()) {
        const double u0 = manduo::ticksToProjectFrameDouble(c->sourceStart.pts, c->sourceStart.timeBase, seq.frameRate);
        const double u1 = manduo::ticksToProjectFrameDouble(c->sourceEnd.pts, c->sourceEnd.timeBase, seq.frameRate);
        manduo::SpeedMap sm(c->speed, u0, u1);
        return int(std::llround(sm.sourceAtTimeline(double(rel))));
    }
    return int(manduo::ticksToProjectFrame(c->sourceStart.pts, c->sourceStart.timeBase, seq.frameRate) + rel);
}

QString Backend::importColorCube(const QString& path) {
    auto file=path;
#ifdef Q_OS_WIN
    if (file.trimmed().isEmpty()) {
        wchar_t buffer[32768]{};
        OPENFILENAMEW ofn{};
        ofn.lStructSize=sizeof(ofn);
        ofn.lpstrFile=buffer;ofn.nMaxFile=32768;
        ofn.lpstrTitle=L"导入 3D LUT";
        ofn.lpstrFilter=L"3D LUT\0*.cube\0\0";
        ofn.Flags=OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR;
        if (auto* w=QGuiApplication::focusWindow()) ofn.hwndOwner=reinterpret_cast<HWND>(w->winId());
        if (!GetOpenFileNameW(&ofn)) return {};
        file=QString::fromWCharArray(buffer);
    }
#endif
    try {
        const auto fx=manduo::project::importCube(manduo::pathFromUtf8(file.toStdString()));
        return QString::fromStdString(nlohmann::json{{"cube",fx.cube},{"cubeSha",fx.cubeSha}}.dump());
    } catch (const std::exception& e) {refresh(QString::fromUtf8(e.what()));return {};}
}

QString Backend::sampleProgramColor(double x,double y) const {
    if (programFrame_.isNull() || !(x>=0 && x<=1 && y>=0 && y<=1)) return {};
    const int w=programFrame_.width(),h=programFrame_.height();
    return programFrame_.pixelColor(std::min(w-1,int(x*w)),std::min(h-1,int(y*h))).name();
}

bool Backend::saveLayer(const QString& clipId,const QString& json,int rev,bool preview,int selected) {
    if (!session_) return false;
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    if (seq.revision!=rev || (!clipId.isEmpty() && clipId!=selectedClipId_)) {
        refresh("工程或所选片段已改变，请重新打开画面编辑");return false;
    }
    try {
        const auto doc=nlohmann::json::parse(json.toStdString());
        std::vector<manduo::Command> ops;
        QString focusTrack;
        if (clipId.isEmpty()) {
            auto layers=doc.get<std::vector<manduo::Adjustment>>();
            for (auto& a:layers) {
                if (a.id.empty()) a.id="adjust-"+QUuid::createUuid().toString(QUuid::Id128).toStdString();
                if (a.trackId.empty()) {
                    a.trackId="V-"+a.id;
                    ops.emplace_back(manduo::AddTrack{a.trackId,manduo::TrackKind::Video,-1});
                    ops.emplace_back(manduo::EditTrack{a.trackId,"rename","调整图层"});
                }
                if (!manduo::project::Cube{}.parse(a.transform.effects)) {refresh("请重新选择有效的 3D LUT");return false;}
            }
            if (selected>=0 && size_t(selected)<layers.size()) focusTrack=QString::fromStdString(layers[selected].trackId);
            ops.emplace_back(manduo::SetAdjustments{layers});
        } else {
            auto t=doc.get<manduo::Transform>();
            if (!manduo::project::Cube{}.parse(t.effects)) {refresh("请重新选择有效的 3D LUT");return false;}
            ops.emplace_back(manduo::SetTransform{clipId.toStdString(),t});
        }
        if (!preview) {
            const auto ok=commitOps(std::move(ops),"画面与调整图层",&seq);
            if (ok && !focusTrack.isEmpty()) emit adjustmentSelected(focusTrack);
            return ok;
        }
#ifdef MANDUO_HAS_MEDIA
        if (!media_) return false;
        auto trial=manduo::applyBatch(seq,ops);
        if (!trial.ok) {refresh(QString::fromStdString(trial.error.message));return false;}
        ensureProgramGraph();
        if (!media_->buildGraph(store.expandSequence(trial.sequence))) {rebuildEngine();refresh("无法预览，请检查画面参数和 LUT");return false;}
        pullFrames();
        return true;
#else
        return false;
#endif
    } catch (...) {refresh("请检查控制点、区间和校色参数");return false;}
}

QString Backend::visualDraft() const {
    if (!session_) return "{}";
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    auto* c=resolveTargetClip(seq);
    if (!c) return "{}";
    auto t=manduo::toJson(c->transform);
    auto k=manduo::motionAt(c->transform,visualFrame());
    t.update(nlohmann::json(k));
    return QString::fromStdString(t.dump());
}

QImage Backend::transformLayer(const QString& name) const {
    if (name=="subject") return transformSubject_;
    if (name=="below") return transformBelow_;
    if (name=="above") return transformAbove_;
    return {};
}

int Backend::prepareTransformPreview(bool active,int viewportPixels) {
    transformPixels_=viewportPixels;
    ++transformToken_;
    transformWanted_=active;
    transformSubject_={};
    transformBelow_={};
    transformAbove_={};
    if (active && !transformRunning_) startTransformPreview();
    return transformToken_;
}

void Backend::startTransformPreview() {
#ifdef MANDUO_HAS_MEDIA
    if (!transformWanted_ || !scrubGraph_ || selectedClipId_.isEmpty() || playing_) return;
    const auto graph=scrubGraph_;
    const int frame=playhead_, token=transformToken_, rev=revision();
    const auto id=selectedClipId_;
    using Layers=manduo::media::TransformLayers;
    auto* task=new QFutureWatcher<Layers>(this);
    transformRunning_=true;
    connect(task,&QFutureWatcher<Layers>::finished,this,[=,this] {
        task->deleteLater();
        transformRunning_=false;
        if (transformToken_!=token) {
            startTransformPreview(); // Coalesce scrubbing into the latest paused frame.
            return;
        }
        if (graph!=scrubGraph_ || playing_ || id!=selectedClipId_ || frame!=playhead_ || rev!=revision()) return;
        auto layers=task->future().takeResult();
        if (layers.subject.isNull()) {
            qWarning()<<"[transform] no preview layer at frame"<<frame;
            return;
        }
        transformBelow_=std::move(layers.below);
        transformSubject_=std::move(layers.subject);
        transformAbove_=std::move(layers.above);
        emit transformPreviewReady(token,!transformAbove_.isNull());
    });
    task->setFuture(QtConcurrent::run([graph,frame,id,pixels=transformPixels_] {
        try {
            Layers layers;
            if (layers.prepare(graph->sequence,graph->paths,frame,id.toStdString(),pixels)) return layers;
        } catch (const std::exception& e) {
            qWarning()<<"[transform] layer preparation failed"<<e.what();
        }
        return Layers{};
    }));
#endif
}

bool Backend::setVisual(const QString& json,bool preview,bool monitorGesture) {
    if (!session_) return false;
    try {
        auto& store=session_->store();
        auto seq=store.loadSequence(store.sequenceIds().front());
        auto* c=resolveTargetClip(seq);
        if (!c) return false;
        const auto t=nlohmann::json::parse(json.toStdString()).get<manduo::Transform>();
        if (preview) {
#ifdef MANDUO_HAS_MEDIA
            if (!media_) return false;
            if (playing_) pause();
            auto batch=manduo::EditBatch{};
            batch.sequenceId=seq.sequenceId;
            batch.projectId=session_->projectId();
            batch.expectedRevision=seq.revision;
            batch.requestId=newClipId("previewVisual");
            batch.operations.emplace_back(manduo::SetTransform{c->clipId,t});
            auto result=store.preview(batch);
            if (!result.ok) {refresh("请检查裁切范围、关键帧和画面参数");return false;}
            ensureProgramGraph();
            manduo::findClip(seq,c->clipId)->transform=t;
            if (!media_->buildGraph(store.expandSequence(seq))) {rebuildEngine();return false;}
            pullFrames();
            return true;
#else
            return false;
#endif
        }
        if (monitorGesture && (playing_ || c->clipId!=selectedClipId_.toStdString() ||
            seq.revision!=revision())) return false;
        return commitOps({manduo::SetTransform{c->clipId,t}},"Visual",monitorGesture ? &seq : nullptr);
    } catch (...) {refresh("请检查画面参数");return false;}
}


static nlohmann::json buildSpeedDraftJson(const manduo::Clip& clip, const manduo::Sequence& seq,
                                          const QString& clipName, double sourceFps,
                                          const std::optional<manduo::SpeedCurve>& overrideCurve = std::nullopt) {
    const double u0 = manduo::ticksToProjectFrameDouble(clip.sourceStart.pts, clip.sourceStart.timeBase, seq.frameRate);
    const double u1 = manduo::ticksToProjectFrameDouble(clip.sourceEnd.pts, clip.sourceEnd.timeBase, seq.frameRate);
    const auto& activeCurve = overrideCurve.has_value() ? overrideCurve : clip.speed;
    manduo::SpeedMap sm(activeCurve, u0, u1);
    const double origDur = std::max(1.0, u1 - u0);
    const double curDur = (activeCurve && !activeCurve->keys.empty()) ? sm.totalTimelineFrames() : double(clip.timeline.duration());

    nlohmann::json keysArr = nlohmann::json::array();
    if (activeCurve) {
        for (const auto& k : activeCurve->keys) {
            keysArr.push_back({
                {"source", k.source},
                {"timeline", sm.timelineAtSource(k.source)},
                {"speed", k.speed},
                {"preset", k.preset},
                {"lastPreset", k.lastPreset.empty() ? "linear" : k.lastPreset},
                {"outHandle", {{"du", k.outHandle.du}, {"dv", k.outHandle.dv}}},
                {"inHandle", {{"du", k.inHandle.du}, {"dv", k.inHandle.dv}}},
                {"holdFrames", k.holdFrames}
            });
        }
    }

    nlohmann::json samplesArr = nlohmann::json::array();
    const int nSamples = 96;
    const double spanT = std::max(1.0, curDur);
    for (int i = 0; i <= nSamples; ++i) {
        const double t = spanT * double(i) / double(nSamples);
        const double u = sm.sourceAtTimeline(t);
        const double v = sm.speedAtTimeline(t);
        samplesArr.push_back({{"t", t}, {"u", u}, {"v", v}});
    }

    return {
        {"clipId", clip.clipId},
        {"clipName", clipName.toStdString()},
        {"trackId", clip.trackId},
        {"sourceStartFrame", u0},
        {"sourceEndFrame", u1},
        {"timelineBegin", clip.timeline.begin},
        {"timelineEnd", clip.timeline.end},
        {"originalDurationFrames", origDur},
        {"currentDurationFrames", curDur},
        {"projectFps", seq.frameRate.toDouble()},
        {"sourceFps", sourceFps},
        {"durationMode", activeCurve ? activeCurve->durationMode : std::string{"ripple"}},
        {"preservePitch", activeCurve ? activeCurve->preservePitch : true},
        {"hasSpeed", bool(activeCurve && !activeCurve->keys.empty())},
        {"keys", keysArr},
        {"samples", samplesArr}
    };
}

double Backend::sourceFpsForClip(const QString& clipId) const {
    if (!session_) return 0.0;
    const auto& seq = viewSequence();
    const manduo::Clip* c = clipId.isEmpty() ? resolveTargetClip(const_cast<manduo::Sequence&>(seq))
                                               : manduo::findClip(seq, clipId.toStdString());
    if (!c) return 0.0;
    auto it = sourceFpsCache_.find(c->assetVersionId);
    if (it != sourceFpsCache_.end()) return it->second;
    double fps = 0.0;
    if (const auto rec = session_->store().getAsset(c->assetVersionId)) {
        if (rec->originalPath && !rec->originalPath->empty()) {
            try {
                const auto info = manduo::media::probeLocal(std::filesystem::path(QString::fromStdString(*rec->originalPath).toStdWString()));
                if (info.fps.num > 0 && info.fps.den > 0) fps = info.fps.toDouble();
            } catch (...) {}
        }
    }
    sourceFpsCache_[c->assetVersionId] = fps;
    return fps;
}

QString Backend::speedCurveDraft(const QString& clipId) const {
    if (!session_) return "{}";
    auto& store = session_->store();
    auto seq = store.loadSequence(store.sequenceIds().front());
    const manduo::Clip* c = clipId.isEmpty() ? resolveTargetClip(seq) : manduo::findClip(seq, clipId.toStdString());
    if (!c) return "{}";
    const QString name = assetDisplayName(QString::fromStdString(c->assetVersionId));
    const double sfps = sourceFpsForClip(QString::fromStdString(c->clipId));
    return QString::fromStdString(buildSpeedDraftJson(*c, seq, name, sfps).dump());
}

double Backend::speedTimelineToSource(const QString& clipId, double relTimelineFrame) const {
    if (!session_) return 0.0;
    auto& store = session_->store();
    auto seq = store.loadSequence(store.sequenceIds().front());
    const manduo::Clip* c = clipId.isEmpty() ? resolveTargetClip(seq) : manduo::findClip(seq, clipId.toStdString());
    if (!c) return 0.0;
    const double u0 = manduo::ticksToProjectFrameDouble(c->sourceStart.pts, c->sourceStart.timeBase, seq.frameRate);
    const double u1 = manduo::ticksToProjectFrameDouble(c->sourceEnd.pts, c->sourceEnd.timeBase, seq.frameRate);
    manduo::SpeedMap sm(c->speed, u0, u1);
    return sm.sourceAtTimeline(relTimelineFrame);
}

bool Backend::setSpeedCurve(const QString& clipId, const QString& curveJson, bool preview) {
    if (!session_) return false;
    try {
        auto& store = session_->store();
        auto seq = store.loadSequence(store.sequenceIds().front());
        const manduo::Clip* c = clipId.isEmpty() ? resolveTargetClip(seq) : manduo::findClip(seq, clipId.toStdString());
        if (!c) return false;
        const std::string cid = c->clipId;

        std::optional<manduo::SpeedCurve> curve;
        std::string mode = "ripple";
        const auto trimmed = curveJson.trimmed();
        if (!trimmed.isEmpty() && trimmed != "null" && trimmed != "{}") {
            const auto j = nlohmann::json::parse(trimmed.toStdString());
            if (j.is_object() && j.contains("keys") && j["keys"].is_array() && !j["keys"].empty()) {
                curve = j.get<manduo::SpeedCurve>();
                mode = curve->durationMode;
            } else if (j.is_object() && j.contains("durationMode")) {
                mode = j.value("durationMode", std::string{"ripple"});
            }
        }

        manduo::SetSpeedCurve cmd{cid, curve, mode};
        if (preview) {
            auto applied = manduo::applyCommand(seq, cmd, 0);
            if (!applied.ok) {
                if (!applied.error.message.empty()) refresh(QString::fromStdString(applied.error.message));
                return false;
            }
            const auto* updatedClip = manduo::findClip(applied.sequence, cid);
            if (updatedClip) {
                const QString name = assetDisplayName(QString::fromStdString(updatedClip->assetVersionId));
                const double sfps = sourceFpsForClip(QString::fromStdString(cid));
                emit speedDraftChanged(QString::fromStdString(cid),
                                       QString::fromStdString(buildSpeedDraftJson(*updatedClip, applied.sequence, name, sfps).dump()));
            }
#ifdef MANDUO_HAS_MEDIA
            if (media_) {
                if (playing_) pause();
                ensureProgramGraph();
                if (media_->buildGraph(store.expandSequence(applied.sequence))) pullFrames();
            }
#endif
            return true;
        }

        const bool ok = commitOps({cmd}, "SpeedCurve");
        if (ok) {
            emit speedDraftChanged(QString::fromStdString(cid), speedCurveDraft(QString::fromStdString(cid)));
        }
        return ok;
    } catch (const std::exception& ex) {
        refresh(QString::fromUtf8(ex.what()));
        return false;
    } catch (...) {
        refresh("请检查速度曲线参数");
        return false;
    }
}

bool Backend::applySlowMoTemplate(const QString& clipId, const QString& templateKind, const QString& durationMode) {
    if (!session_) return false;
    auto& store = session_->store();
    auto seq = store.loadSequence(store.sequenceIds().front());
    const manduo::Clip* c = clipId.isEmpty() ? resolveTargetClip(seq) : manduo::findClip(seq, clipId.toStdString());
    if (!c) return false;
    const double u0 = manduo::ticksToProjectFrameDouble(c->sourceStart.pts, c->sourceStart.timeBase, seq.frameRate);
    const double u1 = manduo::ticksToProjectFrameDouble(c->sourceEnd.pts, c->sourceEnd.timeBase, seq.frameRate);
    const double pfps = seq.frameRate.toDouble();
    const double sfps = sourceFpsForClip(QString::fromStdString(c->clipId));
    const double slowSpeed = (sfps > pfps + 0.5) ? std::clamp(pfps / sfps, 0.05, 1.0) : 0.5;
    const std::string mode = !durationMode.isEmpty()
                                 ? durationMode.toStdString()
                                 : (c->speed ? c->speed->durationMode : std::string{"ripple"});
    const auto curve = manduo::makeSlowMoTemplate(u0, u1, slowSpeed, templateKind.toStdString(), mode);
    return setSpeedCurve(QString::fromStdString(c->clipId), QString::fromStdString(nlohmann::json(curve).dump()), false);
}

bool Backend::restoreSpeedPreset(const QString& clipId, int segmentIndex) {
    if (!session_ || segmentIndex < 0) return false;
    auto& store = session_->store();
    auto seq = store.loadSequence(store.sequenceIds().front());
    const manduo::Clip* c = clipId.isEmpty() ? resolveTargetClip(seq) : manduo::findClip(seq, clipId.toStdString());
    if (!c || !c->speed) return false;
    auto curve = *c->speed;
    if (!manduo::restoreSegmentPreset(curve, static_cast<size_t>(segmentIndex))) return false;
    return setSpeedCurve(QString::fromStdString(c->clipId), QString::fromStdString(nlohmann::json(curve).dump()), false);
}

bool Backend::addSpeedKeyAtPlayhead(const QString& clipId) {
    if (!session_) return false;
    auto& store = session_->store();
    auto seq = store.loadSequence(store.sequenceIds().front());
    const manduo::Clip* c = clipId.isEmpty() ? resolveTargetClip(seq) : manduo::findClip(seq, clipId.toStdString());
    if (!c) return false;
    const int64_t rel = playhead_ - c->timeline.begin;
    if (rel < 0 || rel >= c->timeline.duration()) {
        refresh("请将播放头移至所选片段内再添加速度关键帧");
        return false;
    }
    const double u0 = manduo::ticksToProjectFrameDouble(c->sourceStart.pts, c->sourceStart.timeBase, seq.frameRate);
    const double u1 = manduo::ticksToProjectFrameDouble(c->sourceEnd.pts, c->sourceEnd.timeBase, seq.frameRate);
    manduo::SpeedMap sm(c->speed, u0, u1);
    const double uAt = sm.sourceAtTimeline(double(rel));
    const double vAt = sm.speedAtSource(uAt);

    manduo::SpeedCurve curve = c->speed ? *c->speed : manduo::SpeedCurve{};
    for (const auto& existing : curve.keys) {
        if (std::abs(existing.source - uAt) < 0.25) return true; // already have a key here
    }
    manduo::SpeedKey nk;
    nk.source = uAt;
    nk.speed = std::clamp(vAt, manduo::kMinAllowedSpeed, manduo::kMaxAllowedSpeed);
    nk.preset = "easeInOut";
    nk.lastPreset = "easeInOut";
    auto pos = std::lower_bound(curve.keys.begin(), curve.keys.end(), uAt,
                                [](const manduo::SpeedKey& k, double val) { return k.source < val; });
    const size_t insertedIdx = static_cast<size_t>(std::distance(curve.keys.begin(), pos));
    curve.keys.insert(pos, nk);
    if (insertedIdx > 0 && curve.keys[insertedIdx - 1].preset != "custom") {
        manduo::applySegmentPreset(curve, insertedIdx - 1, curve.keys[insertedIdx - 1].preset);
    }
    if (insertedIdx + 1 < curve.keys.size() && curve.keys[insertedIdx].preset != "custom") {
        manduo::applySegmentPreset(curve, insertedIdx, curve.keys[insertedIdx].preset);
    }
    return setSpeedCurve(QString::fromStdString(c->clipId), QString::fromStdString(nlohmann::json(curve).dump()), false);
}

void Backend::openCurveWindow(const QString& tab) {
    emit curveWindowRequested(tab.isEmpty() ? QStringLiteral("speed") : tab);
}

bool Backend::setClipTransform(double scale, double rotationDeg, double x, double y) {
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) {
        refresh(tr("请先选择视频片段"));
        return false;
    }
    auto t=target->transform;
    t.scale=scale;t.rotationDeg=rotationDeg;t.x=x;t.y=y;
    return commitOps({manduo::SetTransform{target->clipId,t}}, "Transform");
}

// Dialogue is the occupied time of the chosen track. Preview and commit
// share the frozen revision. Never erase a manually authored envelope.
#include "BackendMixer.inc"

#include "BackendGainKeys.inc"

void Backend::previewTimelineGain(const QString& clipId, double gainDb) {
#ifdef MANDUO_HAS_MEDIA
    if (playing_ && activeMonitor_ == "program" && listener_)
        listener_->setListenClipGain(clipId.toStdString(), gainDb);
#else
    Q_UNUSED(clipId);
    Q_UNUSED(gainDb);
#endif
}

bool Backend::setTimelineGain(const QString& clipId, double gainDb, int expectedRevision) {
    if (!session_ || !std::isfinite(gainDb) || gainDb < -96 || gainDb > 24) return false;
    const auto& seq = viewSequence();
    if (seq.revision != expectedRevision) return false;
    const auto* clip = manduo::findClip(seq, clipId.toStdString());
    const auto* track = clip ? manduo::findTrack(seq, clip->trackId) : nullptr;
    if (!track || track->kind != manduo::TrackKind::Audio || track->locked || clip->audio.gainDb == gainDb)
        return false;
    auto audio = clip->audio;
    audio.gainDb = gainDb;
    const bool live = playing_;
    if (!commitOps({manduo::SetAudioParams{clip->clipId, audio}}, QStringLiteral("片段音量"), &seq, live))
        return false;
#ifdef MANDUO_HAS_MEDIA
    if (live) {
        programGainEdits_[clipId.toStdString()] = gainDb;
        previewTimelineGain(clipId, gainDb);
    }
#endif
    return true;
}

bool Backend::setClipGain(double gainDb) {
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) {
        refresh(tr("请先选择音频片段"));
        return false;
    }
    auto audio = target->audio;
    audio.gainDb = gainDb;
    audio.muted = gainDb<=-60.;
    return commitOps({manduo::SetAudioParams{target->clipId, audio}}, "Gain");
}

QVariantMap Backend::timelineTrackFlags() const {
    QVariantMap flags;
    if (!session_ || session_->store().sequenceIds().empty()) return flags;
    const auto& seq=viewSequence();
    for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks})
        for (const auto& track:*tracks)
            flags.insert(QString::fromStdString(track.trackId),
                         QVariantMap{{"muted",track.muted},{"solo",track.solo},{"hidden",track.hidden}});
    return flags;
}

bool Backend::setTrackFlags(const QStringList& trackIds,const QString& field,bool value,int expectedRevision) {
    if (!session_ || trackIds.isEmpty() || revision()!=expectedRevision ||
        session_->store().sequenceIds().empty()) return false;
    if (field!="muted" && field!="solo" && field!="hidden") return false;
    const auto& seq=viewSequence();
    if (seq.revision!=expectedRevision) return false;
    std::vector<manduo::Command> ops;
    QSet<QString> seen;
    for (const auto& key:trackIds) {
        if (seen.contains(key)) continue;
        seen.insert(key);
        const auto* t=manduo::findTrack(seq,key.toStdString());
        if (!t || (field=="hidden")!=(t->kind==manduo::TrackKind::Video)) return false;
        const bool current=field=="muted"?t->muted:field=="solo"?t->solo:t->hidden;
        if (current==value) continue;
        if (field=="muted") ops.emplace_back(manduo::SetTrackMute{t->trackId,value});
        else ops.emplace_back(manduo::EditTrack{t->trackId,field.toStdString(),value?"1":"0"});
    }
    if (ops.empty()) return true;
    const auto label=field=="muted"?tr("轨道静音"):field=="solo"?tr("轨道独听"):tr("轨道可见性");
    return commitOps(std::move(ops),label,&seq);
}

bool Backend::editTrack(const QString& id,const QString& op,const QString& value) {
    return commitOps({manduo::EditTrack{id.toStdString(),op.toStdString(),value.trimmed().toStdString()}},QStringLiteral("轨道"));
}

bool Backend::setTrackLocked(const QString& trackId, bool locked) {
    return commitOps({manduo::SetTrackLock{trackId.toStdString(), locked}}, locked ? "Lock track" : "Unlock track");
}

bool Backend::setTrackMuted(const QString& trackId, bool muted) {
    return commitOps({manduo::SetTrackMute{trackId.toStdString(), muted}}, muted ? "Mute track" : "Unmute track");
}

bool Backend::seedDragFixture(int total) {
    if (!session_ || total<4 || total>1000) return false;
    auto& store=session_->store();
    const auto seq=store.loadSequence(store.sequenceIds().front());
    std::vector<manduo::Command> ops;
    for (int i=int(seq.audioTracks.size());i<6;++i)
        ops.emplace_back(manduo::AddTrack{"A"+std::to_string(i+1),manduo::TrackKind::Audio,-1});
    for (int i=0;i<total-3;++i) {
        const int start=600+(i/5)*30;
        ops.emplace_back(manduo::InsertClip{"A"+std::to_string(2+i%5),"bench-"+std::to_string(i),
            selectedAssetId_.toStdString(),{start,start+24},{0,{1,48000}},{48000,{1,48000}},{}});
    }
    return commitOps(std::move(ops),"Drag fixture",&seq);
}

bool Backend::seedTestTimeline() {
    if (!session_) return false;
    auto& store = session_->store();
    manduo::project::AssetVersionRecord asset;
    asset.assetVersionId = "av-1";
    asset.alias = "fixture";
    asset.mediaObjectId = "media-av-1";
    asset.sha256 = std::string(64, 'a');
    asset.byteSize = 1;
    store.upsertAsset(asset);
    auto seq = store.loadSequence(store.sequenceIds().front());
    std::vector<manduo::Command> ops;
    auto mk = [&](const char* id, int64_t b, int64_t e) {
        manduo::InsertClip c;
        c.clipId = id;
        c.trackId = seq.videoTracks.empty() ? "V1" : seq.videoTracks.front().trackId;
        c.assetVersionId = "av-1";
        c.timeline = {b, e};
        c.sourceStart = sourceFromFrames(b, seq.frameRate);
        c.sourceEnd = sourceFromFrames(e, seq.frameRate);
        ops.push_back(c);
    };
    mk("c1", 0, 10);
    mk("c2", 10, 20);
    mk("c3", 20, 30);
    if (!commitOps(std::move(ops), "Seed")) return false;
    selectedClipId_ = "c2";
    selectedAssetId_ = "av-1";
    emit selectionChanged();
    return true;
}

QVariant Backend::layoutValue(const QString& key, const QVariant& fallback) const {
    // Deletion must follow this window's switch, even if a second editor
    // changes the persisted default while this timeline stays open.
    if (key=="rippleTrim" && rippleTrimMode_) return *rippleTrimMode_;
    auto settings = appSettings();
    const auto value=settings.value(QStringLiteral("layout/") + key, fallback);
    if (key=="rippleTrim") {
        // Windows can persist false as a nonempty string, which is truthy in QML.
        rippleTrimMode_=value.toBool();
        return *rippleTrimMode_;
    }
    return value;
}

void Backend::setLayoutValue(const QString& key, const QVariant& value) {
    if (key=="rippleTrim") rippleTrimMode_=value.toBool();
    auto settings = appSettings();
    settings.setValue(QStringLiteral("layout/") + key, value);
}

bool Backend::saveAs(const QString& path) {
    if (!session_) return false;
    try {
        session_->store().saveAs(std::filesystem::path(path.toStdWString()));
        refresh("Saved a copy to " + path + " (original left in place)");
        return true;
    } catch (const std::exception& ex) {
        refresh(QString::fromUtf8(ex.what()));
        return false;
    }
}

static QString repoFileIfExists(const QString& relative) {
    const QByteArray env = qgetenv("MANDUO_REPO");
    QStringList roots;
    if (!env.isEmpty()) roots << QString::fromLocal8Bit(env);
    QDir dir(QCoreApplication::applicationDirPath());
    for (int i = 0; i < 8; ++i) {
        roots << dir.absolutePath();
        if (!dir.cdUp()) break;
    }
    for (const auto& root : roots) {
        const QString path = QDir(root).filePath(relative);
        if (QFileInfo::exists(path)) return path;
    }
    return {};
}

static QString firstExisting(const QStringList& paths) {
    for (const auto& p : paths) {
        if (!p.isEmpty() && QFileInfo::exists(p)) return p;
    }
    return {};
}

void Backend::loadActionCatalog() {
    const QStringList candidates = {
        QCoreApplication::applicationDirPath() + "/actions.json",
        repoFileIfExists(QStringLiteral("src/ui/shared/actions.json")),
        QDir(QCoreApplication::applicationDirPath() + "/../../src/ui/shared").absoluteFilePath("actions.json")
    };
    const QString path = firstExisting(candidates);
    if (!path.isEmpty()) {
        QFile f(path);
        if (f.open(QIODevice::ReadOnly)) {
            auto catalog=QJsonDocument::fromJson(f.readAll()).object();
            auto actions=catalog["actions"].toArray();
            auto settings=appSettings();
            // An existing user binding takes precedence over shortcuts added on upgrade.
            // Only filter the in-memory defaults, so resetting restores the full catalog.
            QSet<QString> assigned;
            for (int i=0;i<actions.size();++i) {
                auto item=actions[i].toObject();
                const auto key="shortcuts/"+item["id"].toString();
                if (settings.contains(key)) {
                    const auto custom=settings.value(key).toStringList();
                    for (const auto& binding:custom) assigned.insert(binding);
                    item["sequences"]=QJsonArray::fromStringList(custom);
                    actions[i]=item;
                }
            }
            for (int i=0;!assigned.isEmpty() && i<actions.size();++i) {
                auto item=actions[i].toObject();
                if (settings.contains("shortcuts/"+item["id"].toString())) continue;
                auto keys=item["sequences"].toArray();
                for (auto j=keys.size(); j>0; --j) {
                    const auto key=QKeySequence::fromString(keys.at(j-1).toString(),QKeySequence::PortableText);
                    if (assigned.contains(key.toString(QKeySequence::PortableText))) keys.removeAt(j-1);
                }
                item["sequences"]=keys;
                actions[i]=item;
            }
            catalog["actions"]=actions;
            const auto next=QString::fromUtf8(QJsonDocument(catalog).toJson(QJsonDocument::Compact));
            if (next!=actionsJson_) {
                actionsJson_=next;
                emit actionsChanged();
            }
            return;
        }
    }
    actionsJson_ = QStringLiteral("{\"schemaVersion\":1,\"actions\":[]}");
}

QString Backend::changeShortcut(const QString& id,int slot,const QString& text) {
    auto settings=appSettings();
    if (id.isEmpty() && slot==-1) {
        settings.remove("shortcuts");
    } else {
        auto actions=QJsonDocument::fromJson(actionsJson_.toUtf8()).object()["actions"].toArray();
        auto parse=[](QString value) {
            value=value.trimmed();
            if (value.endsWith("Del",Qt::CaseInsensitive)) value.chop(3),value+="Delete";
            return QKeySequence::fromString(value,QKeySequence::PortableText);
        };
        auto seq=parse(text);
        const auto normalized=seq.toString(QKeySequence::PortableText);
        if (!text.trimmed().isEmpty() && (seq.count()!=1 || normalized.isEmpty() || seq[0].key()==Qt::Key_unknown))
            return tr("请输入一个有效组合键");
        if (QStringList{"Esc","Alt+F4","F11","Tab","Alt+Tab","Return","Enter","Ctrl+Alt+Delete"}.contains(normalized))
            return tr("此键由系统或窗口保留");
        QStringList own;
        bool found=false;
        for (const auto& value:actions) {
            auto item=value.toObject();
            const bool current=item["id"].toString()==id;
            auto keys=item["sequences"].toArray();
            if (current) found=true;
            for (int i=0;i<keys.size();++i) {
                auto key=keys[i].toString();
                if (current) own.append(key);
                if (!normalized.isEmpty() && (!current || i!=slot) && parse(key)==seq)
                    return tr("该按键已用于「%1」").arg(item["label"].toString());
            }
        }
        if (!found || slot<0 || slot>own.size()) return tr("请重新选择操作");
        if (normalized.isEmpty()) { if (slot<own.size()) own.removeAt(slot); }
        else if (slot==own.size()) own.append(normalized);
        else own[slot]=normalized;
        settings.setValue("shortcuts/"+id,own);
    }
    settings.sync();
    if (settings.status()!=QSettings::NoError) return tr("无法写入快捷键设置");
    loadActionCatalog();
    return {};
}

QString Backend::actionsJson() const { return actionsJson_; }

bool Backend::uiAnimationsEnabled() const {
#ifdef _WIN32
    BOOL enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0))
        return enabled != FALSE;
#endif
    return true;
}

QString Backend::actionLabel(const QString& actionId) const {
    const auto doc = QJsonDocument::fromJson(actionsJson_.toUtf8());
    for (const auto& v : doc.object().value("actions").toArray()) {
        const auto o = v.toObject();
        if (o.value("id").toString() == actionId) return o.value("label").toString();
    }
    return actionId;
}

bool Backend::invokeAction(const QString& actionId) {
    const auto doc = QJsonDocument::fromJson(actionsJson_.toUtf8());
    QString command = actionId;
    for (const auto& v : doc.object().value("actions").toArray()) {
        const auto o = v.toObject();
        if (o.value("id").toString() == actionId) {
            command = o.value("command").toString();
            break;
        }
    }
    if (command == "fitProgramView") { emit fitProgramViewRequested(); return true; }
    if (command == "window.toggleFullscreen") { emit toggleFullscreenRequested(); return true; }
    if (command == "togglePlay") { togglePlay(); return true; }
    if (command == "pressJ") { pressJ(); return true; }
    if (command == "pressK") { pressK(); return true; }
    if (command == "pressL") { pressL(); return true; }
    if (command == "stepBack") { step(-1); return true; }
    if (command == "stepForward") { step(1); return true; }
    if (command == "setMarkIn") return activeMonitor_=="program" ? markProgram(false) : setMarkIn();
    if (command == "setMarkOut") return activeMonitor_=="program" ? markProgram(true) : setMarkOut();
    if (command == "splitAtPlayhead") return splitAtPlayhead();
    if (command == "undo") return undo();
    if (command == "redo") return redo();
    if (command == "deleteSelected") return deleteSelected();
    if (command == "rippleDeleteSelected") return rippleDeleteSelected();
    if (command.startsWith("selection.")) return selectionEdit(command.mid(10));
    if (command == "pushFromMarks") return placeFromMarks(false,true);
    if (command == "extractTimeline") return extractTimeline(false);
    if (command == "closeGap") return extractTimeline(true);
    if (command == "insertFromMarks") return insertFromMarks();
    if (command == "overwriteFromMarks") return overwriteFromMarks();
    if (command == "replaceSelected") return replaceSelected();
    if (command == "trimInToPlayhead") return trimInToPlayhead();
    if (command == "trimOutToPlayhead") return trimOutToPlayhead();
    if (command=="rollBack" || command=="rollForward") return precisionEdit("roll",command.endsWith("Back")?-1:1);
    if (command=="rippleBack" || command=="rippleForward") return precisionEdit("ripple",command.endsWith("Back")?-1:1);
    if (command.startsWith("timeline.")) {emit timelineCommand(command);return true;}
    if (command == "slipBack") return slipSelected(-1);
    if (command == "slipForward") return slipSelected(1);
    if (command == "slideBack") return slideSelected(-1);
    if (command == "slideForward") return slideSelected(1);
    if (command == "auditionSpeakers") {
        if (playing_) pause();
        togglePlay();
        if (!playing_) {
            refresh(QStringLiteral("请先选择可试听的素材或时间线片段"));
            return false;
        }
#ifdef MANDUO_HAS_MEDIA
        if (audioPreparation_ && audioPreparation_->requested) auditionPending_=true;
        else
#endif
            startAudition();
        return true;
    }
    if (command == "arrangeByShot") return arrangeByShot();
    if (command == "importPrompt") { emit importRequested(); return importPrompt(); }
    if (command == "importCanvasPrompt") return importCanvasPrompt();
    if (command == "syncCanvas") { syncCanvas(); return true; }
    if (command == "saveCanvas") { saveCanvas(); return true; }
    if (command == "unlinkSelected") return unlinkSelected();
    if (command == "addVideoTrack") return addVideoTrack();
    if (command == "addAudioTrack") return addAudioTrack();
    refresh("Unknown action " + actionId);
    return false;
}

static QJsonObject readSkinObjectFile(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const auto doc = QJsonDocument::fromJson(f.readAll());
    return doc.isObject() ? doc.object() : QJsonObject{};
}

QString Backend::bundledSkinPath() const {
    const QStringList candidates = {
        QCoreApplication::applicationDirPath() + "/skins/manduo-offline.v1.json",
        repoFileIfExists(QStringLiteral("src/ui/shared/skins/manduo-offline.v1.json")),
        QDir(QCoreApplication::applicationDirPath() + "/../../src/ui/shared/skins").absoluteFilePath("manduo-offline.v1.json")
    };
    QString best;
    int bestRev = -1;
    for (const auto& path : candidates) {
        if (!QFileInfo::exists(path)) continue;
        const int rev = readSkinObjectFile(path).value("revision").toInt(-1);
        if (best.isEmpty() || rev > bestRev) {
            best = path;
            bestRev = rev;
        }
    }
    return best;
}

static int mergeMissingSkinTokens(QJsonObject& tokens, const QJsonObject& bundledTokens) {
    int added = 0;
    for (auto it = bundledTokens.begin(); it != bundledTokens.end(); ++it) {
        const auto have = tokens.value(it.key()).toString();
        if (!have.isEmpty()) continue;
        if (!it.value().isString() || it.value().toString().isEmpty()) continue;
        tokens.insert(it.key(), it.value());
        ++added;
    }
    return added;
}

QString Backend::skinCachePath() const {
    const auto env = qEnvironmentVariable("MANDUO_SKIN_CACHE");
    if (!env.isEmpty()) return env;
    const auto root = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return root + "/skin/current.json";
}

static QString canonicalJson(const QJsonValue& value) {
    if (value.isObject()) {
        const auto obj = value.toObject();
        auto keys = obj.keys();
        keys.sort();
        QStringList parts;
        for (const auto& key : keys) parts += QStringLiteral("\"%1\":%2").arg(key, canonicalJson(obj.value(key)));
        return "{" + parts.join(",") + "}";
    }
    if (value.isArray()) {
        QStringList parts;
        for (const auto& v : value.toArray()) parts += canonicalJson(v);
        return "[" + parts.join(",") + "]";
    }
    if (value.isString()) {
        const auto encoded = QString::fromUtf8(QJsonDocument(QJsonArray{value.toString()}).toJson(QJsonDocument::Compact));
        // encoded is like ["text"] — strip brackets
        return encoded.mid(1, encoded.size() - 2);
    }
    if (value.isBool()) return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (value.isDouble()) {
        const double d = value.toDouble();
        if (d == static_cast<double>(value.toInt())) return QString::number(value.toInt());
        return QString::number(d, 'g', 17);
    }
    if (value.isNull()) return QStringLiteral("null");
    return QStringLiteral("null");
}

static QString skinDigestOf(const QJsonObject& obj) {
    auto copy = obj;
    copy.remove("digest");
    const auto canon = canonicalJson(copy);
    return QString::fromStdString("sha256:" + manduo::project::sha256Bytes(canon.toUtf8().toStdString()));
}

bool Backend::applySkinDocument(const QString& jsonText, bool writeCache) {
    const auto doc = QJsonDocument::fromJson(jsonText.toUtf8());
    if (!doc.isObject()) {
        refresh("Skin document is not a JSON object");
        return false;
    }
    auto obj = doc.object();
    if (!obj.contains("tokens") || !obj.value("tokens").isObject()) {
        refresh("Skin is missing tokens");
        return false;
    }
    const auto expected = skinDigestOf(obj);
    const auto got = obj.value("digest").toString();
    if (!got.isEmpty() && got != expected) {
        refresh("Skin digest mismatch");
        return false;
    }
    skinTokens_ = obj.value("tokens").toObject();
    skinId_ = obj.value("skinId").toString();
    if (got.isEmpty()) obj.insert("digest", expected);
    skinJson_ = QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    if (writeCache) {
        const auto cache = skinCachePath();
        QDir().mkpath(QFileInfo(cache).absolutePath());
        QSaveFile file(cache);
        const auto bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
        if (file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size()) file.commit();
    }
    updateDisplaySkin();
    emit skinChanged();
    return true;
}

void Backend::refreshHostSkin(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 64 * 1024) return;
    const auto doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) return;
    const auto obj = doc.object();
    const auto digest = obj.value("digest").toString();
    if (obj.value("schemaVersion").toInt() != 1 || !obj.value("skinId").toString().startsWith("bgxiong-")
        || digest.isEmpty() || digest == QJsonDocument::fromJson(skinJson_.toUtf8()).object().value("digest").toString()
        || digest != skinDigestOf(obj)) return;
    const auto tokens = obj.value("tokens").toObject();
    for (auto it = skinTokens_.constBegin(); it != skinTokens_.constEnd(); ++it)
        if (!QColor(tokens.value(it.key()).toString()).isValid()) return;
    applySkinDocument(QString::fromUtf8(doc.toJson(QJsonDocument::Compact)), true);
}

void Backend::loadSkinFromStores() {
    const auto bundledPath = bundledSkinPath();
    const auto bundledObj = bundledPath.isEmpty() ? QJsonObject{} : readSkinObjectFile(bundledPath);
    const auto bundledTokens = bundledObj.value("tokens").toObject();

    const auto cache = skinCachePath();
    bool loadedCache = false;
    if (QFileInfo::exists(cache)) {
        QFile f(cache);
        if (f.open(QIODevice::ReadOnly)) {
            loadedCache = applySkinDocument(QString::fromUtf8(f.readAll()), false);
        }
    }
    if (loadedCache) {
        auto obj = QJsonDocument::fromJson(skinJson_.toUtf8()).object();
        const auto cacheId = obj.value("skinId").toString();
        const int cacheRev = obj.value("revision").toInt();
        const int bundledRev = bundledObj.value("revision").toInt();
        const bool official = cacheId == QLatin1String("manduo-offline-dark")
                           || cacheId == QLatin1String("manduo-builtin");
        // Official/builtin cache + newer bundled revision: take bundled tokens in full.
        // Custom skins (other skinId) keep existing values and only fill missing tokens.
        if (!bundledObj.isEmpty() && official && bundledRev > cacheRev) {
            applySkinDocument(QString::fromUtf8(QJsonDocument(bundledObj).toJson(QJsonDocument::Compact)), true);
            return;
        }
        auto tokens = obj.value("tokens").toObject();
        if (mergeMissingSkinTokens(tokens, bundledTokens) > 0) {
            obj.insert("tokens", tokens);
            obj.remove("digest");
            applySkinDocument(QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)), true);
        }
        return;
    }
    if (!bundledObj.isEmpty()) {
        applySkinDocument(QString::fromUtf8(QJsonDocument(bundledObj).toJson(QJsonDocument::Compact)), true);
        return;
    }
    applySkinDocument(QStringLiteral("{\"schemaVersion\":1,\"skinId\":\"manduo-builtin\",\"revision\":0,\"tokens\":{\"bg\":\"#17191c\",\"bgScreens\":\"#191a1d\",\"bgRaised\":\"#202124\",\"bgSunken\":\"#202124\",\"bgDeep\":\"#090a0c\",\"border\":\"#36383b\",\"text\":\"#f0f0f2\",\"accent\":\"#ff9858\"}}"), false);
}


bool Backend::reloadSkin() {
    loadSkinFromStores();
    return !skinId_.isEmpty();
}

bool Backend::applySkinFile(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        refresh("Cannot read skin " + path);
        return false;
    }
    if (!applySkinDocument(QString::fromUtf8(f.readAll()), true)) return false;
    refresh("Applied skin " + skinId_);
    return true;
}

QString Backend::skinJson() const { return skinJson_; }
QString Backend::skinId() const { return skinId_; }

QString Backend::skinToken(const QString& name) const {
    const auto v = skinTokens_.value(name).toString();
    if (!v.isEmpty()) return v;
    // Neon diagnostic only when explicitly requested. A missing token must never
    // fill the normal GUI (monitors, action bar, panels) with #ff00ff.
    if (qEnvironmentVariableIntValue("MANDUO_SKIN_DIAG") > 0)
        return QStringLiteral("#ff00ff");
    if (name == QLatin1String("bgScreens") || name == QLatin1String("bg") || name == QLatin1String("bgDeep"))
        return QStringLiteral("#191a1d");
    if (name == QLatin1String("accent") || name == QLatin1String("accentFill") || name == QLatin1String("playhead") || name == QLatin1String("clipSelected"))
        return QStringLiteral("#ff9858");
    if (name == QLatin1String("text"))
        return QStringLiteral("#f0f0f2");
    if (name == QLatin1String("border"))
        return QStringLiteral("#36383b");
    return QStringLiteral("#202124");
}

static double luminance(const QColor& color) {
    const auto linear = [](double channel) {
        return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) + 0.0722 * linear(color.blueF());
}

static double contrast(const QColor& first, const QColor& second) {
    const auto a = luminance(first);
    const auto b = luminance(second);
    return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}

static QColor mixColor(const QColor& base, const QColor& tint, double amount) {
    return QColor::fromRgbF(base.redF() + (tint.redF() - base.redF()) * amount,
                            base.greenF() + (tint.greenF() - base.greenF()) * amount,
                            base.blueF() + (tint.blueF() - base.blueF()) * amount);
}

static const QList<QPair<QString, QString>>& clipLabelPalette() {
    static const QList<QPair<QString, QString>> palette = {
        {QStringLiteral("red"), QStringLiteral("#f56461")},
        {QStringLiteral("orange"), QStringLiteral("#ff9945")},
        {QStringLiteral("yellow"), QStringLiteral("#f5d24a")},
        {QStringLiteral("green"), QStringLiteral("#6acb62")},
        {QStringLiteral("teal"), QStringLiteral("#39c9ba")},
        {QStringLiteral("blue"), QStringLiteral("#5599fa")},
        {QStringLiteral("purple"), QStringLiteral("#ad80ee")},
        {QStringLiteral("pink"), QStringLiteral("#fa87bd")},
    };
    return palette;
}

static QColor clipLabelSwatchColor(const QString& key) {
    for (const auto& entry : clipLabelPalette())
        if (entry.first == key) return QColor(entry.second);
    return {};
}

static QColor readableColor(const QColor& color, const QColor& background, double minimum) {
    if (contrast(color, background) >= minimum) return color;
    const QColor black(Qt::black);
    const QColor white(Qt::white);
    const auto end = contrast(black, background) > contrast(white, background) ? black : white;
    for (int step = 1; step < 16; ++step) {
        const auto adjusted = mixColor(color, end, step / 16.0);
        if (contrast(adjusted, background) >= minimum) return adjusted;
    }
    return end;
}

void Backend::updateDisplaySkin() {
    auto colors = readSkinObjectFile(bundledSkinPath()).value("tokens").toObject();
    for (auto it = skinTokens_.constBegin(); it != skinTokens_.constEnd(); ++it)
        colors.insert(it.key(), it.value());
    displaySkin_ = colors.toVariantMap();
    const auto get = [&](const QString& name) {
        const QColor color(displaySkin_.value(name).toString());
        return color.isValid() ? color : QColor(skinToken(name));
    };
    const auto set = [&](const QString& name, const QColor& color) {
        displaySkin_.insert(name, color.name());
    };
    const auto panel = get("bgRaised");
    const auto accent = get("accent");
    const auto fill = readableColor(get("accentFill"), panel, 3.0);
    const auto hover = readableColor(get("accentHover"), panel, 3.0);
    set("accentInk", readableColor(accent, panel, 4.5));
    set("accentFill", fill);
    set("accentHover", hover);
    set("accentText", readableColor(get("accentText"), fill, 4.5));
    set("accentHoverText", readableColor(get("accentText"), hover, 4.5));
    set("windowFrame", mixColor(get("border"), get("text"), 0.32));
    const auto tooltip = mixColor(panel, get("text"), 0.20);
    set("tooltipSurface", tooltip);
    set("tooltipText", readableColor(get("text"), tooltip, 4.5));
    set("tooltipBorder", mixColor(tooltip, get("text"), 0.22));
    set("splitLine", mixColor(get("border"), get("text"), 0.40));
    set("selectedRow", mixColor(panel, accent, 0.14));
    set("selectedRowText", readableColor(get("text"), get("selectedRow"), 4.5));
    set("seekTrack", mixColor(get("bgScreens"), get("text"), 0.38));
    set("playhead", readableColor(get("playhead"), get("bgTrack"), 3.0));
    set("mediaMatte", QColor("#090a0c"));
    set("mediaText", QColor("#a6a8ac"));
    set("clipVideoText", readableColor(get("textOnClip"), get("clipVideo"), 4.5));
    set("clipAudioText", readableColor(get("textOnClip"), get("clipAudio"), 4.5));
    set("clipSelectedText", readableColor(get("textOnClip"), get("clipSelected"), 4.5));
    QVariantMap labelColors, labelText, labelWave;
    const auto matte = get("mediaMatte");
    const auto onClip = get("textOnClip");
    for (const auto& entry : clipLabelPalette()) {
        const QColor swatch(entry.second);
        labelColors.insert(entry.first, entry.second);
        labelText.insert(entry.first, readableColor(onClip, swatch, 4.5).name());
        labelWave.insert(entry.first, readableColor(swatch, mixColor(matte, swatch, 0.16), 5.0).name());
    }
    displaySkin_.insert(QStringLiteral("clipLabelColors"), labelColors);
    displaySkin_.insert(QStringLiteral("clipLabelText"), labelText);
    displaySkin_.insert(QStringLiteral("clipLabelWave"), labelWave);
}

QString Backend::lastAuditionJson() const { return lastAuditionJson_; }

QString Backend::selectedMediaKind() const {
    if (!session_ || selectedAssetId_.isEmpty()) return {};
    auto asset=session_->store().getAsset(selectedAssetId_.toStdString());
    return asset ? QString::fromStdString(asset->kindName()) : QString{};
}

bool Backend::auditionSpeakers(int milliseconds) {
#ifdef MANDUO_HAS_MEDIA
    ensureProgramGraph();
    manduo::media::AuditionReport report;
    if (media_ && media_->ok()) {
        report = media_->auditionToSpeakers(playhead_, milliseconds);
    } else {
        manduo::media::Engine tmp;
        report = tmp.auditionToSpeakers(playhead_, milliseconds);
    }
    QJsonObject o;
    o.insert("deviceOpened", report.deviceOpened);
    o.insert("signalDetected", report.signalDetected);
    o.insert("framesPulled", report.framesPulled);
    o.insert("samplesWritten", report.samplesWritten);
    o.insert("peak", report.peak);
    o.insert("durationMs", report.durationMs);
    o.insert("deviceName", QString::fromStdString(report.deviceName));
    o.insert("notes", QString::fromStdString(report.notes));
    lastAuditionJson_ = QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
    refresh(report.deviceOpened ? "Auditioned on " + QString::fromStdString(report.deviceName)
                                : "Audition failed: " + QString::fromStdString(report.notes));
    return report.deviceOpened;
#else
    refresh("Media engine is not compiled; cannot audition");
    return false;
#endif
}

static bool looksAudioPath(const QString& path) {
    const auto ext = QFileInfo(path).suffix().toLower();
    return ext == "wav" || ext == "mp3" || ext == "aac" || ext == "flac" || ext == "m4a" || ext == "ogg" || ext == "aif" || ext == "aiff";
}

static bool looksVideoPath(const QString& path) {
    const auto ext = QFileInfo(path).suffix().toLower();
    return ext == "mp4" || ext == "mov" || ext == "mkv" || ext == "webm" || ext == "m4v" || ext == "avi" || ext == "mxf" || ext == "mpg" || ext == "mpeg";
}


static manduo::Track* pickTrack(manduo::Sequence& seq, const QString& trackId, bool preferAudio) {
    const auto id = trackId.toStdString();
    if (!id.empty()) {
        for (auto& t : seq.videoTracks) if (t.trackId == id) return &t;
        for (auto& t : seq.audioTracks) if (t.trackId == id) return &t;
        return nullptr;
    }
    for (auto& t:(preferAudio?seq.audioTracks:seq.videoTracks)) if (t.target) return t.locked?nullptr:&t;
    if (preferAudio) {
        for (auto& t : seq.audioTracks) if (!t.locked) return &t;
        return nullptr;
    }
    for (auto& t : seq.videoTracks) if (!t.locked) return &t;
    for (auto& t : seq.audioTracks) if (!t.locked) return &t;
    return nullptr;
}

QStringList urlsToPaths(const QVariant& urls) {
    QStringList paths;
    QVariantList list;
    if (urls.metaType().id() == QMetaType::QStringList) {
        for (const auto& s : urls.toStringList()) list.append(s);
    } else if (urls.canConvert<QVariantList>()) {
        list = urls.toList();
    } else if (urls.canConvert<QUrl>()) {
        list.append(urls);
    } else if (urls.canConvert<QString>()) {
        list.append(urls.toString());
    }
    for (const auto& v : list) {
        QString path;
        if (v.canConvert<QUrl>()) {
            const auto url = v.toUrl();
            path = url.isLocalFile() ? url.toLocalFile() : url.toString();
        } else {
            path = v.toString();
        }
        if (path.startsWith("file:")) path = QUrl(path).toLocalFile();
        if (!path.isEmpty()) paths << path;
    }
    return paths;
}

bool Backend::insertAssetAt(const QString& assetId, int atFrame, int duration, const QString& trackId, const QString& paired) {
    if (!session_) return false;
    const bool imageDrop=droppingImage();
    if (!imageDrop && !assetId.isEmpty() && assetId != selectedAssetId_) selectAsset(assetId);
    auto& store = session_->store();
    if (store.sequenceIds().empty()) {
        refresh(tr("请先选择序列"));
        return false;
    }
    auto seq = store.loadSequence(store.sequenceIds().front());
    std::string id = (imageDrop ? assetId : selectedAssetId_).toStdString();
    if (id.empty()) {
        refresh(tr("请先选择素材"));
        return false;
    }
    int dur = duration;
    bool preferAudio = false, linkAudio = true;
    if (auto rec = store.getAsset(id)) {
        if (dur <= 0) dur = rec->frames({session_->store().frameRateNum(),session_->store().frameRateDen()});
        preferAudio=rec->kind ? rec->kind==manduo::project::MediaKind::Audio :
            rec->originalPath && looksAudioPath(QString::fromStdString(*rec->originalPath));
        linkAudio=!rec->kind || (rec->kind==manduo::project::MediaKind::Video && rec->hasAudio);
        if (rec->kind && (dur<=0 || !rec->originalPath || !QFileInfo::exists(QString::fromStdString(*rec->originalPath)))) {
            refresh(QStringLiteral("素材不可用或不足一帧"));return false;
        }
    }
    else { refresh(tr("素材已变化，请重新拖入")); return false; }
    if (dur <= 0) { refresh(QStringLiteral("无法读取素材时长，请重新关联")); return false; }
    auto* dest = pickTrack(seq, trackId, preferAudio);
    if (!dest || atFrame<0 || atFrame>INT_MAX-dur) {
        refresh(tr("请检查目标轨道和落点"));
        return false;
    }
    const bool ok=placeDrop(seq,QString::fromStdString(dest->trackId),paired,id,{atFrame,atFrame+dur},
                     sourceFromFrames(0,seq.frameRate),sourceFromFrames(dur,seq.frameRate),
                     preferAudio,!preferAudio && linkAudio);
    if (ok && imageDrop && !gestureCheck_->preview && (selectedAssetId_!=assetId || sourceFrame_.isNull()))
        selectAsset(assetId);
    return ok;
}


#ifdef _WIN32
// Prefer a visible top-level HWND so IFileDialog/GetOpenFileName stay owned by the
// Manduo window. Show(nullptr) can place the modal picker behind frameless /
// high-DPI windows and leave the UI thread frozen until that invisible dialog ends.
static QWindow* nativeDialogOwnerWindow()
{
    // Prefer the currently active visible non-popup business window (e.g. detached
    // captionManagerWindow or curvePopupWindow). Never return a closing Menu/Popup
    // HWND, which would leave IFileDialog/GetOpenFileName stranded.
    if (auto* focused = QGuiApplication::focusWindow()) {
        if (focused->isVisible() && focused->visibility() != QWindow::Minimized
            && !focused->flags().testFlag(Qt::Popup)
            && !focused->flags().testFlag(Qt::ToolTip)
            && focused->type() != Qt::Popup
            && focused->type() != Qt::ToolTip)
            return focused;
    }
    QWindow* best = nullptr;
    QWindow* titled = nullptr;
    for (auto* w : QGuiApplication::topLevelWindows()) {
        if (!w || !w->isVisible() || w->visibility() == QWindow::Minimized) continue;
        if (w->flags().testFlag(Qt::Popup) || w->flags().testFlag(Qt::ToolTip)
            || w->type() == Qt::Popup || w->type() == Qt::ToolTip)
            continue;
        if (w->title().contains(QString::fromUtf8("剪辑台"))) {
            titled = w;
            break;
        }
        if (!best || (w->width() * w->height() > best->width() * best->height()))
            best = w;
    }
    if (titled) return titled;
    if (best) return best;
    return nullptr;
}

static HWND nativeDialogOwnerHwnd()
{
    if (auto* w = nativeDialogOwnerWindow())
        return reinterpret_cast<HWND>(w->winId());
    return nullptr;
}

static QString nativePickFolder(const wchar_t* title)
{
    IFileDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))))
        return {};
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    if (title) dlg->SetTitle(title);
    const HWND owner = nativeDialogOwnerHwnd();
    const HRESULT shown = dlg->Show(owner);
    QString out;
    if (SUCCEEDED(shown)) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                out = QString::fromWCharArray(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    if (owner)
        SetForegroundWindow(owner);
    return out;
}

static QStringList nativeOpenMediaFiles(bool singleVideo=false)
{
    std::wstring buf(32768, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = nativeDialogOwnerHwnd();
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.lpstrFilter = L"Media files\0*.mp4;*.mov;*.mkv;*.webm;*.m4v;*.avi;*.wav;*.mp3;*.aac;*.flac;*.m4a;*.jpg;*.jpeg;*.png;*.json\0All files\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.Flags = OFN_EXPLORER | OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
    ofn.lpstrTitle = L"\u5bfc\u5165\u7d20\u6750";
    if (singleVideo) {
        ofn.lpstrTitle = L"选择视频";
        ofn.lpstrFilter = L"视频文件\0*.mp4;*.mov;*.mkv;*.webm;*.m4v;*.avi\0所有文件\0*.*\0";
        ofn.Flags &= ~OFN_ALLOWMULTISELECT;
    }
    if (!GetOpenFileNameW(&ofn)) {
        if (ofn.hwndOwner)
            SetForegroundWindow(ofn.hwndOwner);
        return {};
    }
    QStringList out;
    const wchar_t* p = buf.c_str();
    const QString first = QString::fromWCharArray(p);
    p += first.size() + 1;
    if (*p == L'\0') {
        out << first;
    } else {
        const QDir dir(first);
        while (*p) {
            const QString name = QString::fromWCharArray(p);
            out << QDir::cleanPath(dir.filePath(name));
            p += name.size() + 1;
        }
    }
    if (ofn.hwndOwner)
        SetForegroundWindow(ofn.hwndOwner);
    return out;
}
#else
static QString nativePickFolder(const wchar_t*) { return {}; }
static QStringList nativeOpenMediaFiles(bool=false) { return {}; }
#endif


// --- project switch / recent helpers (PLAN 20261205T164433) ---
static QString g_settingsFileOverride;

QSettings Backend::appSettings() const {
    if (!settingsFileOverride_.isEmpty())
        return QSettings(settingsFileOverride_, QSettings::IniFormat);
    if (!g_settingsFileOverride.isEmpty())
        return QSettings(g_settingsFileOverride, QSettings::IniFormat);
    return QSettings(QStringLiteral("BGXiong"), QStringLiteral("Manduo"));
}

void Backend::setSettingsFileForTest(const QString& path) {
    settingsFileOverride_ = path;
    rippleTrimMode_.reset();
    g_settingsFileOverride = path;
    loadActionCatalog();
    loadRecentProjects();
}

QString Backend::normalizeProjectDir(const QString& path) const {
    if (path.trimmed().isEmpty()) return {};
    QFileInfo info(path);
    QString abs = info.exists() ? info.canonicalFilePath() : QFileInfo(QDir::cleanPath(path)).absoluteFilePath();
    if (abs.isEmpty()) abs = QDir::cleanPath(path);
#ifdef Q_OS_WIN
    abs.replace(QLatin1Char('/'), QLatin1Char('\\'));
    // Drop long-path prefix for stable compare while keeping usable path elsewhere.
    if (abs.startsWith(QStringLiteral("\\\\?\\UNC\\"), Qt::CaseInsensitive))
        abs = QStringLiteral("\\\\") + abs.mid(8);
    else if (abs.startsWith(QStringLiteral("\\\\?\\"), Qt::CaseInsensitive))
        abs = abs.mid(4);
#endif
    while (abs.size() > 3 && (abs.endsWith(QLatin1Char('\\')) || abs.endsWith(QLatin1Char('/'))))
        abs.chop(1);
    return abs;
}

bool Backend::sameProjectDir(const QString& a, const QString& b) const {
    const auto na = normalizeProjectDir(a);
    const auto nb = normalizeProjectDir(b);
    if (na.isEmpty() || nb.isEmpty()) return false;
#ifdef Q_OS_WIN
    return QString::compare(na, nb, Qt::CaseInsensitive) == 0;
#else
    return na == nb;
#endif
}

bool Backend::isManagedCanvas() const {
    return session_ && isCanvasProjectId(liveCanvasId_) && manduo::library::managedKey(projectPath()) == liveCanvasId_;
}

bool Backend::isCanvasSnapshotPath(const QString& path) const {
    const auto info=QFileInfo(path);
    return isCanvasProjectId(info.fileName()) && !info.isSymLink() && !info.isJunction()
        && sameProjectDir(info.absolutePath(),canvasProjectsPath());
}

bool Backend::isInternalManagedPath(const QString& path) const {
    const auto norm = normalizeProjectDir(path);
    if (norm.isEmpty()) return false;
    QStringList roots;
    const auto storage = canvasProjectsPath();
    if (!storage.isEmpty()) roots << storage;
    const auto saves = storage.isEmpty() ? QString() : QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("canvas-saves"));
    if (!saves.isEmpty()) roots << saves;
    for (const auto& rootRaw : roots) {
        const auto root = normalizeProjectDir(rootRaw);
        if (root.isEmpty()) continue;
        if (sameProjectDir(norm, root)) return true;
#ifdef Q_OS_WIN
        const QChar sep = QLatin1Char('\\');
        if (norm.startsWith(root + sep, Qt::CaseInsensitive)) return true;
#else
        if (norm.startsWith(root + QLatin1Char('/'))) return true;
#endif
    }
    return false;
}

QString Backend::mapProjectError(const QString& detail) const {
    const auto d = detail.toLower();
    if (d.contains("disk is full") || d.contains("no space left") || d.contains("database or disk is full"))
        return QStringLiteral("目标磁盘空间不足，请清理空间或另选目录。");
    if (d.startsWith("package missing media") || d.startsWith("package changed media"))
        return QStringLiteral("工程包未生成，请重新链接缺失或已变化的素材后再试。%1").arg(detail.section(": ",1));
    if (d.contains("missing project.manduo"))
        return QStringLiteral("所选目录不是剪辑工程（缺少 project.manduo）。请选择含工程库的文件夹，或改用「新建工程」。");
    if (d.contains("refusing to overwrite") || d.contains("already in progress"))
        return QStringLiteral("该目录已有工程库，不能覆盖。请另选空目录，或改用「打开工程」。");
    if (d.contains("unsupported schema_version"))
        return QStringLiteral("工程库版本较新，当前剪辑台无法打开。请升级软件后再试。");
    if (d.contains("project table is empty") || d.contains("database disk image is malformed") || d.contains("file is not a database") || d.contains("sqlite"))
        return QStringLiteral("工程库损坏或无法读取。原文件未改动，请检查磁盘或从备份恢复。");
    if (d.contains("permission") || d.contains("access") || d.contains("denied") || d.contains("read-only") || d.contains("readonly"))
        return QStringLiteral("没有权限访问该工程目录。请检查磁盘是否只读或需要授权。");
    if (d.contains("project already open"))
        return QStringLiteral("该工程已在其他会话中打开。请先关闭另一窗口，或选择其他目录。");
    if (detail.trimmed().isEmpty())
        return QStringLiteral("无法打开工程。");
    return QStringLiteral("无法打开工程：%1").arg(detail);
}

void Backend::clearPendingSwitch() {
    pendingSwitch_ = {};
}

void Backend::clearCanvasBindingKeepBridge() {
    liveCanvasId_.clear();
    appliedContentFingerprint_.clear();
    appliedGraphFingerprint_.clear();
    liveCanvasName_.clear();
    canvasName_ = QStringLiteral("未选画布");
    savedCanvasRevision_ = -1;
    savedCanvasMediaEdits_ = canvasMediaEdits_ = 0;
    pendingCanvas_ = {};
}

void Backend::loadRecentProjects() {
    QVariantList rows;
    auto settings = appSettings();
    const auto paths = settings.value(QStringLiteral("recentProjects")).toStringList();
    const auto current = normalizeProjectDir(projectPath());
    QMap<QString, int> nameCounts;
    for (const auto& raw : paths) {
        const auto base = QFileInfo(raw).fileName();
        nameCounts[base] = nameCounts.value(base) + 1;
    }
    for (const auto& raw : paths) {
        const auto norm = normalizeProjectDir(raw);
        if (norm.isEmpty()) continue;
        QVariantMap row;
        row.insert(QStringLiteral("path"), norm);
        const auto base = QFileInfo(norm).fileName();
        QString label = base.isEmpty() ? norm : base;
        if (nameCounts.value(base) > 1) {
            const auto parent = QFileInfo(norm).dir().dirName();
            if (!parent.isEmpty() && parent != QStringLiteral(".") && parent != QStringLiteral("/"))
                label = parent + QStringLiteral(" / ") + base;
            else
                label = norm;
        }
        row.insert(QStringLiteral("label"), label);
        row.insert(QStringLiteral("current"), !current.isEmpty() && sameProjectDir(norm, current));
        row.insert(QStringLiteral("missing"), !QFileInfo::exists(QDir(norm).filePath(QStringLiteral("project.manduo"))));
        rows.push_back(row);
    }
    if (rows != recentProjects_) {
        recentProjects_ = rows;
        emit recentProjectsChanged();
    } else {
        recentProjects_ = rows;
        emit recentProjectsChanged();
    }
}

void Backend::refreshRecentProjects() { loadRecentProjects(); }

void Backend::rememberRecentIfEligible(const QString& path) {
    rememberRecentProject(path);
}

void Backend::rememberRecentProject(const QString& path) {
    if (!rememberRecentEnabled_) return;
    const auto norm = normalizeProjectDir(path);
    if (norm.isEmpty() || isInternalManagedPath(norm)) return;
    if (!QFileInfo::exists(QDir(norm).filePath(QStringLiteral("project.manduo")))) return;

    const auto lockDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QDir().mkpath(lockDir);
    QLockFile lock(QDir(lockDir.isEmpty() ? QDir::tempPath() : lockDir).filePath(QStringLiteral("recent-projects.lock")));
    if (!lock.tryLock(2000)) {
        refresh(QStringLiteral("最近工程列表正忙，工程已打开但未能更新列表"));
        loadRecentProjects();
        return;
    }
    auto settings = appSettings();
    auto list = settings.value(QStringLiteral("recentProjects")).toStringList();
    QStringList next;
    next << norm;
    for (const auto& item : list) {
        const auto n = normalizeProjectDir(item);
        if (n.isEmpty() || sameProjectDir(n, norm)) continue;
        next << n;
        if (next.size() >= 10) break;
    }
    auto known=settings.value("libraryProjects").toStringList();
    known.removeAll(norm);
    known.prepend(norm);
    settings.setValue("libraryProjects",known);
    settings.setValue(QStringLiteral("recentProjects"), next);
    settings.sync();
    if (settings.status() != QSettings::NoError)
        refresh(QStringLiteral("最近工程列表写入失败，工程已打开"));
    loadRecentProjects();
}

void Backend::removeRecentProject(const QString& path) {
    const auto norm = normalizeProjectDir(path);
    const auto lockDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QDir().mkpath(lockDir);
    QLockFile lock(QDir(lockDir.isEmpty() ? QDir::tempPath() : lockDir).filePath(QStringLiteral("recent-projects.lock")));
    if (!lock.tryLock(2000)) {
        refresh(QStringLiteral("最近工程列表正忙，请稍后重试移除"));
        return;
    }
    auto settings = appSettings();
    auto list = settings.value(QStringLiteral("recentProjects")).toStringList();
    QStringList next;
    for (const auto& item : list) {
        const auto n = normalizeProjectDir(item);
        if (n.isEmpty() || sameProjectDir(n, norm)) continue;
        next << n;
    }
    settings.setValue(QStringLiteral("recentProjects"), next);
    settings.sync();
    loadRecentProjects();
    refresh(QStringLiteral("已从最近工程移除"));
}

bool Backend::switchBlockedByBusy(QString* reason) const {
    if (canvasBusy() || !pendingCanvas_.isEmpty() || importing() || libraryCleaning_) {
        if (reason) *reason = QStringLiteral("正在同步或保存，请稍候再切换工程");
        return true;
    }
    if (agentRunActive()) {
        if (reason) *reason = QStringLiteral("粗剪仍在进行，请先在原工程终止后再切换");
        return true;
    }
    return false;
}

bool Backend::preflightDirectory(SwitchPurpose purpose, const QString& path, QString* error) const {
    const auto norm = normalizeProjectDir(path);
    if (norm.isEmpty()) {
        if (error) *error = QStringLiteral("请选择有效的工程目录");
        return false;
    }
    if (isInternalManagedPath(norm) && !(purpose==SwitchPurpose::OpenDir
            && (!manduo::library::managedKey(norm).isEmpty() || isCanvasSnapshotPath(norm)))) {
        if (error) *error = QStringLiteral("这是画布工作目录，请用「同步画布」返回宿主画布，不要当作独立工程打开或新建");
        return false;
    }
    if (purpose == SwitchPurpose::CreateDir) {
        if (session_ && sameProjectDir(norm, projectPath())) {
            if (error) *error = QStringLiteral("不能在当前工程目录上新建工程，请另选目录");
            return false;
        }
        if (QFileInfo::exists(QDir(norm).filePath(QStringLiteral("project.manduo")))) {
            if (error) *error = QStringLiteral("该目录已有工程库，不能覆盖。请另选空目录，或改用「打开工程」。");
            return false;
        }
        return true;
    }
    if (purpose == SwitchPurpose::OpenDir) {
        if (!QFileInfo(norm).isDir()) {
            if (error) *error = QStringLiteral("所选路径不是文件夹");
            return false;
        }
        if (!QFileInfo::exists(QDir(norm).filePath(QStringLiteral("project.manduo")))) {
            if (error) *error = QStringLiteral("所选目录不是剪辑工程（缺少 project.manduo）。请选择含工程库的文件夹，或改用「新建工程」。");
            return false;
        }
        return true;
    }
    if (error) *error = QStringLiteral("未知操作");
    return false;
}

bool Backend::commitIndependentDirectory() {
    if (pendingSwitch_.purpose != SwitchPurpose::OpenDir && pendingSwitch_.purpose != SwitchPurpose::CreateDir)
        return false;
    const auto path = pendingSwitch_.targetPath;
    const bool remember = pendingSwitch_.rememberRecent;
    const auto format = pendingSwitch_;
    const auto purpose = pendingSwitch_.purpose;
    clearPendingSwitch();

    if (session_ && sameProjectDir(path, projectPath()) && purpose == SwitchPurpose::OpenDir) {
        refresh(QStringLiteral("已在当前工程"));
        loadRecentProjects();
        return true;
    }

    QString err;
    if (!preflightDirectory(purpose, path, &err)) {
        refresh(err);
        return false;
    }
    if (switchBlockedByBusy(&err)) {
        refresh(err);
        return false;
    }

    bool ok = false;
    if (purpose == SwitchPurpose::CreateDir) {
        const auto name = QFileInfo(path).fileName();
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        ok = createProject(path,id,name.isEmpty() ? QStringLiteral("未命名工程") : name,
                           format.width,format.height,format.num,format.den);
        if (ok && !format.media.isEmpty()) queuePaths(format.media);
    } else {
        ok = openProject(path);
    }
    if (!ok) {
        // create/open already refreshed with mapped Chinese error
        return false;
    }
    if (isManagedCanvas()) {
        refresh(QStringLiteral("已打开画布项目"));
        return true;
    }
    clearCanvasBindingKeepBridge();
    // create/open already called activateProject; re-assert independent binding + name from store
    if (session_) {
        canvasName_ = QStringLiteral("未选画布");
        liveCanvasId_.clear();
        liveCanvasName_.clear();
        emit projectChanged();
    }
    if (remember) rememberRecentProject(path);
    else loadRecentProjects();
    refresh(purpose == SwitchPurpose::CreateDir ? QStringLiteral("已新建工程") : QStringLiteral("已打开工程"));
    return true;
}

void Backend::continuePendingSwitch() {
    if (pendingSwitch_.purpose == SwitchPurpose::None) return;
    if (pendingSwitch_.purpose == SwitchPurpose::Close) {
        clearPendingSwitch();
        emit canvasCloseApproved();
        return;
    }
    if (pendingSwitch_.purpose == SwitchPurpose::Sync) {
        // pendingCanvas_ already set; finish by switching
        clearPendingSwitch();
        switchToPendingCanvas();
        return;
    }
    if (pendingSwitch_.purpose == SwitchPurpose::OpenDir || pendingSwitch_.purpose == SwitchPurpose::CreateDir) {
        QString err;
        if (canvasBusy()) {
            refresh(QStringLiteral("正在同步或保存，请稍候再切换工程"));
            clearPendingSwitch();
            return;
        }
        if (agentRunActive()) {
            refresh(QStringLiteral("粗剪仍在进行，请先在原工程终止后再切换"));
            clearPendingSwitch();
            return;
        }
        if (!preflightDirectory(pendingSwitch_.purpose, pendingSwitch_.targetPath, &err)) {
            refresh(err);
            clearPendingSwitch();
            return;
        }
        commitIndependentDirectory();
    }
}

void Backend::askLeaveCanvasOrContinue() {
    if (canvasDirty()) {
        const char* purpose = "switch";
        if (pendingSwitch_.purpose == SwitchPurpose::Close) purpose = "close";
        else if (pendingSwitch_.purpose == SwitchPurpose::Sync) purpose = "sync";
        emit confirmCanvasChange(projectName(), QString::fromUtf8(purpose));
        return;
    }
    continuePendingSwitch();
}

bool Backend::beginUserDirectoryAction(SwitchPurpose purpose, const QString& directPath, bool allowPicker,int width,int height,int num,int den,QStringList media) {
    QString reason;
    if (pendingSwitch_.purpose != SwitchPurpose::None) {
        refresh(QStringLiteral("请先完成当前的工程切换或保存确认"));
        return false;
    }
    if (switchBlockedByBusy(&reason)) {
        refresh(reason);
        return false;
    }
    // Occupy intent before nested native dialog.
    pendingSwitch_.width=width;
    pendingSwitch_.height=height;
    pendingSwitch_.num=num;
    pendingSwitch_.den=den;
    pendingSwitch_.media=std::move(media);
    pendingSwitch_.purpose = purpose;
    pendingSwitch_.targetPath.clear();
    pendingSwitch_.sourceRoot = projectPath();
    pendingSwitch_.serial = ++switchSerial_;
    pendingSwitch_.rememberRecent = true;
    pendingSwitch_.savingContinuation = false;

    QString path = directPath;
    if (path.isEmpty() && allowPicker) {
        const wchar_t* title = purpose == SwitchPurpose::CreateDir ? L"新建工程目录" : L"打开工程";
        path = nativePickFolder(title);
        if (path.isEmpty()) {
            clearPendingSwitch();
            return false; // cancel: no message
        }
    }
    if (path.isEmpty()) {
        clearPendingSwitch();
        refresh(QStringLiteral("请选择工程目录"));
        return false;
    }
    path = normalizeProjectDir(path);
    QString err;
    if (!preflightDirectory(purpose, path, &err)) {
        clearPendingSwitch();
        refresh(err);
        if (purpose==SwitchPurpose::OpenDir && QFileInfo(QDir(path).filePath(".recovery")).isDir())
            inspectBackups(path);
        return false;
    }
    if (purpose == SwitchPurpose::OpenDir && session_ && sameProjectDir(path, projectPath())) {
        clearPendingSwitch();
        refresh(QStringLiteral("已在当前工程"));
        loadRecentProjects();
        return true;
    }
    // Re-check busy after dialog
    if (switchBlockedByBusy(&err)) {
        clearPendingSwitch();
        refresh(err);
        return false;
    }
    pendingSwitch_.targetPath = path;
    askLeaveCanvasOrContinue();
    return true;
}

bool Backend::createWithFormat(int width,int height,int num,int den) {
    if (num<=0 || den<=0 || double(num)/den>240) return false;
    return beginUserDirectoryAction(SwitchPurpose::CreateDir,{},true,width,height,num,den);
}

QString Backend::pickAudioVideo()
{
    return nativeOpenMediaFiles(true).value(0);
}

QString Backend::pickAudioDestination()
{
    const auto parent = nativePickFolder(L"选择新工程的上级目录");
    if (parent.isEmpty()) return {};
    return QDir(parent).filePath(QStringLiteral("智能配音配乐-") +
        QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss"));
}

void Backend::createFromVideo() {
#ifdef MANDUO_HAS_MEDIA
    const auto files=nativeOpenMediaFiles();
    if (files.isEmpty()) return;
    auto* job=new QFutureWatcher<manduo::media::SourceInfo>(this);
    const auto serial=switchSerial_;
    refresh(QStringLiteral("正在读取首条视频规格"));
    connect(job,&QFutureWatcher<manduo::media::SourceInfo>::finished,this,[=,this] {
        auto info=job->result();
        job->deleteLater();
        if (serial!=switchSerial_) return;
        if (!info.video || !info.frames || !info.width || !info.height) {
            refresh(QStringLiteral("请选择可读取的视频"));
            return;
        }
        if (std::abs(info.rotation)%180==90) std::swap(info.width,info.height);
        beginUserDirectoryAction(SwitchPurpose::CreateDir,{},true,info.width,info.height,
                                 int(info.fps.num),int(info.fps.den),files);
    });
    job->setFuture(QtConcurrent::run([file=files.first()] {
        try { return manduo::media::probeLocal(manduo::pathFromUtf8(file.toStdString())); }
        catch (...) { return manduo::media::SourceInfo{}; }
    }));
#endif
}

bool Backend::createProjectPrompt(const QString& fallbackPath)
{
    if (!fallbackPath.isEmpty())
        return beginUserDirectoryAction(SwitchPurpose::CreateDir, fallbackPath, false);
    return beginUserDirectoryAction(SwitchPurpose::CreateDir, {}, true);
}

QString Backend::droppedProjectDirectory(const QUrl& url) const
{
    const auto path = url.toLocalFile();
    if (path.isEmpty()) return {};
    const QFileInfo item(path);
    if (item.isDir()) {
        return QFileInfo(QDir(item.absoluteFilePath()), QStringLiteral("project.manduo")).isFile()
            ? item.absoluteFilePath() : QString{};
    }
    if (item.fileName().compare(QStringLiteral("project.manduo"), Qt::CaseInsensitive) != 0 || !item.isFile())
        return {};
    return item.absolutePath();
}

bool Backend::openProjectPrompt(const QString& fallbackPath)
{
    if (!fallbackPath.isEmpty())
        return beginUserDirectoryAction(SwitchPurpose::OpenDir, fallbackPath, false);
    return beginUserDirectoryAction(SwitchPurpose::OpenDir, {}, true);
}

bool Backend::openRecentProject(const QString& path)
{
    return beginUserDirectoryAction(SwitchPurpose::OpenDir, path, false);
}

bool Backend::renameAsset(const QString& assetVersionId, const QString& alias)
{
    if (!session_ || assetVersionId.isEmpty() || alias.trimmed().isEmpty()) return false;
    manduo::CommitResult result;
    try {
        result = session_->store().commitAlias(assetVersionId.toStdString(), alias.trimmed().toStdString(),
                                                      "ui-alias-" + std::to_string(session_->store().currentRevision() + 1));
    } catch (const manduo::project::SqliteError& e) {
        refresh(projectWriteFailure(e));
        return false;
    }
    invalidateNames();
    refresh(result.ok ? ("Renamed to " + alias.trimmed() + " revision " + QString::number(result.newRevision))
                      : QString::fromStdString(result.error ? result.error->message : "rename failed"));
    return result.ok;
}

QString Backend::assetAlias(const QString& assetVersionId) const
{
    if (!session_ || assetVersionId.isEmpty()) return {};
    if (auto rec = session_->store().getAsset(assetVersionId.toStdString()))
        return QString::fromStdString(rec->alias);
    return {};
}

int Backend::sourceDurationFrames() const { return sourceLength_; }

bool Backend::importPrompt()
{
    try {
        const auto files = nativeOpenMediaFiles();
        if (files.isEmpty()) return false;
        bool imported = false;
        QStringList media;
        for (const auto& path : files) {
            if (QFileInfo(path).suffix().compare("json", Qt::CaseInsensitive) == 0)
                imported = importCanvasFile(path) || imported;
            else media.append(path);
        }
        return (!media.isEmpty() && queuePaths(media)) || imported;
    } catch (const std::exception& ex) {
        refresh(QStringLiteral("导入失败：%1").arg(QString::fromUtf8(ex.what())));
        return false;
    }
}

namespace {
using ImportRecord = manduo::project::AssetVersionRecord;
std::optional<ImportRecord> prepareImport(const QString& raw) {
    QFileInfo fi(raw);
    if (!fi.isFile()) return {};
    const auto originalSize = fi.size();
    const auto originalTime = fi.lastModified();
    ImportRecord rec;
    rec.assetVersionId = "imp-" + QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    rec.sourceNodeId = rec.assetVersionId;
    rec.alias = fi.completeBaseName().toStdString();
    rec.originalPath = fi.absoluteFilePath().toStdString();
    rec.mediaObjectId = "media-" + rec.assetVersionId;
    rec.isCurrent = true;
    rec.canvasKind = "imported";
    rec.byteSize = originalSize;
    const auto path = manduo::pathFromUtf8(*rec.originalPath);
#ifdef MANDUO_HAS_MEDIA
    const auto info = manduo::media::probeLocal(path);
    if (info.frames <= 0 || !(info.still || info.video || info.audio)) return {};
    rec.sourceIdentity=manduo::project::sourceIdentity(info,path);
    rec.kind = info.still ? manduo::project::MediaKind::Image :
               info.video ? manduo::project::MediaKind::Video : manduo::project::MediaKind::Audio;
    rec.hasAudio = info.audio;
    rec.durationTicks = info.duration;
    rec.timeBase = info.timeBase;
    if (info.audio) { rec.sampleRate = info.sampleRate; rec.channels = info.channels; }
    if (info.width>0) { rec.width = info.width; rec.height = info.height; }
#else
    return {};
#endif
    rec.sha256 = manduo::project::sha256File(path);
    fi.refresh();
    if (rec.sha256->empty() || !fi.isFile() || fi.size()!=originalSize || fi.lastModified()!=originalTime) return {};
    return rec;
}

int nextImportIndex(manduo::project::ProjectStore& store) {
    manduo::project::SearchQuery q;
    q.scope = "current";
    q.limit = -1;
    int shot = 0;
    for (const auto& hit : store.search(q))
        if (hit.shotIndex && *hit.shotIndex >= shot) shot = *hit.shotIndex + 1;
    return shot;
}
}

QStringList Backend::voiceDevices() const {
    QStringList names;
#ifdef MANDUO_HAS_MEDIA
    for (const auto& name:manduo::media::Engine::inputDevices()) names<<QString::fromStdString(name);
#endif
    return names;
}

void Backend::releaseInput() {
    voiceTimer_.stop();
#ifdef MANDUO_HAS_MEDIA
    manduo::media::Engine::stopInput(inputId_);
#endif
    inputId_=0;
}

bool Backend::beginVoice(const QString& name,int count,int delay,bool retake) {
    if (!session_ || take_ || count<0 || count>10 || delay<0 || delay>2000) return false;
    const auto path=QDir(projectPath()).filePath("media");
    if (!QDir().mkpath(path)) {refresh("工程目录不可写");return false;}
    auto file=std::make_unique<QTemporaryFile>(path+"/.voice-XXXXXX.wav");
    if (!file->open() || file->write(QByteArray(44,0))!=44) {refresh("无法创建录音文件");return false;}
    pause();
    activateMonitor("program");
    take_=std::move(file);
    voiceStart_=playhead_;
    voiceRevision_=revision();
    voiceLoop_=monitor_[1].loop;
    voiceName_=name;
    voiceCount_=count;
    voiceSkip_=delay*96;
    retake_=retake;
    voiceClock_.restart();
    voiceTimer_.start(40);
    voiceTick();
    return bool(take_);
}

bool Backend::pumpVoice() {
#ifdef MANDUO_HAS_MEDIA
    char data[16384];
    for (;;) {
        int n=manduo::media::Engine::readInput(inputId_,data,sizeof data);
        if (n<0 || take_->size()>4000000000LL) return false;
        if (!n) return true;
        int skip=std::min(n,voiceSkip_);
        voiceSkip_-=skip;
        if (n>skip && take_->write(data+skip,n-skip)!=n-skip) return false;
    }
#else
    return false;
#endif
}

void Backend::voiceTick() {
    if (!take_) return;
    const auto remain=voiceCount_-voiceClock_.elapsed()/1000;
    QString text;
    if (!inputId_ && remain>0) text=QString("倒数 %1").arg(remain);
    else {
        if (!inputId_) {
#ifdef MANDUO_HAS_MEDIA
            inputId_=manduo::media::Engine::startInput(voiceName_.toStdString());
#endif
            if (!inputId_) {endVoice(false);refresh("无法打开输入设备，请检查麦克风权限和设备");return;}
            monitor_[1].loop=0;
            if (voiceStart_<programLength_-1) togglePlay();
        }
        if (!pumpVoice()) {endVoice(true);refresh("录音中断，请检查设备和磁盘空间");return;}
        text=QString("正在录音 %1 秒").arg((take_->size()-44)/96000.,0,'f',1);
    }
    if (text!=voiceLabel_) {voiceLabel_=text;emit voiceChanged();}
}

bool Backend::endVoice(bool keep) {
    if (!take_) return false;
    if (inputId_ && keep) pumpVoice();
    releaseInput();
    auto file=std::move(take_);
    pause();
    monitor_[1].loop=voiceLoop_;
    setPlayhead(voiceStart_);
    voiceLabel_.clear();
    emit voiceChanged();
    if (!keep) return true;
    const quint32 bytes=quint32(file->size()-44);
    if (!bytes || !file->seek(0)) {refresh("未录到声音数据，请重试");return false;}
    QDataStream wav(file.get());
    wav.setByteOrder(QDataStream::LittleEndian);
    wav.writeRawData("RIFF",4);
    wav<<quint32(36+bytes);
    wav.writeRawData("WAVEfmt ",8);
    wav<<quint32(16)<<quint16(1)<<quint16(1)<<quint32(48000)<<quint32(96000)<<quint16(2)<<quint16(16);
    wav.writeRawData("data",4);
    wav<<bytes;
    if (wav.status()!=QDataStream::Ok || !file->flush()) {refresh("写入录音失败，请检查磁盘空间");return false;}
    file->close();
    try {
        auto rec=prepareImport(file->fileName());
        if (!rec) {refresh("录音无法解码，请重试");return false;}
        auto& store=session_->store();
        auto seq=store.loadSequence(store.sequenceIds().front());
        const auto frames=rec->frames(seq.frameRate);
        if (frames<=0) {refresh("录音过短，请重试");return false;}
        const auto name=QString::fromStdString(rec->assetVersionId)+".wav";
        const auto dest=QDir(projectPath()).filePath("media/"+name);
        if (!file->rename(dest)) {refresh("无法保存旁白，请检查工程目录");return false;}
        rec->alias=("旁白 "+QDateTime::currentDateTime().toString("HH-mm-ss")).toStdString();
        rec->originalPath=dest.toStdString();
        rec->relativePath=("media/"+name).toStdString();
        rec->shotIndex=nextImportIndex(store);
        store.upsertAsset(*rec);
        file->setAutoRemove(false);
        ++canvasMediaEdits_;
        if (seq.revision!=voiceRevision_) {refresh("工程已变更，录音已放入素材箱");return true;}
        int n=int(seq.audioTracks.size());
        std::string id;
        do {id=(seq.sequenceId=="seq-1"?"":seq.sequenceId+"-")+"A"+std::to_string(++n);} while (manduo::findTrack(seq,id));
        std::vector<manduo::Command> ops;
        if (retake_) for (const auto& track:seq.audioTracks) {
            if (!track.locked && track.clips.size()==1 && track.clips.front().assetVersionId==priorVoice_ &&
                track.clips.front().timeline.begin==voiceStart_) ops.emplace_back(manduo::SetTrackMute{track.trackId,true});
        }
        ops.emplace_back(manduo::AddTrack{id,manduo::TrackKind::Audio,-1});
        ops.emplace_back(manduo::InsertClip{id,newClipId("voice"),rec->assetVersionId,
            {voiceStart_,voiceStart_+frames},sourceFromFrames(0,seq.frameRate),sourceFromFrames(frames,seq.frameRate),std::nullopt});
        if (!commitOps(ops,"录制旁白",&seq)) {refresh("录音已保存在素材箱，请手动加入音轨");return false;}
        priorVoice_=rec->assetVersionId;
        return true;
    } catch (const std::exception&) {refresh("录音保存失败，请检查工程目录");return false;}
}

// Only used on our private, freshly encoded PCM16 WAV. Reverse whole sample
// frames so channel order is preserved. Failed/cancelled staging files are discarded.
static bool reverseStagedPcm(const QString& path, const std::atomic_bool& cancelled) {
    QFile file(path);
    if (!file.open(QIODevice::ReadWrite)) return false;
    const auto header=file.read(12);
    if (header.size()!=12 || !header.endsWith("WAVE") ||
        (!header.startsWith("RIFF") && !header.startsWith("RF64"))) return false;
    int stride=0;
    while (!cancelled) {
        const auto chunk=file.read(8);
        if (chunk.size()!=8) return false;
        const qint64 size=qFromLittleEndian<quint32>(chunk.constData()+4);
        const auto start=file.pos();
        if (chunk.startsWith("fmt ")) {
            auto fmt=file.read(16);
            if (size<16 || fmt.size()!=16 || qFromLittleEndian<quint16>(fmt.constData()+14)!=16) return false;
            stride=qFromLittleEndian<quint16>(fmt.constData()+12);
            if (stride!=2*qFromLittleEndian<quint16>(fmt.constData()+2)) return false;
        } else if (chunk.startsWith("data")) {
            // The muxer writes data last. RF64 uses a sentinel chunk size.
            qint64 left=start, right=file.size();
            if (!stride || (right-left)%stride || (size!=right-left && size!=0xffffffffLL)) return false;
            auto readReversed=[&](qint64 offset,qint64 bytes,QByteArray& block) {
                if (!file.seek(offset)) return false;
                block=file.read(bytes);
                if (block.size()!=bytes) return false;
                auto* p=block.data();
                for (qint64 i=0,j=bytes-stride;i<j;i+=stride,j-=stride)
                    std::swap_ranges(p+i,p+i+stride,p+j);
                return true;
            };
            while (right-left>stride) {
                if (cancelled) return false;
                const auto bytes=std::min<qint64>(262144/stride,(right-left)/stride/2)*stride;
                right-=bytes;
                QByteArray a,b;
                if (!readReversed(left,bytes,a) || !readReversed(right,bytes,b) ||
                    !file.seek(left) || file.write(b)!=bytes ||
                    !file.seek(right) || file.write(a)!=bytes) return false;
                left+=bytes;
            }
            return !cancelled && file.flush();
        }
        if (!file.seek(start+size+(size&1))) return false;
    }
    return false;
}

// A retimed asset is a new, self-contained original in the project. All tools
// (including older clients) consume its ordinary 1:1 source coordinates.
bool Backend::processClip(const QString& action,double parameter,bool pitch) {
    if (!session_ || processing_ || !std::isfinite(parameter)) return false;
    const bool speed=action=="speed",reverse=action=="reverse",freeze=action=="freeze";
    const bool denoise=action=="denoise",normalize=action=="normalize";
    if ((!speed && !reverse && !freeze && !denoise && !normalize) ||
        (speed && (parameter<.5 || parameter>2)) || (denoise && (parameter<.01 || parameter>97)) ||
        (normalize && (parameter< -36 || parameter> -5))) {refresh("请检查处理参数");return false;}
    const auto ff=QStandardPaths::findExecutable("ffmpeg");
    if (ff.isEmpty()) {refresh("请安装 FFmpeg 并将其加入 PATH 后重试");return false;}
    auto target=session_;
    auto& store=target->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    auto* clip=resolveTargetClip(seq);
    if (!clip) {refresh("请先选择片段");return false;}
    if ((speed || reverse || freeze) && clip->speed && !clip->speed->keys.empty()) {refresh("请先清除坡度变速后再使用旧版变速/倒放/定格");return false;}
    const auto asset=store.getAsset(clip->assetVersionId);
    if (!asset || !asset->originalPath || !asset->kind || asset->kind==manduo::project::MediaKind::Image) {
        refresh("请选择已连接的视频或声音");return false;
    }
    const bool video=asset->kind==manduo::project::MediaKind::Video;
    const bool audio=!video || asset->hasAudio;
    if ((freeze && !video) || ((denoise || normalize) && !audio)) {refresh("此素材没有所需的媒体流");return false;}
    const auto members=linkGroupCopies(seq,*clip);
    const auto length=clip->timeline.duration();
    const auto fps=seq.frameRate;
    const double factor=speed?parameter:1.;
    const int64_t frames=std::max<int64_t>(1,qRound64(length/factor));
    const int64_t slot=std::clamp<int64_t>(playhead_-clip->timeline.begin,0,length-1);
    const int64_t source=manduo::ticksToProjectFrame(clip->sourceStart.pts,clip->sourceStart.timeBase,fps);
    for (const auto& m:members) {
        const auto* track=findTrack(seq,m.trackId);
        if (!track || track->locked || m.timeline!=clip->timeline || m.assetVersionId!=clip->assetVersionId ||
            m.sourceStart!=clip->sourceStart || m.sourceEnd!=clip->sourceEnd) {
            refresh("请先解锁轨道并检查音画关联");return false;
        }
        for (const auto& other:track->clips) if (other.clipId!=m.clipId &&
            other.timeline.overlaps({m.timeline.begin,m.timeline.begin+frames})) {
            refresh("变速后空间不足，请先移开后续片段");return false;
        }
    }
    const auto origin=QString::fromStdString(*asset->originalPath);
    const auto dir=QDir(projectPath()).filePath("media");
    if (!QDir().mkpath(dir)) {refresh("工程媒体目录不可写");return false;}
    auto stage=std::make_shared<QTemporaryDir>(QDir(projectPath()).filePath(".processing-XXXXXX"));
    if (!stage->isValid()) {refresh("无法创建处理目录");return false;}
    const auto path=stage->filePath(video?"derived.mov":"derived.wav");
    const auto start=clip->sourceStart.pts*clip->sourceStart.timeBase.toDouble();
    const auto expected=asset->sha256.value_or("");
    const auto key=asset->assetVersionId;
    const auto label=QString::fromStdString(asset->alias)+" · "+(freeze?"定格":reverse?"倒放":speed?QString::number(factor)+"×":denoise?"降噪":"响度归一");
    auto token=processing_=std::make_shared<std::atomic_bool>(false);
    auto* worker=new QFutureWatcher<std::optional<ImportRecord>>(this);
    connect(worker,&QFutureWatcher<std::optional<ImportRecord>>::finished,this,[=,this] {
        auto result=worker->result();
        worker->deleteLater();
        if (processing_==token) {processing_.reset();emit processingClipChanged();}
        if (target!=session_) return;
        if (*token) {refresh("已取消处理");return;}
        if (!result || result->frames(fps)<frames) {
            QFile log(stage->filePath("processing.log"));
            if (log.open(QIODevice::ReadOnly)) qWarning().noquote()<<log.read(4096);
            refresh("处理失败，请检查媒体、FFmpeg 能力及磁盘空间");return;
        }
        try {
            auto rec=*result;
            const auto name=QString::fromStdString(rec.assetVersionId)+(video?".mov":".wav");
            const auto dest=QDir(dir).filePath(name);
            if (!QFile::rename(stage->filePath(QFileInfo(path).fileName()),dest)) {refresh("无法保存处理结果，请检查工程目录");return;}
            rec.originalPath=dest.toStdString();
            rec.relativePath=("media/"+name).toStdString();
            rec.alias=label.toStdString();
            rec.shotIndex=nextImportIndex(target->store());
            rec.intent=nlohmann::json{{"sourceAsset",key},{"sourceFrame",source},{"length",length},{"outputFrames",frames},
                {"action",action.toStdString()},{"parameter",parameter},{"keepPitch",pitch},{"freezeSlot",slot}}.dump();
            target->store().upsertAsset(rec);
            ++canvasMediaEdits_;
            if (seq.revision!=target->store().currentRevision()) {refresh("工程已变更，处理结果已放入素材箱");return;}
            std::vector<manduo::Command> ops;
            auto begin=sourceFromFrames(0,fps),end=sourceFromFrames(frames,fps);
            for (const auto& c:members) {
                ops.emplace_back(manduo::ReplaceClip{c.clipId,rec.assetVersionId,begin,end});
                ops.emplace_back(manduo::TrimClip{c.clipId,{c.timeline.begin,c.timeline.begin+frames},begin,end});
                if (!c.transform.keys.empty()) {
                    auto fx=c.transform;
                    fx.keys.clear();
                    // Sample on the same grid as the generated frames. This also
                    // handles reverse holds without changing either original handle.
                    for (int64_t i=0;i<frames;++i) {
                        auto k=manduo::motionAt(c.transform,source+(freeze?slot:reverse?length-1-i:std::min<double>(length-1,i*factor)));
                        k.frame=i;
                        k.easing="linear";
                        fx.keys.push_back(k);
                    }
                    ops.emplace_back(manduo::SetTransform{c.clipId,fx});
                }
            }
            if (!commitOps(std::move(ops),"Process",&seq)) refresh("替换未完成，结果保留在素材箱");
            else refresh(label);
        } catch (const std::exception& ex) {refresh(mapProjectError(QString::fromUtf8(ex.what())));}
    });
    emit processingClipChanged();
    refresh("正在处理 "+label);
    worker->setFuture(QtConcurrent::run([=]()->std::optional<ImportRecord> {
        try {
            auto number=[](double d){return QString::number(d,'f',9);};
            auto input=manduo::pathFromUtf8(origin.toStdString());
            const auto before=manduo::project::sha256File(input);
            if ((expected.size()==64 && before!=expected) || *token) return {};
            const auto hz=fps.toDouble();
            const auto rational=QString::number(fps.num)+"/"+QString::number(fps.den);
            const auto len=number(frames/hz);
            QStringList args{"-nostdin","-v","error","-xerror","-ss",number(start+(freeze?slot/hz:0.)),
                "-t",number((freeze?1:length)/hz),"-i",origin};
            auto encode=[&](const QStringList& params) {
                if (*token) return false;
                QProcess child;
                child.setStandardErrorFile(stage->filePath("processing.log"),QIODevice::Append);
                child.start(ff,params);
                if (!child.waitForStarted(10000)) return false;
                QElapsedTimer clock;
                clock.start();
                while (!child.waitForFinished(100)) {
                    if (*token || child.state()==QProcess::NotRunning || clock.elapsed()>90000+qint64(5000*frames/hz)) {
                        child.kill();child.waitForFinished();return false;
                    }
                }
                return !*token && child.exitStatus()==QProcess::NormalExit && child.exitCode()==0;
            };
            const auto videoOut=audio?stage->filePath("video.mov"):path;
            const auto audioOut=video?stage->filePath("sound.wav"):path;
            if (video) {
                QStringList filters{"fps="+rational};
                if (reverse) filters<<"reverse";
                if (freeze) filters<<"trim=end_frame=1";
                if (speed) filters<<("settb="+QString::number(fps.den)+"/"+QString::number(fps.num*10000))
                                  <<("setpts=floor(N*10000/"+number(factor)+")")<<("fps="+rational+":round=up");
                filters<<("tpad=stop_mode=clone:stop="+QString::number(frames))<<("trim=end_frame="+QString::number(frames))<<"setpts=PTS-STARTPTS";
                auto v=args;
                v<<"-map"<<"0:v:0"<<"-an"<<"-vf"<<filters.join(',')<<"-c:v"<<"libx264"<<"-preset"<<"veryfast"<<"-crf"<<"12"
                 <<"-frames:v"<<QString::number(frames)<<videoOut;
                // FFmpeg reverse buffers its complete input. Reverse bounded
                // source windows and join them from tail to head instead.
                const auto pixels=int64_t(asset->width.value_or(4096))*asset->height.value_or(2160);
                const auto chunk=std::clamp<int64_t>(64*1024*1024/std::max<int64_t>(1,pixels),1,120);
                if (reverse && frames>chunk) {
                    auto file=stage->filePath("parts.txt");
                    v.insert(v.size()-1,"-bf");
                    v.insert(v.size()-1,"0");
                    QFile list(file);
                    if (!list.open(QIODevice::WriteOnly)) return {};
                    for (int64_t end=frames;end>0;) {
                        const auto first=std::max<int64_t>(0,end-chunk);
                        const auto name=QString::number(end)+".mov";
                        auto part=v;
                        part[part.indexOf("-ss")+1]=number(start+first/hz);
                        part[part.indexOf("-t")+1]=number((end-first)/hz);
                        part[part.indexOf("-frames:v")+1]=QString::number(end-first);
                        part.last()=stage->filePath(name);
                        if (!encode(part)) return {};
                        list.write(("file '"+name+"'\nduration "+number((end-first)/hz)+"\n").toUtf8());
                        end=first;
                    }
                    list.close();
                    if (!encode({"-nostdin","-v","error","-xerror","-f","concat","-safe","1","-i",file,"-c","copy",videoOut})) return {};
                } else if (!encode(v)) return {};
            }
            if (audio) {
                QStringList filters{"aresample=48000"};
                if (freeze) filters<<"volume=0";
                if (speed && pitch) filters<<"atempo="+number(factor);
                if (speed && !pitch) filters<<"asetrate="+QString::number(qRound(48000*factor))<<"aresample=48000";
                if (denoise) filters<<"afftdn=nr="+number(parameter);
                if (normalize) filters<<("loudnorm=I="+number(parameter)+":TP=-1.5:LRA=11")<<"aresample=48000";
                filters<<"apad"<<("atrim=duration="+len)<<"asetpts=PTS-STARTPTS";
                auto a=args;
                a<<"-map"<<"0:a:0"<<"-vn"<<"-af"<<filters.join(',')<<"-c:a"<<"pcm_s16le"<<"-t"<<len<<audioOut;
                if (reverse) {
                    a.insert(a.size()-1,"-rf64");
                    a.insert(a.size()-1,"auto");
                }
                if (!encode(a) || (reverse && !reverseStagedPcm(audioOut,*token))) return {};
            }
            if (audio && video && !encode({"-nostdin","-v","error","-xerror","-i",videoOut,"-i",audioOut,
                                           "-map","0:v:0","-map","1:a:0","-c","copy",path})) return {};
            if (*token || manduo::project::sha256File(input)!=before) return {};
            return prepareImport(path);
        } catch (...) {return {};}
    }));
    return true;
}

void Backend::cancelImport() {
    if (importCancel_) {
        *importCancel_ = true;
        importCancel_.reset();
        emit importingChanged();
        emit importRowsFinished(true);
        endThumbBatch();
        if (registered_ && session_) {
            rebuildEngine();
            pullFrames();
            refresh(tr("已停止导入，保留 %1 项").arg(registered_));
        }
        if (std::exchange(pendingDirectory_,false)) emit directoryImportFinished(false,QStringLiteral("已取消导入"));
    }
}

bool Backend::queueImport(const QVariant& urls, int atFrame, const QString& trackId) {
    return queuePaths(urlsToPaths(urls),atFrame,trackId);
}

bool Backend::queuePaths(const QStringList& paths, int atFrame, const QString& trackId,bool fromDirectory) {
    if (paths.isEmpty() || importing() || canvasBusy()) return false;
    if (paths.size()==1 && QFileInfo(paths.front()).isDir()) return importDirectory(paths.front());
    if (!session_ && !createMediaProject(QFileInfo(paths.front()).absolutePath())) return false;
    endThumbBatch();
    const auto target = session_;
    const auto cancel = importCancel_ = std::make_shared<std::atomic_bool>(false);
    emit importingChanged();
    discovered_=int(paths.size());
    registered_=0;
    importIssues_.clear();
    registering_=true;
    const auto dropRevision=atFrame>=0 ? revision() : -1;
    if (!fromDirectory) {
        const auto message = tr("正在分析 %1 项素材").arg(paths.size());
        // A single external drop normally lands immediately. If probing is
        // slow, show the wait only while this exact import is still pending.
        if (atFrame >= 0 && paths.size() == 1) {
            QTimer::singleShot(350, this, [this, cancel, message] {
                if (importCancel_ == cancel && !*cancel) emit importFlowStarted(message);
            });
        } else emit importFlowStarted(message);
    }
    refresh(QStringLiteral("正在读取 %1 项素材").arg(paths.size()));
    struct Batch {
        int count = 0, next = 0;
        QString lastId;
        int binIndex=0;
    };
    auto batch = std::make_shared<Batch>();
    using Job = QFutureWatcher<std::optional<ImportRecord>>;
    auto* job = new Job(this);
    connect(job,&Job::resultReadyAt,this,[this,job,target,batch,cancel](int i) {
        if (*cancel || session_!=target) return;
        try {
            auto item = job->resultAt(i);
            if (!item) {
                importIssues_.append(QVariantMap{{"index",i},{"code","unreadable_media"}});
                emit importSkipped(i,tr("素材无法读取"));
                return;
            }
            auto& rec=*item;
            auto& store = target->store();
            if (!batch->count) {
                batch->next = nextImportIndex(store);
                manduo::project::SearchQuery query;
                query.scope="current";
                query.limit=-1;
                for (const auto& row:store.binPage(query,nlohmann::json::object()))
                    if (row.asset.shotIndex.value_or(100000)<batch->next) ++batch->binIndex;
            }
            rec.shotIndex = batch->next++;
            store.upsertAsset(rec);
            ++canvasMediaEdits_;
            ++batch->count;
            batch->lastId = QString::fromStdString(rec.assetVersionId);
            ++registered_;
            invalidateNames();
            registerImportItem({{"id",batch->lastId},{"index",i},{"discovered",discovered_},{"label",QString::fromStdString(rec.alias)},
                {"kind",QString::fromStdString(rec.kindName())},{"isCurrent",true},
                {"binIndex",batch->binIndex++},{"thumbUrl",QString{}}});
        } catch (const std::exception& e) {
            refresh(QStringLiteral("写入素材失败：%1").arg(QString::fromUtf8(e.what())));
            cancelImport();
        }
    });
    connect(job,&Job::finished,this,[this,job,batch,cancel,target,atFrame,trackId,dropRevision,total=paths.size(),fromDirectory] {
        job->deleteLater();
        if (session_!=target || importCancel_!=cancel) return;
        importCancel_.reset();
        emit importingChanged();
        try {
            if (batch->count) {
                if (!*cancel) selectAsset(batch->lastId);
                rebuildEngine();
                pullFrames();
            }
            if (*cancel) refresh(QStringLiteral("已停止导入，保留 %1 项").arg(batch->count));
            else if (batch->count!=total)
                refresh(QStringLiteral("已导入 %1 项，%2 项无法读取，请检查文件后重试").arg(batch->count).arg(total-batch->count));
            else if (atFrame>=0) {
                if (revision()!=dropRevision) refresh(tr("时间线已变化，请从媒体池重新拖入素材"));
                else if (dropOnTimeline(batch->lastId,atFrame,trackId)) activateMonitor("program");
            } else refresh(QStringLiteral("已导入 %1 项到素材箱").arg(batch->count));
        } catch (const std::exception& e) {
            refresh(QString::fromUtf8(e.what()));
            *cancel=true;
            emit importRowsFinished(true);
            endThumbBatch();
        }
        if (!*cancel) finishImportRows();
        if (fromDirectory && std::exchange(pendingDirectory_,false)) {
            const bool ok=!*cancel && batch->count>0;
            emit directoryImportFinished(ok,ok?QString{}:statusText());
        }
    });
    job->setPendingResultsLimit(8);
    job->setFuture(QtConcurrent::run([paths,cancel,gate=std::exchange(tailGate_,{})](QPromise<std::optional<ImportRecord>>& promise) {
        for (const auto& file : paths) {
            if (gate && &file==&paths.back()) gate->tryAcquire(1,12000);
            if (*cancel || promise.isCanceled()) break;
            std::optional<ImportRecord> rec;
            try { rec=prepareImport(file); } catch (const std::exception&) {}
            if (!*cancel) promise.addResult(std::move(rec));
        }
    }));
    return true;
}

static std::string nextVideoTrackId(const manduo::Sequence& seq) {
    int n = static_cast<int>(seq.videoTracks.size());
    std::string id;
    do {
        ++n;
        id = (seq.sequenceId=="seq-1"?"":seq.sequenceId+"-")+"V"+std::to_string(n);
    } while (manduo::findTrack(seq, id));
    return id;
}

bool Backend::pasteImage(bool timeline,const QString& trackId) {
    auto* cb=QGuiApplication::clipboard();
    const auto* mime=cb ? cb->mimeData() : nullptr;
    if (timeline && (clipsCopiedLast_ || !mime || !mime->hasImage())) return invokeAction("edit.paste");
    if (!session_ || importing()) {
        refresh(importing()?tr("请等待当前导入完成"):tr("请先打开工程"));
        return false;
    }
    const auto image=cb ? cb->image() : QImage{};
    if (image.isNull()) {refresh(tr("剪贴板中没有可读取的图片"));return false;}
    bool registered=false;
    try {
        if (timeline) pause();
        const auto at=playhead_;
        auto& store=session_->store();
        auto seq=timeline ? store.loadSequence(store.resolveSequence()) : manduo::Sequence{};
        const QDir project(projectPath());
        if (!project.mkpath("media")) {refresh(tr("工程媒体目录不可写"));return false;}
        QTemporaryFile png(project.filePath("media/"+tr("截图-")+QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss")+"-XXXXXX.png"));
        if (!png.open() || !image.save(&png,"PNG") || !png.flush()) {
            refresh(tr("无法保存截图，请检查工程目录和磁盘空间"));return false;
        }
        png.close();
        auto rec=prepareImport(png.fileName());
        if (!rec) {refresh(tr("无法读取保存的截图"));return false;}
        rec->relativePath=project.relativeFilePath(png.fileName()).toStdString();
        rec->shotIndex=nextImportIndex(store);
        manduo::project::SearchQuery query;
        query.scope="current";
        query.limit=-1;
        int index=0;
        for (const auto& row:store.binPage(query,nlohmann::json::object()))
            if (row.asset.shotIndex.value_or(100000)<*rec->shotIndex) ++index;
        store.upsertAsset(*rec);
        png.setAutoRemove(false);
        registered=true;
        ++canvasMediaEdits_;
        const auto id=QString::fromStdString(rec->assetVersionId);
        selectAsset(id);
        refresh(tr("截图已存入工程媒体目录"));
        emit imagePasted(id,index);
        if (!timeline) return true;

        const auto frames=rec->frames(seq.frameRate);
        if (at<0 || frames<=0 || at>INT_MAX-frames) {
            refresh(tr("截图已入池，播放头位置超出范围"));return false;
        }
        const manduo::HalfOpenRange range{at,at+frames};
        auto* target=manduo::findTrack(seq,trackId.toStdString());
        if (!target || target->kind!=manduo::TrackKind::Video) {
            target=seq.videoTracks.empty()?nullptr:&seq.videoTracks.front();
            for (auto& track:seq.videoTracks) if (track.target) {target=&track;break;}
        }
        const auto overlaps=[&](const auto& item){return range.overlaps({item.begin,item.end});};
        const bool occupied=!target || target->locked || target->hidden || manduo::hasCollision(*target,range)
            || std::any_of(seq.adjustments.begin(),seq.adjustments.end(),[&](const auto& layer){
                return layer.trackId==target->trackId && overlaps(layer);
            }) || (target==&seq.videoTracks.front() && std::any_of(seq.nested.begin(),seq.nested.end(),overlaps));
        std::vector<manduo::Command> ops;
        const auto track=occupied ? nextVideoTrackId(seq) : target->trackId;
        if (occupied) ops.emplace_back(manduo::AddTrack{track,manduo::TrackKind::Video,-1});
        const auto clip=newClipId("screenshot");
        ops.emplace_back(manduo::InsertClip{track,clip,rec->assetVersionId,range,
            sourceFromFrames(0,seq.frameRate),sourceFromFrames(frames,seq.frameRate),std::nullopt});
        // The renderer already fits to the canvas. Undo only its upscaling.
        manduo::Transform transform;
        transform.scale=std::max({0.01,double(image.width())/seq.width,double(image.height())/seq.height});
        if (transform.scale<1) ops.emplace_back(manduo::SetTransform{clip,transform});
        if (!commitOps(std::move(ops),tr("粘贴截图"),&seq)) {
            refresh(tr("截图已入池，未能上轨：%1").arg(statusText()));return false;
        }
        selectClip(QString::fromStdString(clip));
        setPlayhead(int(at));
        return true;
    } catch (const std::exception& ex) {
        refresh((registered?tr("截图已入池，后续操作失败：%1"):tr("粘贴图片失败：%1")).arg(QString::fromUtf8(ex.what())));
        return false;
    }
}

bool Backend::importFiles(const QStringList& paths) {
    try {
    if (!session_) {
        refresh(tr("请先打开或新建工程"));
        return false;
    }
    auto& store = session_->store();
    int n = 0;
    int nextShot = nextImportIndex(store);
    QString lastId;
    for (const auto& raw : paths) {
        auto prepared = prepareImport(raw);
        if (!prepared) continue;
        auto& rec = *prepared;
        rec.shotIndex = nextShot++;
        store.upsertAsset(rec);
        lastId = QString::fromStdString(rec.assetVersionId);
        n++;
    }
    if (n == 0) {
        refresh(QStringLiteral("无法读取素材，请检查文件或重新关联"));
        return false;
    }
    canvasMediaEdits_ += n;
    selectAsset(lastId);
    rebuildEngine();
    pullFrames();
    refresh(QStringLiteral("已导入 %1 项到素材箱").arg(n));
    return true;
    } catch (const std::exception& ex) {
        refresh(QStringLiteral("导入失败：%1").arg(QString::fromUtf8(ex.what())));
        return false;
    }
}

bool Backend::importUrls(const QVariant& urls) {
    try {
        return importFiles(urlsToPaths(urls));
    } catch (const std::exception& ex) {
        refresh(QStringLiteral("导入失败：%1").arg(QString::fromUtf8(ex.what())));
        return false;
    }
}


namespace {
constexpr int kBinThumbW = 272;
constexpr int kBinThumbH = 153;

QString thumbIndexPath(const QString& dir) { return dir + "/index.json"; }

QJsonObject loadThumbIndex(const QString& dir) {
    QFile f(thumbIndexPath(dir));
    if (!f.open(QIODevice::ReadOnly)) return {};
    const auto doc = QJsonDocument::fromJson(f.readAll());
    return doc.isObject() ? doc.object() : QJsonObject{};
}

void saveThumbIndex(const QString& dir, const QJsonObject& obj) {
    QDir().mkpath(dir);
    QSaveFile f(thumbIndexPath(dir));
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    f.commit();
}

QJsonObject sourceFingerprint(const QString& mediaPath, const QString& sha256 = {}) {
    QJsonObject o;
    o.insert("path", QDir::fromNativeSeparators(mediaPath));
    const QFileInfo fi(mediaPath);
    o.insert("size", fi.exists() ? static_cast<qint64>(fi.size()) : 0);
    o.insert("mtime", fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : 0);
    if (!sha256.isEmpty()) o.insert("sha256", sha256);
    return o;
}

bool samePathSizeMtime(const QJsonObject& cached, const QJsonObject& now) {
    return !cached.isEmpty() && !now.isEmpty()
        && cached.value("path").toString() == now.value("path").toString()
        && cached.value("size").toInteger() == now.value("size").toInteger()
        && cached.value("mtime").toInteger() == now.value("mtime").toInteger();
}

QString computeFileSha(const QString& mediaPath) {
    if (mediaPath.isEmpty() || !QFileInfo::exists(mediaPath)) return {};
    return QString::fromStdString(manduo::project::sha256File(std::filesystem::path(mediaPath.toStdWString())));
}

// Fresh if path+mtime+size still match, or the bytes still hash to the cached sha256 (moved/copied file).
bool fingerprintFresh(const QJsonObject& cached, const QString& mediaPath) {
    if (cached.isEmpty() || mediaPath.isEmpty()) return false;
    if (samePathSizeMtime(cached, sourceFingerprint(mediaPath))) return true;
    const auto shaC = cached.value("sha256").toString();
    if (shaC.isEmpty()) return false;
    return shaC == computeFileSha(mediaPath);
}
}  // namespace

QString Backend::thumbCacheDir() const {
    if (!session_) return {};
    return QString::fromStdWString((session_->store().root() / "cache" / "thumbs").wstring());
}

static QString waveRoute(const manduo::AudioParams& route) {
    if (route.audioStreamIndex==0 && route.channel=="stereo") return {};
    return QString::number(route.audioStreamIndex)+"/"+QString::fromStdString(route.channel);
}

QString Backend::cachedThumbUrl(const manduo::project::AssetVersionRecord& rec) const {
    const auto dir = thumbCacheDir();
    if (dir.isEmpty()) return {};
    const auto id = QString::fromStdString(rec.assetVersionId);
    const auto idx = loadThumbIndex(dir);
    const auto entry = idx.value(id).toObject();
    if (entry.isEmpty() || entry.value("appearance").toString()!=("wave3/"+skinToken("accent"))) return {};
    if (rec.kind==manduo::project::MediaKind::Audio &&
        entry.value("audioRoute").toString()!=waveRoute(sourceRoute(rec.assetVersionId))) return {};
    const auto fileName = entry.value("file").toString(id + ".png");
    const auto png = dir + "/" + fileName;
    if (!QFileInfo::exists(png) || QFileInfo(png).size() < 32) return {};
    QString mediaPath;
    if (rec.originalPath) mediaPath = QString::fromStdString(*rec.originalPath);
    if (!mediaPath.isEmpty() && !fingerprintFresh(entry, mediaPath)) return {};
    return QUrl::fromLocalFile(png).toString() + "?t=" + QString::number(QFileInfo(png).lastModified().toMSecsSinceEpoch());
}

QString Backend::assetThumbPath(const QString& assetVersionId) const {
    if (!session_ || assetVersionId.isEmpty()) return {};
    const auto dir = thumbCacheDir();
    const auto idx = loadThumbIndex(dir);
    const auto fileName = idx.value(assetVersionId).toObject().value("file").toString(assetVersionId + ".png");
    const auto png = dir + "/" + fileName;
    return QFileInfo::exists(png) ? png : QString{};
}

#ifdef MANDUO_HAS_MEDIA
static QImage waveform(const QString& path, const QString& hash, QSize size, const QString& accent,
                       manduo::SourceTime from={},manduo::SourceTime to={},bool timeline=false,
                       int offset=0,int fullWidth=0,const manduo::AudioParams& route={},
                       const std::vector<double>& columnSeconds={}) {
    const auto streams=manduo::media::probeAudioStreams(manduo::pathFromUtf8(path.toStdString()));
    const auto stream=manduo::media::streamNumber(streams,route);
    if (stream<0) return {};
    const auto info=QFileInfo(path);
    const auto identity=path+"|"+hash+"|"+QString::number(info.size())+"|"+QString::number(info.lastModified().toMSecsSinceEpoch());
    const auto values=manduo::media::audioEnvelope(manduo::pathFromUtf8(path.toStdString()),identity.toStdString(),
                                                  size.width(),from,to,stream,offset,fullWidth,route.channel=="stereo"?-1:route.channel=="left"?0:1,
                                                  columnSeconds);
    if (values.empty()) return {};
    QImage image(size,timeline ? QImage::Format_ARGB32_Premultiplied : QImage::Format_RGB32);
    image.fill(timeline ? QColor(Qt::transparent) : QColor("#161c23"));
    QPainter paint(&image);
    QColor ink(accent),soft(ink);
    soft.setAlpha(timeline ? 165 : 100);
    const int middle=size.height()/2;
    const double scale=std::max(1,middle-2)*.95;
    // The timeline draws its own gain line. Compress only the display range,
    // retaining the difference between the outer peaks and the solid RMS body.
    const auto pixels = [&](double level) {
        level=std::max(0.,level);
        return qRound(scale*(timeline ? std::sqrt(level) : level));
    };
    if (!timeline) {
        paint.setPen(soft);
        paint.drawLine(0,middle,size.width()-1,middle);
    }
    for (int x=0;x<size.width() && x<int(values.size());++x) {
        const auto& v=values[x];
        if (!v.count || v.squares==0) continue;
        const int high=pixels(v.high), low=pixels(-v.low);
        if (timeline && !high && !low) continue;
        paint.setPen(soft);
        paint.drawLine(x,middle-high,x,middle+low);
        const int body=pixels(v.rms());
        paint.setPen(ink);
        paint.drawLine(x,middle-std::min(high,body),x,middle+std::min(low,body));
    }
    return image;
}
#endif

static bool generateThumb(const manduo::project::AssetVersionRecord& rec, const QString& dir,
                          manduo::Rational fps,const QString& accent,const manduo::AudioParams& route,
                          std::shared_ptr<ThumbnailSchedule> schedule={}) {
    QString mediaPath;
    if (rec.originalPath) mediaPath = QString::fromStdString(*rec.originalPath);
    if (mediaPath.isEmpty() || !QFileInfo::exists(mediaPath)) return false;
    QImage img(kBinThumbW, kBinThumbH, QImage::Format_RGB888);
    img.fill(QColor("#090a0c"));
    bool painted = false;
#ifdef MANDUO_HAS_MEDIA
    if (rec.kind?rec.kind==manduo::project::MediaKind::Audio:looksAudioPath(mediaPath)) {
        img=waveform(mediaPath,QString::fromStdString(rec.sha256.value_or("")),{kBinThumbW*3,kBinThumbH*3},
                     accent,{},{},false,0,0,route);
        painted=!img.isNull();
    } else {
        ThumbnailSchedule::Decode background(schedule);
        if (!background.continueWork()) return false;
        manduo::media::Engine engine;
        auto* media_=&engine;
        if (engine.prepareSource(kBinThumbW,kBinThumbH,fps)) {
            const auto fsPath = std::filesystem::path(mediaPath.toStdWString());
            int w = 0, h = 0;
            std::vector<uint8_t> rgb;
            const int64_t frames[] = {12, 1, 0, 24};
            for (int64_t fr : frames) {
                if (!media_->getMediaFrameRgb(fsPath, fr, w, h, rgb, kBinThumbW, kBinThumbH)) continue;
                if (w <= 0 || h <= 0 || rgb.size() < static_cast<size_t>(w) * h * 3) continue;
                QImage tile(rgb.data(), w, h, w * 3, QImage::Format_RGB888);
                img = tile.copy().scaled(kBinThumbW, kBinThumbH, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
                if (img.width() != kBinThumbW || img.height() != kBinThumbH) {
                    QImage canvas(kBinThumbW, kBinThumbH, QImage::Format_RGB888);
                    canvas.fill(QColor("#090a0c"));
                    QPainter p(&canvas);
                    p.drawImage((kBinThumbW - img.width()) / 2, (kBinThumbH - img.height()) / 2, img);
                    p.end();
                    img = canvas;
                }
                painted = true;
                break;
            }
        }
    }
#endif
    if (!painted) return false;
    QDir().mkpath(dir);
    const auto id = QString::fromStdString(rec.assetVersionId);
    const auto hash=computeFileSha(mediaPath);
    const auto selected=waveRoute(route);
    const auto config="wave3|"+id+"|"+hash+"|"+QString::fromStdString(fps.toString())+"|"+QString::number(kBinThumbW)+"|"+accent
        +(selected.isEmpty()?QString{}:"|"+selected);
    const auto fileName=QString::fromLatin1(QCryptographicHash::hash(config.toUtf8(),QCryptographicHash::Sha256).toHex())+".png";
    const auto png = dir + "/" + fileName;
    QSaveFile output(png);
    if (!output.open(QIODevice::WriteOnly) || !img.save(&output,"PNG") || !output.commit()) return false;
    QLockFile guard(dir+"/index.lock");
    if (!guard.tryLock(1000)) return false;
    auto idx = loadThumbIndex(dir);
    auto entry = sourceFingerprint(mediaPath, hash);
    entry.insert("file", fileName);
    entry.insert("appearance","wave3/"+accent);
    if (!selected.isEmpty()) entry.insert("audioRoute",selected);
    idx.insert(id, entry);
    saveThumbIndex(dir, idx);
    return true;
}

bool Backend::writeAssetThumb(const manduo::project::AssetVersionRecord& rec) {
    if (!session_ || rec.assetVersionId.empty()) return false;
    return generateThumb(rec,thumbCacheDir(),{session_->store().frameRateNum(),session_->store().frameRateDen()},skinToken("accent"),
                         rec.kind==manduo::project::MediaKind::Audio?sourceRoute(rec.assetVersionId):manduo::AudioParams{});
}

namespace {
QString binDetails(double seconds, int width, int height, double fps, qint64 bitrate, qint64 bytes) {
    QStringList parts;
    if (seconds>0 && seconds<1e12) {
        const auto cs=qMax<qint64>(1,qRound64(seconds*100));
        QString time=QStringLiteral("%1:%2").arg(cs/6000%60,2,10,QChar('0')).arg(cs/100%60,2,10,QChar('0'));
        if (cs>=360000) time=QString::number(cs/360000)+":"+time;
        if (cs%100) time+=QStringLiteral(".%1").arg(cs%100,2,10,QChar('0'));
        parts << time;
    }
    if (width>0 && height>0) parts << QStringLiteral("%1×%2").arg(width).arg(height);
    if (fps>0) parts << QString::number(fps,'g',5)+" fps";
    const double rate=bitrate>0 ? double(bitrate) : seconds>0 ? bytes*8.0/seconds : 0;
    if (rate>0) {
        const auto label=rate>=1e6 ? QString::number(rate/1e6,'g',3)+" Mb/s"
                                   : QString::number(rate/1e3,'g',3)+" kb/s";
        parts << (bitrate>0 ? label : QStringLiteral("总约 ")+label);
    }
    return parts.join(QStringLiteral(" · "));
}
}

void Backend::requestBinInfo(const QString& id,bool visible) {
    binInfoQueue_.removeAll(id);
    if (!visible || id.isEmpty()) return;
    binInfoQueue_.append(id);
    QTimer::singleShot(0,this,&Backend::nextBinInfo);
}

void Backend::nextBinInfo() {
#ifdef MANDUO_HAS_MEDIA
    if (binInfoRunning_ || !session_) return;
    while (!binInfoQueue_.isEmpty()) {
        const auto id=binInfoQueue_.takeFirst();
        const auto rec=session_->store().getAsset(id.toStdString());
        if (!rec || !rec->originalPath || rec->kind==manduo::project::MediaKind::Image) continue;
        const auto path=QString::fromStdString(*rec->originalPath);
        const QFileInfo file(path);
        if (!file.isFile()) continue;
        const auto bytes=file.size();
        const auto key=path+"|"+QString::number(bytes)+"|"+QString::number(file.lastModified().toMSecsSinceEpoch());
        if (const auto cached=binInfoCache_.object(key)) {
            emit binInfoReady(id,*cached);
            continue;
        }
        binInfoRunning_=true;
        auto* task=new QFutureWatcher<QString>(this);
        connect(task,&QFutureWatcher<QString>::finished,this,[this,task,id,key,rec,session=session_] {
            binInfoRunning_=false;
            task->deleteLater();
            const auto info=task->result();
            if (!info.isEmpty() && session==session_) {
                binInfoCache_.insert(key,new QString(info));
                const auto latest=session_->store().getAsset(id.toStdString());
                if (latest && latest->originalPath==rec->originalPath && latest->sha256==rec->sha256)
                    emit binInfoReady(id,info);
            }
            nextBinInfo();
        });
        task->setFuture(QtConcurrent::run([path,bytes]()->QString {
            try {
                auto info=manduo::media::probeLocal(std::filesystem::path(path.toStdWString()));
                if (!info.video && !info.audio) return {};
                if (std::abs(info.rotation)%180==90) std::swap(info.width,info.height);
                return binDetails(info.duration*info.timeBase.toDouble(),info.width,info.height,
                                  info.measuredFps,info.streamBitRate,bytes);
            } catch (...) { return {}; }
        }));
        break;
    }
#endif
}

void Backend::requestThumb(const QString& id,bool visible) {
    if (id.isEmpty()) return;
    if (!visible) {
        if (thumbUsers_.value(id)<=1) {
            thumbUsers_.remove(id);
            thumbQueue_.removeAll(id);
        } else --thumbUsers_[id];
        return;
    }
    if (++thumbUsers_[id]==1) {
        thumbQueue_.append(id);
        QTimer::singleShot(0,this,&Backend::nextThumb);
    }
}

void Backend::nextThumb() {
    if (thumbRunning_ || !session_) return;
    while (!thumbQueue_.isEmpty()) {
        const auto id=thumbQueue_.takeFirst();
        const auto rec=session_->store().getAsset(id.toStdString());
        if (!rec || !thumbUsers_.contains(id)) {finishImportThumb(id,{}); continue;}
        auto url=cachedThumbUrl(*rec);
        if (!url.isEmpty()) { emit thumbReady(id,url);finishImportThumb(id,url);continue; }
        const auto dir=thumbCacheDir();
        const auto accent=skinToken("accent");
        const manduo::Rational fps{session_->store().frameRateNum(),session_->store().frameRateDen()};
        auto* task=new QFutureWatcher<bool>(this);
        thumbRunning_=true;
        connect(task,&QFutureWatcher<bool>::finished,this,[=,this] {
            thumbRunning_=false;
            task->deleteLater();
            QString ready;
            if (task->result() && session_ && dir==thumbCacheDir() && thumbUsers_.contains(id)) {
                const auto latest=session_->store().getAsset(id.toStdString());
                if (latest && latest->originalPath==rec->originalPath && latest->sha256==rec->sha256)
                {
                    const auto url=ready=cachedThumbUrl(*latest);
                    emit thumbReady(id,url);
                    if (id==selectedAssetId_ && id==audioDemand_ && !url.isEmpty()) {
                        sourceFrame_=QImage(QUrl(url).toLocalFile());
                        publishMonitorFrame(false,sourceFrame_);
                        emit framesChanged();
                    }
                }
            }
            if (dir==thumbCacheDir()) finishImportThumb(id,ready);
            nextThumb();
        });
        const auto route=rec->kind==manduo::project::MediaKind::Audio?sourceRoute(rec->assetVersionId):manduo::AudioParams{};
        task->setFuture(QtConcurrent::run([rec,dir,fps,accent,route,schedule=thumbnails_] {
            try { return generateThumb(*rec,dir,fps,accent,route,schedule); } catch (...) { return false; }
        }));
        break;
    }
}

QString Backend::existingThumbUrl(const QString& id) const {
    if (!session_ || id.isEmpty()) return {};
    const auto rec = session_->store().getAsset(id.toStdString());
    return rec ? cachedThumbUrl(*rec) : QString{};
}

QString Backend::assetThumbUrl(const QString& assetVersionId) {
    if (!session_ || assetVersionId.isEmpty()) return {};
    const auto rec = session_->store().getAsset(assetVersionId.toStdString());
    if (!rec) return {};
    auto url = cachedThumbUrl(*rec);
    if (!url.isEmpty()) return url;
    if (writeAssetThumb(*rec)) return cachedThumbUrl(*rec);
    return {};
}


void Backend::minimizeMainWindow()
{
#ifdef _WIN32
    for (auto* w : QGuiApplication::topLevelWindows()) {
        if (!w || !w->isVisible() || w->visibility() == QWindow::Minimized) continue;
        ShowWindow(reinterpret_cast<HWND>(w->winId()), SW_MINIMIZE);
        return;
    }
#endif
    for (auto* w : QGuiApplication::topLevelWindows()) {
        if (w && w->isVisible()) { w->showMinimized(); return; }
    }
}

QString Backend::ensureBinThumbs() {
    QJsonObject out;
    int generated = 0, reused = 0, failed = 0;
    out.insert("dir", thumbCacheDir());
    if (!session_) {
        out.insert("ok", false);
        out.insert("generated", 0);
        out.insert("reused", 0);
        out.insert("failed", 0);
        return QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Compact));
    }
    QDir().mkpath(thumbCacheDir());
    manduo::project::SearchQuery q;
    q.scope = "all";
    q.limit = 400;
    for (const auto& hit : session_->store().search(q)) {
        auto rec = session_->store().getAsset(hit.assetVersionId);
        if (!rec) continue;
        if (!cachedThumbUrl(*rec).isEmpty()) {
            reused++;
            continue;
        }
        if (writeAssetThumb(*rec)) generated++;
        else failed++;
    }
    out.insert("ok", true);
    out.insert("generated", generated);
    out.insert("reused", reused);
    out.insert("failed", failed);
    return QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Compact));
}

QStringList Backend::binDirectories() const {
    QStringList paths;
    if (session_) for (const auto& path:session_->store().binDirectories()) paths<<QString::fromStdString(path);
    return paths;
}

static QString selectionKey(const QString& path) {
    return "binSelection/"+QString::fromLatin1(QCryptographicHash::hash(path.toUtf8(),QCryptographicHash::Sha256).toHex());
}

QStringList Backend::binSelection() const {
    QStringList ids;
    if (session_) {
        const auto saved=layoutValue(selectionKey(projectPath()),QStringList{}).toStringList();
        for (const auto& id:saved) if (session_->store().getAsset(id.toStdString())) ids<<id;
    }
    return ids;
}

void Backend::saveBinSelection(const QStringList& ids) {
    if (session_) setLayoutValue(selectionKey(projectPath()),ids);
}

bool Backend::editBin(const QStringList& ids,const QString& action,const QString& value) {
    if (!session_ || (ids.empty() && action!="mkdir" && action!="moveDirectory" && action!="rmdir")) return false;
    try {
        auto& store=session_->store();
        if (action=="locate") {
            auto file=store.getAsset(ids.front().toStdString());
            if (file && file->originalPath) {
                const QFileInfo info(QString::fromStdString(*file->originalPath));
                if (info.exists() && QDesktopServices::openUrl(QUrl::fromLocalFile(info.absolutePath()))) return true;
            }
            refresh(QStringLiteral("找不到文件，请重新链接"));
            return false;
        }
        if (action=="refs") {
            QStringList refs;
            const auto current=viewSequence().sequenceId;
            bool located=false;
            for (const auto& id:store.sequenceIds()) {
            auto seq=store.loadSequence(id);
            for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks})
                for (const auto& track:*tracks) for (const auto& c:track.clips) {
                    if (!ids.contains(QString::fromStdString(c.assetVersionId))) continue;
                    if (!located && id==current) {
                        located=true;
                        setPlayhead(int(c.timeline.begin));
                        selectClip(QString::fromStdString(c.clipId));
                    }
                    refs << QString::fromStdString((seq.name.empty()?id:seq.name)+"/"+track.trackId)+"@"+QString::number(c.timeline.begin);
                }
            }
            refresh(refs.empty()?QStringLiteral("未在时间线使用"):refs.join("  "));
            return !refs.empty();
        }
        std::vector<manduo::Id> keys;
        for (const auto& id:ids) keys.push_back(id.toStdString());
        auto r=store.editBin(keys,action.toStdString(),value.trimmed().toStdString(),QUuid::createUuid().toString().toStdString());
        invalidateNames();
        if (r.ok && action=="remove" && ids.contains(selectedAssetId_)) selectAsset({});
        refresh(r.ok?QStringLiteral("已更新素材箱"):QString::fromStdString(r.error->message));
        return r.ok;
    } catch (const manduo::project::SqliteError& e) {
        refresh(projectWriteFailure(e));
        return false;
    } catch (const std::exception& ex) { refresh(QString::fromUtf8(ex.what())); return false; }
}

static void insertAssetNames(const manduo::project::ProjectStore::BinItem& item,QJsonObject& o) {
    const auto* rec=&item.asset;
    const auto alias=QString::fromStdString(rec->alias).trimmed();
    const auto original=QString::fromStdString(item.importedAlias).trimmed();
    auto title=QString::fromStdString(item.nodeTitle).trimmed();
    if (title==QString::fromStdString(rec->assetVersionId)) title.clear();
    const auto local=alias==original && !title.isEmpty() ? title : alias;
    o.insert("alias",local);
    o.insert("nodeTitle",title);
    if (!title.isEmpty() && !local.isEmpty() && local!=title && local!=QString::fromStdString(rec->assetVersionId))
        title+=" · "+local;
    if (title.isEmpty() && local!=QString::fromStdString(rec->assetVersionId)) title=local;
    if (title.isEmpty() && rec->originalPath) {
        title=QFileInfo(QString::fromStdString(*rec->originalPath)).completeBaseName();
        if (rec->sha256 && title.compare(QString::fromStdString(*rec->sha256),Qt::CaseInsensitive)==0)
            title=QString::fromStdString(rec->assetVersionId);
    }
    o.insert("displayName",title.isEmpty()?QString::fromStdString(rec->kindName()):title);
}

#include "BackendImport.inc"

QString Backend::exchangeDirectory() {
    auto parent=nativePickFolder(L"选择时间线交接包的上级目录");
    return parent.isEmpty()?QString():QDir(parent).filePath("Manduo-"+QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz"));
}
void Backend::cancelWorkspaceTool(const QString& tool) {
    if(auto token=toolTokens_.value(tool)) token->store(true);
}
bool Backend::runWorkspaceTool(const QString& tool,const QString& request) {
#ifdef MANDUO_HAS_MEDIA
    if(!session_ || toolTokens_.contains(tool)) return false;
    manduo::Id target;
    try {target=session_->store().resolveSequence();}
    catch (const std::exception&) {refresh(tr("请重新选择序列"));return false;}
    const auto session=session_;
    const auto token=std::make_shared<std::atomic_bool>(false);
    toolTokens_.insert(tool,token);
    auto* watcher=new QFutureWatcher<QString>(this);
    connect(watcher,&QFutureWatcher<QString>::finished,this,[this,tool,watcher,session,request,target]{
        watcher->deleteLater();
        toolTokens_.remove(tool);
        const auto output=session==session_ && session->store().sequenceIds().front()==target ? watcher->result() : QStringLiteral(R"({"ok":false,"code":"project_changed"})");
        auto args=QJsonDocument::fromJson(request.toUtf8()).object();
        auto action=args.value("action").toString();
        if (QJsonDocument::fromJson(output.toUtf8()).object().value("ok").toBool() &&
            ((tool=="multicam" && (action=="commit" || action=="switch")) ||
             (tool=="revert" && args.value("mode").toString()=="commit"))) {
            refresh(QStringLiteral("时间线已更新"));
            rebuildEngine();
        }
        if(tool=="multicam") emit multicamFinished(output);
        else emit workspaceToolFinished(tool,output);
    });
    watcher->setFuture(QtConcurrent::run([session,token,tool,request,target]()->QString {
        using namespace manduo::application;
        try {
            if(token->load()) return QStringLiteral(R"({"ok":false,"code":"cancelled"})");
            auto args=nlohmann::json::parse(request.toStdString());
            if (args.contains("sequenceId") && args.at("sequenceId")!=target)
                return QStringLiteral(R"({"ok":false,"code":"sequence_changed"})");
            if (tool!="exchange") args["sequenceId"]=target;
            nlohmann::json result;
            if(tool=="multicam") result=multicam(session->store(),args,token.get());
            else if(tool=="history") result=editHistory(session->store(),args);
            else if(tool=="revert") result=revertEdit(session->store(),args);
            else if(tool=="exchange") result=timelineExchange(session->store(),args,token.get());
            else throw std::runtime_error("Unknown operation");
            return QString::fromStdString(result.dump());
        } catch(const std::exception& e) {
            qWarning()<<"workspace tool"<<tool<<e.what();
            return QStringLiteral(R"({"ok":false,"code":"operation_failed","message":"操作未完成，请检查工程和素材后重试"})");
        }
    }));
    return true;
#else
    return false;
#endif
}

QString Backend::assetDisplayName(const QString& id) const {
    if (!session_ || id.isEmpty()) return {};
    if (auto it=displayNames_.constFind(id);it!=displayNames_.cend()) return it.value();
    const auto matches=session_->store().binPage({},{{"assetVersionId",id.toStdString()}});
    if (matches.empty()) return {};
    QJsonObject names;
    insertAssetNames(matches.front(),names);
    const auto title=names.value("displayName").toString();
    displayNames_.insert(id,title);
    return title;
}

QString Backend::binJson(const QString& scope, const QString& text,int limit,int offset,const QString& filters) const {
    QJsonArray arr;
    if (!session_) return QStringLiteral("[]");
    manduo::project::SearchQuery q;
    q.text = text.toStdString();
    q.scope = scope.isEmpty() ? "all" : scope.toStdString();
    q.limit=limit;
    q.offset=offset;
    const auto opts=nlohmann::json::parse(filters.toStdString(),nullptr,false);
    if (!opts.is_object()) return "[]";
    const manduo::Rational fps{session_->store().frameRateNum(),session_->store().frameRateDen()};
    for (const auto& item:session_->store().binPage(q,opts)) {
        QJsonObject o;
        const auto* rec=&item.asset;
        o.insert("assetVersionId",QString::fromStdString(rec->assetVersionId));
        insertAssetNames(item,o);
        o.insert("favorite",item.favorite);
        o.insert("folder",QString::fromStdString(item.folder));
        o.insert("directory",QString::fromStdString(item.directory));
        QJsonArray tags;
        for (const auto& t:item.tags) tags.append(QString::fromStdString(t));
        o.insert("tags",tags);
        o.insert("references",item.refs);
        o.insert("hasPrompt", rec->hasPrompt);
        o.insert("hasDialogue", rec->hasDialogue);
        if (!rec->promptPreview.empty()) o.insert("promptPreview", QString::fromStdString(rec->promptPreview));
        if (!rec->sceneSummary.empty()) o.insert("sceneSummary", QString::fromStdString(rec->sceneSummary));
        if (!rec->roleSummary.empty()) o.insert("roleSummary", QString::fromStdString(rec->roleSummary));
        if (!rec->moodSummary.empty()) o.insert("moodSummary", QString::fromStdString(rec->moodSummary));
        if (rec->shotIndex) o.insert("shotIndex",*rec->shotIndex);
        {
            o.insert("isCurrent", rec->isCurrent);
            o.insert("mediaKind",QString::fromStdString(rec->kindName()));
            o.insert("hasAudio",rec->kind ? QJsonValue(rec->hasAudio) : QJsonValue(QJsonValue::Null));
            o.insert("available",rec->originalPath && QFileInfo::exists(QString::fromStdString(*rec->originalPath)));
            o.insert("versionLabel", rec->isCurrent ? QStringLiteral("当前") : QStringLiteral("历史"));
            if (rec->originalPath) o.insert("path", QString::fromStdString(*rec->originalPath));
            if (rec->keywords) o.insert("keywords", QString::fromStdString(*rec->keywords));
            if (rec->mood) o.insert("mood", QString::fromStdString(*rec->mood));
            if (rec->intent) o.insert("intent", QString::fromStdString(*rec->intent));
            o.insert("durationFrames", rec->frames(fps));
            const double seconds=rec->kind && rec->kind!=manduo::project::MediaKind::Image
                ? rec->durationTicks*rec->timeBase.toDouble() : 0;
            o.insert("mediaDetails",binDetails(seconds,rec->width.value_or(0),rec->height.value_or(0),
                                               0,0,rec->byteSize.value_or(0)));
            const auto thumb = cachedThumbUrl(*rec);
            if (!thumb.isEmpty()) o.insert("thumbUrl", thumb);
        }
        arr.append(o);
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

bool Backend::dropOnTimeline(const QString& assetId, int atFrame, const QString& trackId) {
    if (!assetId.isEmpty() && assetId != selectedAssetId_) selectAsset(assetId);
    emit selectionChanged();
    return insertAssetAt(selectedAssetId_, atFrame, 0, trackId);
}

bool Backend::importAndDropUrls(const QVariant& urls, int atFrame, const QString& trackId) {
    const auto paths = urlsToPaths(urls);
    if (paths.isEmpty()) {
        refresh(tr("请拖入本地素材文件"));
        return false;
    }
    try {
        if (!importFiles(paths)) return false;
        // selectedAssetId_ is the last imported item
        return dropOnTimeline(selectedAssetId_, atFrame, trackId);
    } catch (const std::exception& ex) {
        refresh(QStringLiteral("导入失败：%1").arg(QString::fromUtf8(ex.what())));
        return false;
    }
}

bool Backend::arrangeByShot() {
    if (!session_) {
        refresh("Open or create a project first");
        return false;
    }
    auto& store = session_->store();
    if (store.sequenceIds().empty()) {
        refresh(tr("请先选择序列"));
        return false;
    }
    auto seq = store.loadSequence(store.sequenceIds().front());
    auto* dest = pickTrack(seq, {}, false);
    if (!dest) {
        refresh("No unlocked video track");
        return false;
    }
    manduo::project::SearchQuery q;
    q.scope = "current";
    q.limit = -1;
    auto candidates=[&] {
        std::vector<manduo::project::SearchHit> rows;
        for (const auto& item:store.binPage(q,nlohmann::json::object()))
            rows.push_back({item.asset.assetVersionId,item.asset.alias,{},item.asset.shotIndex});
        std::erase_if(rows,[&](const auto& hit) {
            const auto r=store.getAsset(hit.assetVersionId);
            return !r || !r->originalPath || !QFileInfo::exists(QString::fromStdString(*r->originalPath))
                || (r->kind ? r->kind!=manduo::project::MediaKind::Video : !looksVideoPath(QString::fromStdString(*r->originalPath)))
                || r->frames(seq.frameRate)<=0;
        });
        if (rows.size()>200) rows.resize(200);
        return rows;
    };
    auto hits=candidates();
    if (hits.empty()) {q.scope="all";hits=candidates();}
    if (hits.empty()) {
        refresh("Bin has no assets to lay by shot");
        return false;
    }
    std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) {
        const int sa = a.shotIndex.value_or(100000);
        const int sb = b.shotIndex.value_or(100000);
        if (sa != sb) return sa < sb;
        return a.alias < b.alias;
    });
    auto* audioDest = pickTrack(seq, {}, true);
    std::vector<manduo::Command> ops;
    for (const auto& clip : dest->clips) ops.emplace_back(manduo::DeleteClip{clip.clipId});
    if (audioDest && audioDest->kind == manduo::TrackKind::Audio) {
        for (const auto& clip : audioDest->clips) ops.emplace_back(manduo::DeleteClip{clip.clipId});
    }
    int at = 0;
    int i = 0;
    int laidVideo = 0;
    for (const auto& hit : hits) {
        auto rec = store.getAsset(hit.assetVersionId);
        if (!rec) continue;
        const int dur = rec->frames(seq.frameRate);
        if (dur <= 0) continue;
        manduo::HalfOpenRange timeline{at, at + dur};
        const auto srcStart = sourceFromFrames(0, seq.frameRate);
        const auto srcEnd = sourceFromFrames(dur, seq.frameRate);
        {
            std::optional<std::string> link;
            if (rec && (!rec->kind || rec->hasAudio) && audioDest && audioDest->kind == manduo::TrackKind::Audio && !audioDest->locked)
                link = "lnk-shot-" + std::to_string(i);
            ops.emplace_back(manduo::InsertClip{dest->trackId, newClipId("shot") + "-" + std::to_string(i++),
                                                  hit.assetVersionId, timeline, srcStart, srcEnd, link});
            ++laidVideo;
            if (link)
                ops.emplace_back(manduo::InsertClip{audioDest->trackId, newClipId("shot-a") + "-" + std::to_string(i++),
                                                      hit.assetVersionId, timeline, srcStart, srcEnd, link});
        }
        at += dur;
    }
    if (!laidVideo || !commitOps(std::move(ops), "Arrange by shot")) return false;
    playhead_ = 0;
    emit playheadChanged();
    refresh(QStringLiteral("Laid %1 shot(s) on the main video track").arg(laidVideo));
    return true;
}

bool Backend::addVideoTrack() {
    if (!session_ || session_->store().sequenceIds().empty()) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto id=nextVideoTrackId(seq);
    return commitOps({manduo::AddTrack{id, manduo::TrackKind::Video, -1}}, "Add video track");
}

bool Backend::addAudioTrack() {
    if (!session_ || session_->store().sequenceIds().empty()) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    int n = static_cast<int>(seq.audioTracks.size());
    std::string id;
    do {
        ++n;
        id = (seq.sequenceId=="seq-1"?"":seq.sequenceId+"-")+"A"+std::to_string(n);
    } while (manduo::findTrack(seq, id));
    return commitOps({manduo::AddTrack{id, manduo::TrackKind::Audio, -1}}, "Add audio track");
}

bool Backend::unlinkSelected() {
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) {
        refresh("Select a linked clip first");
        return false;
    }
    if (!target->linkGroupId) {
        refresh("Selected clip is not linked");
        return false;
    }
    return commitOps({manduo::UnlinkClip{target->clipId}}, "Unlink");
}

#ifdef _WIN32
static QString nativeOpenJsonFile(QWindow* owner,bool captions=false)
{
    std::wstring buf(32768, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner ? reinterpret_cast<HWND>(owner->winId()) : nativeDialogOwnerHwnd();
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.lpstrFilter = captions?L"字幕文件\0*.srt;*.vtt\0":L"Canvas JSON\0*.json\0All files\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
    ofn.lpstrTitle = captions?L"导入字幕":L"\u5bfc\u5165\u753b\u5e03 JSON";
    if (!GetOpenFileNameW(&ofn)) return {};
    return QString::fromWCharArray(buf.c_str());
}
#else
static QString nativeOpenJsonFile(QWindow*,bool=false) { return {}; }
#endif

QString Backend::chooseCanvasFile()
{
    return nativeOpenJsonFile(QGuiApplication::focusWindow());
}

bool Backend::importCanvasPrompt()
{
    const auto path = chooseCanvasFile();
    if (path.isEmpty()) return false;
    return importCanvasFile(path);
}

QVariantList Backend::canvasProjects() const
{
    QVariantList projects;
    const auto storage = canvasProjectsPath();
    if (storage.isEmpty()) return projects;
    const QDir directory(storage);
    QMap<QString, int> nameCounts;
    for (const auto& entry : directory.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name)) {
        const auto id = entry.fileName();
        if (!isCanvasProjectId(id)) continue;
        try {
            const auto name = QString::fromStdString(manduo::project::ProjectStore::readCanvasProjectName(
                manduo::pathFromUtf8(entry.absoluteFilePath().toStdString())));
            if (name.isEmpty()) continue;
            ++nameCounts[name];
            projects.append(QVariantMap{{"id", id}, {"name", name}, {"active", projectPath() == entry.absoluteFilePath()}});
        } catch (const std::exception&) {
            qWarning("Could not read canvas project %s", qPrintable(id));
        }
    }
    for (auto& item : projects) {
        auto project = item.toMap();
        const auto name = project.value("name").toString();
        if (nameCounts.value(name) > 1) {
            project.insert("name", name + QStringLiteral(" · ") + project.value("id").toString().left(8));
            item = project;
        }
    }
    return projects;
}

bool Backend::switchCanvasProject(const QString& id)
{
    const auto storage = canvasProjectsPath();
    if (storage.isEmpty() || !isCanvasProjectId(id)) return false;
    const auto path = QDir(storage).filePath(id);
    if (projectPath() == path) return true;
    try {
        activateProject(manduo::application::SessionRegistry::instance().openExisting(
            manduo::pathFromUtf8(path.toStdString())));
        return true;
    } catch (const std::exception&) {
        qWarning("Could not switch to canvas project %s", qPrintable(id));
        return false;
    }
}

bool Backend::openCanvasFile(const QString& path)
{
    QFile source(path);
    const auto storage = canvasProjectsPath();
    if (storage.isEmpty() || !source.open(QIODevice::ReadOnly)) return false;
    const auto bytes = source.readAll();
    const auto snapshot = QJsonDocument::fromJson(bytes).object();
    if (snapshot.value("versions").toArray().isEmpty()) return false;
    if (snapshot.contains("projectId")) return openHostCanvas(path);
    const auto canvas = snapshot.value("canvasId").toString();
    const auto identity = canvas.isEmpty()
        ? QJsonArray{QStringLiteral("json"), QFileInfo(source).canonicalFilePath()}
        : QJsonArray{QStringLiteral("json"), snapshot.value("canvasKind"), canvas, snapshot.value("episodeId")};
    const auto id = QString::fromLatin1(QCryptographicHash::hash(
        QJsonDocument(identity).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
    const auto name = canvasProjectName(snapshot,QFileInfo(source).completeBaseName());
    const auto directory = QDir(storage).filePath(id);
    const auto root = manduo::pathFromUtf8(directory.toStdString());
    endThumbBatch();
    emit importFlowStarted(QStringLiteral("正在导入画布素材"));
    try {
        auto& registry = manduo::application::SessionRegistry::instance();
        auto next = QFileInfo::exists(QDir(directory).filePath("project.manduo"))
            ? registry.openExisting(root)
            : registry.create(root, id.toStdString(), name.toStdString(), manduo::Rational{25, 1});
        manduo::project::CanvasImportResult report;
        if (!next->store().importCanvas(nlohmann::json::parse(bytes.constBegin(), bytes.constEnd()),false,nullptr,&report)) {
            emit importThumbsPrepared({});
            return false;
        }
        if (session_ == next) {
            rebuildEngine();
            refresh(QStringLiteral("已更新画布素材"));
        } else {
            activateProject(std::move(next));
        }
        prepareImportThumbs(canvasIds(report));
        appSettings().remove("hiddenSnapshots/"+id);
        return true;
    } catch (const std::exception&) {
        emit importThumbsPrepared({});
        qWarning("Could not import canvas project %s", qPrintable(id));
        return false;
    }
}

namespace {
using CanvasSession = std::shared_ptr<manduo::application::Session>;

QString readCanvasGeneration(const QString& directory) {
    QFile pointer(QDir(directory).filePath("current"));
    if (!pointer.exists()) return {};
    if (!pointer.open(QIODevice::ReadOnly))
        throw std::runtime_error("无法读取已保存工程");
    const auto generation = QString::fromLatin1(pointer.readAll()).trimmed();
    if (QUuid::fromString(generation).isNull())
        throw std::runtime_error("已保存工程索引无效");
    return generation;
}

QString canvasSaveDirectory(const QString& id) {
    const auto storage = canvasProjectsPath();
    if (storage.isEmpty()) throw std::runtime_error("无法定位默认保存目录");
    return QDir(storage).filePath("canvas-saves/" + id);
}

QJsonObject retainHostMedia(const QJsonObject& snapshot, const QString& mediaRoot) {
    auto document = snapshot;
    auto versions = document.value("versions").toArray();
    QDir().mkpath(mediaRoot);
    for (qsizetype index = 0; index < versions.size(); ++index) {
        auto row = versions.at(index).toObject();
        const auto version = row.value("assetVersionId").toString();
        const auto original = row.value("mediaPath").toString();
        if (!isCanvasProjectId(version) || original.isEmpty()) continue;
        QFile file(original);
        const auto suffix = QFileInfo(original).suffix();
        const auto target = QDir(mediaRoot).filePath(version + "." + suffix);
        bool retained = QFileInfo(target).size() > 0;
        if (!retained && file.open(QIODevice::ReadOnly) && file.size() > 0) {
            const auto expected = file.size();
            QSaveFile copy(target);
            if (copy.open(QIODevice::WriteOnly)) {
                qint64 written = 0;
                while (!file.atEnd()) {
                    const auto chunk = file.read(1024 * 1024);
                    if (chunk.isEmpty() || copy.write(chunk) != chunk.size()) break;
                    written += chunk.size();
                }
                retained = written == expected && copy.commit();
            }
        }
        if (retained) row.insert("mediaPath", target);
        versions.replace(index, row);
    }
    document.insert("versions", versions);
    return document;
}

struct LiveImportResult {
    manduo::project::CanvasImportResult report;
    int count{0};
    manduo::canvas_sync::LiveMediaMap map;
    manduo::canvas_sync::RetainStats stats;
    QString fingerprint;
    QString error;
};

LiveImportResult importLiveCanvasCached(const CanvasSession& session,const QJsonObject& snapshot,
                                        const manduo::canvas_sync::SnapshotSignature& signature) {
    LiveImportResult out;
    const auto project = QString::fromStdString(manduo::pathToUtf8(session->root()));
    out.fingerprint = signature.contentFingerprint;
    auto retained = manduo::canvas_sync::retainLiveMediaContentAddressed(snapshot, project, signature);
    if (!retained.error.isEmpty()) {
        out.error = retained.error;
        return out;
    }
    out.map = retained.map;
    out.stats = retained.stats;
    std::unordered_map<std::string, manduo::project::LiveMediaBinding> live;
    for (const auto& [id, entry] : retained.map) {
        manduo::project::LiveMediaBinding binding;
        binding.relativePath = entry.relativePath.toStdString();
        binding.sha256 = entry.sha256.toStdString();
        binding.byteSize = entry.byteSize;
        binding.originalPath = entry.originalPath.toStdString();
        binding.available = entry.available;
        binding.replaceUnreferenced = entry.available;
        live.emplace(id, std::move(binding));
    }
    const auto bytes = QJsonDocument(retained.snapshot).toJson(QJsonDocument::Compact);
    out.count = session->store().importCanvas(
        nlohmann::json::parse(bytes.constBegin(), bytes.constEnd()), true, &live, &out.report);
    return out;
}

bool sessionMediaMatchesFingerprint(const CanvasSession& session, const QJsonObject& snapshot,
                                    const QString& appliedFingerprint,
                                    const manduo::canvas_sync::SnapshotSignature& signature) {
    if (!session || appliedFingerprint.isEmpty()) return false;
    if (signature.contentFingerprint != appliedFingerprint) return false;
    for (const auto& value : snapshot.value(QStringLiteral("versions")).toArray()) {
        const auto row = value.toObject();
        const auto id = row.value(QStringLiteral("assetVersionId")).toString();
        if (id.isEmpty()) continue;
        const auto asset = session->store().getAsset(id.toStdString());
        if (!asset) return false;
        if (!row.value(QStringLiteral("isCurrent")).toBool()) continue;
        const auto mediaPath = row.value(QStringLiteral("mediaPath")).toString();
        if (mediaPath.isEmpty()) continue;
        if (!asset->originalPath || !QFileInfo(QString::fromStdString(*asset->originalPath)).isFile())
            return false;
        const auto& expected = signature.byVersion.at(id.toStdString());
        if (!expected.readable || expected.sha256.isEmpty()) return false;
        if (!asset->sha256 || QString::fromStdString(*asset->sha256) != expected.sha256) return false;
    }
    return true;
}
}

void Backend::startCanvasBridge(const QString& directory) {
    canvasBridge_ = directory;
    connect(&canvasPoll_, &QTimer::timeout, this, &Backend::readCanvasReply, Qt::UniqueConnection);
    syncCanvas();
}

bool Backend::canSaveCanvas() const {
    return isManagedCanvas();
}

bool Backend::canvasDirty() const {
    if (!isManagedCanvas()) return false;
    return revision() != savedCanvasRevision_ || canvasMediaEdits_ != savedCanvasMediaEdits_;
}

QString Backend::syncDiagJson() const {
    QJsonObject o;
    o.insert(QStringLiteral("importCalls"), syncImportCalls_);
    o.insert("sourceHashes", syncSourceHashes_);
    o.insert("cacheHashes", syncCacheHashes_);
    o.insert(QStringLiteral("mediaCopyFiles"), syncMediaCopyFiles_);
    o.insert(QStringLiteral("mediaCopyBytes"), syncMediaCopyBytes_);
    o.insert(QStringLiteral("rebuildCalls"), syncRebuildCalls_);
    o.insert(QStringLiteral("hotHits"), syncHotHits_);
    o.insert(QStringLiteral("coldHits"), syncColdHits_);
    o.insert(QStringLiteral("fullSyncs"), syncFullSyncs_);
    o.insert(QStringLiteral("appliedFingerprint"), appliedContentFingerprint_);
    o.insert(QStringLiteral("liveCanvasId"), liveCanvasId_);
    o.insert(QStringLiteral("status"), status_);
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void Backend::resetSyncDiagCounters() {
    syncImportCalls_ = 0;
    syncSourceHashes_ = 0;
    syncCacheHashes_ = 0;
    syncMediaCopyFiles_ = 0;
    syncMediaCopyBytes_ = 0;
    syncRebuildCalls_ = 0;
    syncHotHits_ = 0;
    syncColdHits_ = 0;
    syncFullSyncs_ = 0;
}

void Backend::syncCanvas() {
    if (canvasBusy() || importing() || libraryCleaning_ || !canvasLinked() || !pendingCanvas_.isEmpty() || pendingSwitch_.purpose != SwitchPurpose::None) return;
    endThumbBatch();
    canvasRequest_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto capPath=QDir(canvasBridge_).filePath(canvasRequest_ + ".cap.json");
    QSaveFile cap(capPath);
    const auto bytes=QJsonDocument(QJsonObject{{"requestId",canvasRequest_},{"canvasSchemaVersions",QJsonArray{1,2}},{"confirmProgress",true}}).toJson(QJsonDocument::Compact);
    if (!cap.open(QIODevice::WriteOnly) || cap.write(bytes)!=bytes.size() || !cap.commit()) {
        canvasRequest_.clear();
        refresh(QStringLiteral("无法请求画布素材，请重试"));
        return;
    }
    QSaveFile request(QDir(canvasBridge_).filePath("request"));
    const auto id = canvasRequest_.toLatin1();
    if (!request.open(QIODevice::WriteOnly) || request.write(id) != id.size() || !request.commit()) {
        QFile::remove(capPath);
        canvasRequest_.clear();
        refresh(QStringLiteral("请从比格熊打开剪辑台后同步"));
        return;
    }
    approvedCanvas_.clear();
    syncActivity_ = {};
    syncIdle_.start();
    emit importFlowStarted(QStringLiteral("正在识别画布"));
    showSyncProgress(QStringLiteral("正在识别画布…"));
    canvasPoll_.start(100);
    emit canvasWorkflowChanged();
    refresh(QStringLiteral("正在同步画布…"));
}

void Backend::showSyncProgress(const QString& text) {
    syncProgress_ = text;
    emit syncProgressChanged();
}

void Backend::endCanvasRequest(bool aborted) {
    canvasPoll_.stop();
    if (!canvasRequest_.isEmpty()) for (const auto suffix : {".cap.json", ".progress.json", ".accept"})
        QFile::remove(QDir(canvasBridge_).filePath(canvasRequest_ + suffix));
    canvasRequest_.clear();
    showSyncProgress({});
    if (aborted) emit importThumbsPrepared({});
    emit canvasWorkflowChanged();
}

void Backend::checkFirstSync(const QJsonObject& canvas, bool preview) {
    const auto id = canvas.value("projectId").toString();
    if (!isCanvasProjectId(id)) {
        endCanvasRequest();
        refresh(QStringLiteral("画布标识无效，请重新同步"));
        return;
    }
    canvasPoll_.stop();
    firstSync_ = canvas;
    syncPreview_ = preview;
    const auto saved = [&] {
        if (canvasProjectsPath().isEmpty()) return false;
        const auto path=manduo::library::projectPath(id);
        if (!path.isEmpty() && QFileInfo(path+"/library.json").isFile()) return true;
        if (QFileInfo(QDir(canvasProjectsPath()).filePath(id + "/project.manduo")).isFile()) return true;
        const QDir root(canvasSaveDirectory(id));
        QFile pointer(root.filePath("current"));
        if (!pointer.open(QIODevice::ReadOnly)) return false;
        const auto gen = QString::fromLatin1(pointer.readAll()).trimmed();
        return !QUuid::fromString(gen).isNull() && QFileInfo(root.filePath(gen + "/project.manduo")).isFile();
    };
    if (appSettings().value("syncedCanvas/" + id).toBool() || saved()) {
        answerSync(true);
        return;
    }
    showSyncProgress(QStringLiteral("等待确认同步"));
    emit canvasWorkflowChanged();
    emit confirmFirstSync(canvas.value("name").toString());
}

void Backend::answerSync(bool accept) {
    if (firstSync_.isEmpty()) return;
    auto canvas = std::exchange(firstSync_, {});
    if (!accept) {
        endCanvasRequest();
        refresh(QStringLiteral("已取消同步"));
        return;
    }
    approvedCanvas_ = canvas.value("projectId").toString();
    if (!syncPreview_) {
        showSyncProgress({});
        emit canvasWorkflowChanged();
        acceptCanvasSnapshot(canvas);
        return;
    }
    QSaveFile consent(QDir(canvasBridge_).filePath(canvasRequest_ + ".accept"));
    if (!consent.open(QIODevice::WriteOnly) || !consent.commit()) {
        endCanvasRequest();
        refresh(QStringLiteral("无法确认，请重新同步"));
        return;
    }
    showSyncProgress(QStringLiteral("正在读取画布…"));
    syncActivity_.lastMs = syncIdle_.elapsed();
    canvasPoll_.start(100);
}

void Backend::readCanvasReply() {
    QFile reply(QDir(canvasBridge_).filePath(canvasRequest_ + ".json"));
    if (!reply.open(QIODevice::ReadOnly)) {
        QFile progress(QDir(canvasBridge_).filePath(canvasRequest_ + ".progress.json"));
        if (progress.open(QIODevice::ReadOnly)) {
            const auto packet = progress.readAll();
            const auto event = QJsonDocument::fromJson(packet).object();
            if (syncActivity_.advance(event, syncIdle_.elapsed())) {
                if (event.contains("projectId")) {
                    checkFirstSync(event, true);
                    return;
                }
                const auto label = event["phase"].toString() == "scan"
                    ? QStringLiteral("扫描节点 %1/%2")
                    : QStringLiteral("检查文件 %1/%2 · 失败 ") + QString::number(event["failed"].toInt());
                showSyncProgress(label.arg(event["done"].toInt()).arg(event["total"].toInt()));
            }
        }
        if (!syncActivity_.expired(syncIdle_.elapsed())) return;
        endCanvasRequest();
        refresh(QStringLiteral("10 分钟无进展，请重新同步"));
        return;
    }
    const auto response = QJsonDocument::fromJson(reply.readAll()).object();
    endCanvasRequest(false);
    reply.remove();
    if (response.contains("error") || !response.contains("canvas")) {
        emit importThumbsPrepared({});
        refresh(response.value("error").toString(QStringLiteral("画布响应无效，请重新同步")));
        return;
    }
    if (response.value("canvas").isNull()) {
        emit importThumbsPrepared({});
        refresh(QStringLiteral("请先在比格熊打开画布，再点同步画布"));
        return;
    }
    if (response.value("canvas").isObject()) {
        const auto canvas = response.value("canvas").toObject();
        if (approvedCanvas_.isEmpty()) checkFirstSync(canvas, false);
        else if (approvedCanvas_ == canvas.value("projectId").toString()) acceptCanvasSnapshot(canvas);
        else {
            emit importThumbsPrepared({});
            refresh(QStringLiteral("画布已切换，请重新同步"));
        }
    } else {
        emit importThumbsPrepared({});
        refresh(response.value("error").toString(QStringLiteral("无法读取画布素材")));
    }
}

static bool validCanvasDocument(const QJsonObject& snapshot, bool live) {
    try {
        const auto raw=QJsonDocument(snapshot).toJson(QJsonDocument::Compact);
        manduo::project::validateCanvas(nlohmann::json::parse(raw.constBegin(),raw.constEnd()),live);
        return true;
    } catch (const std::exception&) { return false; }
}

void Backend::acceptCanvasSnapshot(const QJsonObject& snapshot) {
    const auto id = snapshot.value("projectId").toString();
    if (!isCanvasProjectId(id) || !validCanvasDocument(snapshot,true)) {
        emit importThumbsPrepared({});
        refresh(QStringLiteral("画布素材清单无效"));
        return;
    }
    pendingCanvas_ = snapshot;
    if (id != liveCanvasId_ && (isCanvasProjectId(liveCanvasId_) || canvasDirty())) {
        if (pendingSwitch_.purpose != SwitchPurpose::None) {
            refresh(QStringLiteral("请先完成当前的工程切换或保存确认"));
            pendingCanvas_ = {};
            emit importThumbsPrepared({});
            return;
        }
        pendingSwitch_.purpose = SwitchPurpose::Sync;
        pendingSwitch_.serial = ++switchSerial_;
        pendingSwitch_.sourceRoot = projectPath();
        pendingSwitch_.rememberRecent = false;
        emit confirmCanvasChange(projectName(), QStringLiteral("sync"));
        return;
    }
    switchToPendingCanvas();
}

void Backend::switchToPendingCanvas() {
    if (pendingCanvas_.isEmpty()) return;
    const auto snapshot = std::exchange(pendingCanvas_, {});
    const auto id = snapshot.value("projectId").toString();
    const auto name = canvasProjectName(snapshot,QStringLiteral("画布 · ") + id.left(8));
    const bool same = session_ && id == liveCanvasId_;
    const auto target = manduo::library::projectPath(id);
    const bool preserveEdits = same && canvasDirty();
    emit importFlowStarted(QStringLiteral("正在同步画布 · %1 个版本").arg(snapshot["versions"].toArray().size()));
    const auto jobSerial = ++syncJobSerial_;
    syncJobExpected_ = jobSerial;
    canvasJob_ = true;
    emit canvasWorkflowChanged();
    refresh(QStringLiteral("正在同步画布…"));
    struct Result {
        CanvasSession session;
        int count = 0;
        int availableCurrent = 0;
        QString firstPlayable;
        QString error;
        QString status;
        QString fingerprint;
        QString graphFingerprint;
        QString summary;
        enum class Branch { Hot, Cold, Full } branch{Branch::Full};
        int mediaCopyFiles{0};
        int sourceHashes{0};
        int cacheHashes{0};
        std::shared_ptr<QLockFile> lease;
        QStringList ids;
        qint64 mediaCopyBytes{0};
        bool skipRebuild{false};
    };
    auto* job = new QFutureWatcher<Result>(this);
    connect(job, &QFutureWatcher<Result>::finished, this, [this, job, same, id, name, jobSerial, legacy=snapshot.value("schemaVersion").toInt()==1] {
        const auto result = job->future().takeResult();
        job->deleteLater();
        showSyncProgress({});
        if (jobSerial != syncJobExpected_) {
            emit importThumbsPrepared({});
            canvasJob_ = false;
            emit canvasWorkflowChanged();
            return;
        }
        canvasJob_ = false;
        emit canvasWorkflowChanged();
        if (!result.error.isEmpty()) {
            refresh(result.error);
            emit importThumbsPrepared({});
            return;
        }
        syncSourceHashes_ += result.sourceHashes;
        syncCacheHashes_ += result.cacheHashes;

        syncMediaCopyFiles_ += result.mediaCopyFiles;
        syncMediaCopyBytes_ += result.mediaCopyBytes;
        if (result.branch == Result::Branch::Hot) {
            ++syncHotHits_;
        } else if (result.branch == Result::Branch::Cold) {
            ++syncColdHits_;
        } else {
            ++syncFullSyncs_;
            ++syncImportCalls_;
        }
        if (!same) {
            activateProject(result.session,result.lease);
            savedCanvasRevision_ = revision();
            savedCanvasMediaEdits_ = canvasMediaEdits_;
        }
        if (!result.fingerprint.isEmpty()) appSettings().setValue("syncedCanvas/" + id, true);
        liveCanvasId_ = id;
        liveCanvasName_ = name;
        canvasName_ = name;
        invalidateNames();
        appliedContentFingerprint_ = result.fingerprint;
        appliedGraphFingerprint_ = result.fingerprint.isEmpty()?QString{}:result.graphFingerprint;
        const bool selectPreview = selectedAssetId_.isEmpty() && !result.firstPlayable.isEmpty();

        if (!result.skipRebuild) {
            ++syncRebuildCalls_;
            rebuildEngine();
        }
        if (selectPreview) selectAsset(result.firstPlayable);
        const auto status = result.summary.isEmpty() ? result.status : result.status + " · " + result.summary;
        refresh(legacy ? status + QStringLiteral(" · 当前比格熊版本仅支持同步视频") : status);
        prepareImportThumbs(result.ids);
    });
    struct Progress {
        std::mutex lock;
        QString message;
    };
    auto progress = std::make_shared<Progress>();
    auto* timer = new QTimer(job);
    connect(timer, &QTimer::timeout, this, [this, progress, jobSerial] {
        if (!canvasJob_ || jobSerial != syncJobExpected_) return;
        QString message;
        {
            std::lock_guard guard(progress->lock);
            message = std::exchange(progress->message, {});
        }
        if (!message.isEmpty()) showSyncProgress(message);
    });
    timer->start(120);
    showSyncProgress((snapshot["episodeContext"].isObject() ? QStringLiteral("正在读取剧集内容 · %1 个版本")
        : QStringLiteral("正在读取画布信息 · %1 个版本")).arg(snapshot["versions"].toArray().size()));
    const QString applied = appliedContentFingerprint_;
    const QString appliedGraph = appliedGraphFingerprint_;
    job->setFuture(QtConcurrent::run([snapshot, id, name, target, current = same ? session_ : CanvasSession{}, applied, appliedGraph, same, preserveEdits, progress]() -> Result {
        manduo::canvas_sync::ProgressScope scope([progress](const QString& message) {
            std::lock_guard guard(progress->lock);
            progress->message = message;
        });
        try {
            Result result;
            if (!same) result.lease=manduo::library::acquire(id);
            const auto signature = manduo::canvas_sync::buildSnapshotSignature(snapshot, true);
            result.sourceHashes = signature.sourceHashes;
            result.fingerprint = signature.contentFingerprint;
            result.graphFingerprint=signature.graphFingerprint;

            // Validate live packet before any cache hit.
            if (snapshot.value(QStringLiteral("partial")).toBool(false))
                throw std::runtime_error("partial_snapshot_cannot_refresh");
            if (snapshot.contains(QStringLiteral("nextPageToken"))
                && snapshot.value(QStringLiteral("nextPageToken")).isString()
                && !snapshot.value(QStringLiteral("nextPageToken")).toString().isEmpty())
                throw std::runtime_error("partial_snapshot_cannot_refresh");
            if (snapshot.contains(QStringLiteral("page")) && snapshot.value(QStringLiteral("page")).toInt(0) > 0)
                throw std::runtime_error("partial_snapshot_cannot_refresh");

            auto fillAvailability = [&](const CanvasSession& session) {
                for (const auto& value : snapshot.value(QStringLiteral("versions")).toArray()) {
                    const auto version = value.toObject();
                    if (!version.value(QStringLiteral("isCurrent")).toBool()) continue;
                    const auto assetId = version.value(QStringLiteral("assetVersionId")).toString();
                    const auto asset = session->store().getAsset(assetId.toStdString());
                    if (!asset || !asset->originalPath
                        || !QFileInfo(QString::fromStdString(*asset->originalPath)).isFile())
                        continue;
                    ++result.availableCurrent;
                    if (result.firstPlayable.isEmpty()) result.firstPlayable = assetId;
                }
                result.count = snapshot.value(QStringLiteral("versions")).toArray().size();
            };

            auto next=current;
            auto& registry=manduo::application::SessionRegistry::instance();
            const auto working=manduo::pathFromUtf8(target.toStdString());
            if (!next && QFileInfo(target+"/project.manduo").isFile()) {
                next=registry.openExisting(working);
                if (next->projectId()!=id.toStdString()) throw std::runtime_error("画布标识与项目不符");
            }
            if (next) {
                const auto manifest=manduo::canvas_sync::readManifest(id);
                const auto fingerprint=same ? applied : manifest["fingerprint"].toString();
                if (sessionMediaMatchesFingerprint(next,snapshot,fingerprint,signature)
                    && manduo::canvas_sync::mediaMatches(manifest,signature,result.cacheHashes)) {
                    result.session=next;
                    result.branch=same?Result::Branch::Hot:Result::Branch::Cold;
                    result.skipRebuild=true;
                    fillAvailability(next);
                    result.status=QStringLiteral("内容未变，已复用缓存 · %1 个文件").arg(result.count);
                    return result;
                }
            } else {
                // Seed an existing user's last explicit save only on first adoption.
                const auto directory=canvasSaveDirectory(id);
                QLockFile lock(QDir(directory).filePath("project.lock"));
                if (QDir(directory).exists() && !lock.tryLock(10000))
                    throw std::runtime_error("工程正在保存，请重试");
                const auto generation=readCanvasGeneration(directory);
                const auto prior=generation.isEmpty()?QDir(canvasProjectsPath()).filePath(id)
                                                     :QDir(directory).filePath(generation);
                if (QFileInfo(prior+"/project.manduo").isFile()) {
                    registry.openExisting(manduo::pathFromUtf8(prior.toStdString()))->store().saveAs(working);
                    next=registry.openExisting(working);
                } else {
                    next=registry.create(working,id.toStdString(),name.toStdString(),{25,1});
                }
            }
            auto imported=importLiveCanvasCached(next,snapshot,signature);
            if (!imported.error.isEmpty()) throw std::runtime_error(imported.error.toStdString());
            result.session = next;
            result.count = imported.count;
            result.mediaCopyFiles = imported.stats.copiedFiles;
            result.mediaCopyBytes = imported.stats.copiedBytes;
            const auto failures=std::max<qsizetype>(imported.report.issues.size(),
                imported.stats.missing + snapshot["unavailable"].toArray().size());
            result.summary = QStringLiteral("复制 %1 · 复用 %2 · 失败 %3")
                .arg(imported.stats.copiedFiles).arg(imported.stats.reusedFiles)
                .arg(failures);
            result.fingerprint = imported.fingerprint.isEmpty() ? result.fingerprint : imported.fingerprint;
            result.branch = Result::Branch::Full;
            fillAvailability(next);
            result.count=imported.count;
            result.status = result.count == 0
                ? QStringLiteral("当前画布没有可用素材")
                : QStringLiteral("已同步 %1 个版本，%2 条当前素材可用").arg(result.count).arg(result.availableCurrent);

            const bool metadataOnly=same && !appliedGraph.isEmpty() && appliedGraph==signature.graphFingerprint
                && !imported.stats.copiedFiles;
            result.skipRebuild=!same || metadataOnly;
            if (!preserveEdits) manduo::library::captureBaseline(target,next);
            manduo::library::registerProject(id,name,QStringLiteral("比格熊画布"));
            if (!metadataOnly) result.ids=canvasIds(imported.report);
            if (failures) {
                result.status=QStringLiteral("已同步 %1 个版本，%2 项未更新，请检查来源素材").arg(result.count).arg(failures);
                result.fingerprint.clear();
                QFile::remove(target+"/cache/sync.json");
            } else {
                manduo::canvas_sync::publishManifest(signature,imported.map);
            }
            return result;
        } catch (const std::exception& error) {
            Result result;
            result.error = QStringLiteral("同步失败：%1").arg(QString::fromUtf8(error.what()));
            return result;
        }
    }));
}

void Backend::saveCanvas() {
    if (canvasBusy() || !canSaveCanvas()) return;
    const auto id = liveCanvasId_.isEmpty() ? projectId() : liveCanvasId_;
    const auto name = projectName();
    const auto revisionAtStart = revision();
    const auto mediaEditsAtStart = canvasMediaEdits_;
    canvasJob_ = true;
    emit canvasWorkflowChanged();
    refresh(QStringLiteral("正在保存「%1」…").arg(name));
    auto* job = new QFutureWatcher<QString>(this);
    connect(job, &QFutureWatcher<QString>::finished, this, [this, job, revisionAtStart, mediaEditsAtStart, name] {
        const auto error = job->result();
        job->deleteLater();
        canvasJob_ = false;
        emit canvasWorkflowChanged();
        if (!error.isEmpty()) {
            pendingCanvas_ = {};
            if (pendingSwitch_.savingContinuation)
                clearPendingSwitch();
            refresh(error);
            return;
        }
        savedCanvasRevision_ = revisionAtStart;
        savedCanvasMediaEdits_ = mediaEditsAtStart;
        refresh(QStringLiteral("已保存「%1」").arg(name));
        if (pendingSwitch_.purpose != SwitchPurpose::None || !pendingCanvas_.isEmpty()) {
            if (canvasDirty()) {
                QString purpose = QStringLiteral("switch");
                if (pendingSwitch_.purpose == SwitchPurpose::Close) purpose = QStringLiteral("close");
                else if (pendingSwitch_.purpose == SwitchPurpose::Sync) purpose = QStringLiteral("sync");
                emit confirmCanvasChange(projectName(), purpose);
            } else {
                finishCanvasChange();
            }
        }
    });
    job->setFuture(QtConcurrent::run([id, target = session_]() -> QString {
        try {
            const auto directory = canvasSaveDirectory(id);
            if (!QDir().mkpath(directory)) throw std::runtime_error("无法创建保存目录");
            QLockFile lock(QDir(directory).filePath("project.lock"));
            if (!lock.tryLock(10000)) throw std::runtime_error("工程正在保存，请重试");
            const auto previous = readCanvasGeneration(directory);
            QTemporaryDir stage(QDir(directory).filePath("staging-XXXXXX"));
            if (!stage.isValid()) throw std::runtime_error("无法创建保存副本");
            const auto generation = QUuid::createUuid().toString(QUuid::WithoutBraces);
            const auto path = manduo::pathFromUtf8(stage.path().toStdString());
            target->store().saveAs(path);
            {
                auto saved = manduo::project::ProjectStore::open(path);
                saved.collectMedia();
                saved.checkpoint();
            }
            if (!QDir().rename(stage.path(), QDir(directory).filePath(generation)))
                throw std::runtime_error("无法发布保存副本");
            QSaveFile pointer(QDir(directory).filePath("current"));
            const auto bytes = generation.toLatin1();
            if (!pointer.open(QIODevice::WriteOnly) || pointer.write(bytes) != bytes.size() || !pointer.commit())
                throw std::runtime_error("无法更新保存进度");
            manduo::library::captureBaseline(QString::fromStdString(manduo::pathToUtf8(target->root())),target);
            if (!previous.isEmpty()) QDir(QDir(directory).filePath(previous)).removeRecursively();
            return {};
        } catch (const std::exception& error) {
            return QStringLiteral("保存失败：%1").arg(QString::fromUtf8(error.what()));
        }
    }));
}

bool Backend::requestCanvasClose() {
    if (canvasBusy()) return false;
    if (pendingSwitch_.purpose == SwitchPurpose::OpenDir || pendingSwitch_.purpose == SwitchPurpose::CreateDir) {
        // Directory picker / leave-confirm abandoned: never keep the close button dead.
        clearPendingSwitch();
        refresh(QStringLiteral("已取消工程切换"));
    }
    if (pendingSwitch_.purpose != SwitchPurpose::None) return false;
    if (!canvasDirty()) return true;
    pendingSwitch_.purpose = SwitchPurpose::Close;
    pendingSwitch_.serial = ++switchSerial_;
    pendingSwitch_.sourceRoot = projectPath();
    pendingSwitch_.rememberRecent = false;
    emit confirmCanvasChange(projectName(), QStringLiteral("close"));
    return false;
}

void Backend::finishCanvasChange() {
    continuePendingSwitch();
}

QStringList Backend::recoveryPoints() const {
    if (!session_) return {};
    QDir folder(QDir(projectPath()).filePath(".recovery"));
    QStringList entries;
    const QRegularExpression pattern("^r[0-9]{17}-[0-9a-f]{32}$");
    for (const auto& item : folder.entryInfoList(QDir::Dirs|QDir::NoDotAndDotDot|QDir::NoSymLinks,QDir::Name|QDir::Reversed)) {
        if (!pattern.match(item.fileName()).hasMatch()) continue;
        QFileInfo db(QDir(item.filePath()).filePath("project.manduo"));
        if (db.isFile() && !db.isSymLink()) entries.push_back(item.fileName());
    }
    return entries;
}

void Backend::saveRecoveryPoint(bool automatic) {
    if (!session_ || recoveryBusy_ || canvasBusy()) return;
    const auto target = session_;
    const auto rev = revision();
    const auto edits = canvasMediaEdits_;
    if (automatic && rev==lastRecoveryRevision_ && edits==lastRecoveryEdits_) return;
    const auto id = "r" + QDateTime::currentDateTimeUtc().toString("yyyyMMddhhmmsszzz") + "-" +
        QUuid::createUuid().toString(QUuid::Id128);
    const auto root = QDir(projectPath()).filePath(".recovery");
    if (QFileInfo(root).isSymLink()) return;
    const auto directory = QDir(root).filePath(id);
    auto* job = new QFutureWatcher<QString>(this);
    recoveryBusy_ = true;
    if (!automatic) refresh(QStringLiteral("正在创建恢复点"));
    connect(job,&QFutureWatcher<QString>::finished,this,[=,this] {
        auto error = job->result();
        job->deleteLater();
        recoveryBusy_ = false;
        if (target!=session_) return;
        if (!error.isEmpty()) { refresh(mapProjectError(error)); return; }
        lastRecoveryRevision_=rev;
        lastRecoveryEdits_=edits;
        const auto points = recoveryPoints();
        // Delete only the app-created database, never a directory tree or user media.
        for (int i=5;i<points.size();++i) {
            QDir old(QDir(root).filePath(points[i]));
            if (old.entryList(QDir::AllEntries|QDir::NoDotAndDotDot|QDir::Hidden).size()!=1) continue;
            if (old.remove("project.manduo")) QDir(root).rmdir(points[i]);
        }
        if (!automatic) refresh(QStringLiteral("已创建恢复点"));
        emit recoveryChanged();
    });
    job->setFuture(QtConcurrent::run([target,directory]() -> QString {
        try {
            target->store().saveRecovery(manduo::pathFromUtf8(directory.toStdString()));
            return {};
        } catch (const std::exception& e) { return QString::fromUtf8(e.what()); }
    }));
}

#include "BackendPortable.inc"

void Backend::relinkPrompt() {
    if (!session_ || canvasBusy()) return;
    const auto root=nativePickFolder(L"查找与丢失或变更的素材内容一致的文件");
    if (root.isEmpty()) return;
    auto target=session_;
    auto token=relinkCancel_=std::make_shared<std::atomic_bool>(false);
    canvasJob_=true;
    emit canvasWorkflowChanged();
    refresh(QStringLiteral("正在校验候选文件"));
    auto* job=new QFutureWatcher<QPair<int,QString>>(this);
    connect(job,&QFutureWatcher<QPair<int,QString>>::finished,this,[this,job,target] {
        const auto result=job->result();
        job->deleteLater();
        const bool cancelled=relinkCancel_->load();
        relinkCancel_.reset();
        canvasJob_=false;
        emit canvasWorkflowChanged();
        if (session_!=target) return;
        if (!result.second.isEmpty()) { refresh(mapProjectError(result.second)); return; }
        if (!result.first && cancelled) {refresh(tr("已取消重连"));return;}
        if (result.first) {
            clearProxySelection();
            sourceFpsCache_.clear();
            ++canvasMediaEdits_;
            indexedSource_.clear();
            rebuildEngine();
            pullFrames();
        }
        refresh(result.first ? QStringLiteral("已重连 %1 项丢失或变更的素材").arg(result.first)
                             : QStringLiteral("未找到匹配的丢失或变更的素材，请选择包含原文件的目录"));
    });
    job->setFuture(QtConcurrent::run([target,root,token]() -> QPair<int,QString> {
        try { return {target->store().relinkByHash(manduo::pathFromUtf8(root.toStdString()),[token]{return token->load();}),{}}; }
        catch(const std::exception& e) { return {0,QString::fromUtf8(e.what())}; }
    }));
}

QVariantMap Backend::previewRate(int num,int den) const {
    if (!session_) return {};
    try {
        auto& store=session_->store();
        auto seq=store.previewRate({num,den});
        auto original=store.loadSequence(seq.sequenceId);
        if (original.revision!=seq.revision) return {{"error","工程已变化，请重新预览"}};
        QStringList changes;
        for (const auto* group:{&original.videoTracks,&original.audioTracks}) {
            for (const auto& track:*group) {
                const auto* after=manduo::findTrack(seq,track.trackId);
                for (size_t i=0;i<track.clips.size();++i) {
                    const auto& a=track.clips[i].timeline;
                    const auto& b=after->clips.at(i).timeline;
                    changes<<QString("%1   [%2, %3)  →  [%4, %5)").arg(QString::fromStdString(track.trackId))
                        .arg(a.begin).arg(a.end).arg(b.begin).arg(b.end);
                }
            }
        }
        return {{"revision",int(seq.revision)},{"changes",changes},
            {"summary",QString("%1/%2 → %3/%4 fps    %5 段    %6 条文字    %7 个标记")
                .arg(original.frameRate.num).arg(original.frameRate.den).arg(num).arg(den)
                .arg(changes.size()).arg(seq.captions.size()).arg(seq.markers.size())}};
    } catch (const std::exception& e) {return {{"error",QString::fromUtf8(e.what())}};}
}

bool Backend::copyRate(int num,int den,int rev) {
    if (!session_ || canvasBusy() || revision()!=rev) {refresh("请重新预览后再保存");return false;}
    const auto target=session_;
    const auto root=nativePickFolder(L"选择帧率副本的上级目录");
    if (root.isEmpty() || session_!=target || canvasBusy()) return false;
    const auto dest=QDir(root).filePath(QString("Manduo-%1-%2-%3").arg(num).arg(den)
        .arg(QDateTime::currentDateTime().toString("yyyyMMdd-hhmmss")));
    canvasJob_=true;emit canvasWorkflowChanged();
    refresh("正在生成新帧率副本");
    auto* job=new QFutureWatcher<QString>(this);
    connect(job,&QFutureWatcher<QString>::finished,this,[=,this] {
        const auto err=job->result();job->deleteLater();
        canvasJob_=false;emit canvasWorkflowChanged();
        if (session_==target) refresh(err.isEmpty()?"已另存帧率副本 "+dest:err);
    });
    job->setFuture(QtConcurrent::run([target,dest,num,den,rev]()->QString {
        try {target->store().saveRateCopy(manduo::pathFromUtf8(dest.toStdString()),{num,den},rev);return {};}
        catch (const std::exception& e) {return QString::fromUtf8(e.what());}
    }));
    return true;
}

void Backend::saveCopyPrompt(bool portable) {
    if (!session_ || canvasBusy()) return;
    if (portable) {inspectPackage(false); return;}
    const auto path = nativePickFolder(L"另存工程副本");
    if (path.isEmpty()) return;
    const auto norm = normalizeProjectDir(path);
    QString error;
    if (!preflightDirectory(SwitchPurpose::CreateDir,norm,&error)) { refresh(error); return; }
    saveCopyAsync(norm,false);
}

void Backend::saveCopyAsync(const QString& norm, bool leaving) {
    if (!session_ || canvasBusy()) return;
    const auto target = session_;
    const auto rev = revision();
    const auto edits = canvasMediaEdits_;
    canvasJob_ = true;
    emit canvasWorkflowChanged();
    refresh(QStringLiteral("正在保存工程副本"));
    auto* job = new QFutureWatcher<QString>(this);
    connect(job,&QFutureWatcher<QString>::finished,this,[=,this] {
        const auto error = job->result();
        job->deleteLater();
        canvasJob_ = false;
        emit canvasWorkflowChanged();
        if (session_!=target || !error.isEmpty()) {
            if (leaving) clearPendingSwitch();
            if (session_==target) refresh(mapProjectError(error));
            return;
        }
        refresh(QStringLiteral("已保存工程副本到 %1").arg(norm));
        if (!leaving) return;
        if (revision()!=rev || canvasMediaEdits_!=edits) {
            clearPendingSwitch();
            refresh(QStringLiteral("已生成副本，保存期间有新编辑，请再次保存后离开"));
            return;
        }
        savedCanvasRevision_=rev;
        savedCanvasMediaEdits_=edits;
        finishCanvasChange();
    });
    job->setFuture(QtConcurrent::run([target,norm,leaving]() -> QString {
        try {
            auto path = manduo::pathFromUtf8(norm.toStdString());
            target->store().saveAs(path);
            if (leaving) {
                auto saved = manduo::project::ProjectStore::open(path);
                saved.collectMedia();
                saved.checkpoint();
            }
            return {};
        } catch (const std::exception& ex) { return QString::fromUtf8(ex.what()); }
    }));
}

void Backend::resolveCanvasChange(const QString& action) {
    if (canvasBusy() && action != QLatin1String("cancel")) return;
    if (action == QLatin1String("save")) {
        if (!canSaveCanvas()) {
            // Dirty scratch without host canvas id: save as independent directory then continue.
            const auto path = nativePickFolder(L"保存工程副本");
            if (path.isEmpty()) {
                // cancel leave / cancel picker — drop pending so close stays usable
                clearPendingSwitch();
                refresh(QStringLiteral("已取消保存"));
                return;
            }
            const auto norm = normalizeProjectDir(path);
            QString err;
            if (!preflightDirectory(SwitchPurpose::CreateDir, norm, &err)) {
                clearPendingSwitch();
                refresh(err);
                return;
            }
            if (pendingSwitch_.purpose == SwitchPurpose::Close) emit closeSaveStarted();
            saveCopyAsync(norm,true);
            return;
        }
        pendingSwitch_.savingContinuation = true;
        if (pendingSwitch_.purpose == SwitchPurpose::Close) emit closeSaveStarted();
        saveCanvas();
    } else if (action == QLatin1String("discard")) {
        if (canvasDirty()) {
            try { manduo::library::discardChanges(session_); }
            catch (const std::exception& e) {
                refresh(QStringLiteral("无法恢复上次剪辑：%1").arg(QString::fromUtf8(e.what())));
                pendingCanvas_={};
                clearPendingSwitch();
                emit importThumbsPrepared({});
                return;
            }
        }
        finishCanvasChange();
    } else {
        if (pendingSwitch_.purpose==SwitchPurpose::Sync) emit importThumbsPrepared({});
        pendingCanvas_ = {};
        clearPendingSwitch();
    }
}

bool Backend::openHostCanvas(const QString& path)
{
    QFile source(path);
    if (!source.open(QIODevice::ReadOnly)) {
        refresh(QStringLiteral("画布素材清单无法读取"));
        return false;
    }
    const auto snapshot = QJsonDocument::fromJson(source.readAll()).object();
    const auto id = snapshot.value("projectId").toString();
    const auto kind = snapshot.value("canvasKind").toString();
    if (!validCanvasDocument(snapshot,false) || !isCanvasProjectId(id)
        || (kind != "segment" && kind != "free") || snapshot.value("versions").toArray().isEmpty()) {
        refresh(QStringLiteral("画布素材清单无效"));
        return false;
    }
    const auto storage = canvasProjectsPath();
    if (storage.isEmpty()) {
        refresh(QStringLiteral("无法定位剪辑工程目录"));
        return false;
    }
    const auto project = QDir(storage).filePath(id);
    const bool opened = QFileInfo::exists(QDir(project).filePath("project.manduo"))
        ? openProject(project)
        : createProject(project, id, canvasProjectName(snapshot,
            kind == "segment" ? QStringLiteral("片段画布") : QStringLiteral("自由画布")));
    if (!opened) return false;
    endThumbBatch();
    appSettings().remove("hiddenSnapshots/"+id);
    emit importFlowStarted(QStringLiteral("正在导入画布素材"));
    refresh(QStringLiteral("正在导入画布素材"));
    const auto mediaRoot = QDir(project).filePath("host-originals");
    auto* job = new QFutureWatcher<QJsonObject>(this);
    connect(job, &QFutureWatcher<QJsonObject>::finished, this, [this, job, target = session_]() {
        const auto document = job->result();
        job->deleteLater();
        try {
            const auto json = nlohmann::json::parse(QJsonDocument(document).toJson(QJsonDocument::Compact).constData());
            manduo::project::CanvasImportResult report;
            const int count = target->store().importCanvas(json,false,nullptr,&report);
            if (session_ == target) {
                rebuildEngine();
                invalidateNames();
                refresh(QStringLiteral("已导入 %1 个画布版本").arg(count));
                prepareImportThumbs(canvasIds(report));
            }
        } catch (const std::exception& error) {
            if (session_ == target) {
                emit importThumbsPrepared({});
                refresh(QString::fromUtf8(error.what()));
            }
            else qWarning("Could not finish importing the previous canvas project");
        }
    });
    job->setFuture(QtConcurrent::run([snapshot, mediaRoot]() {
        return retainHostMedia(snapshot, mediaRoot);
    }));
    return true;
}

bool Backend::importCanvasFile(const QString& path)
{
    if (!session_) return openCanvasFile(path);
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        refresh("Cannot read " + path);
        return false;
    }
    endThumbBatch();
    emit importFlowStarted(QStringLiteral("正在导入画布素材"));
    try {
        const auto text = f.readAll().toStdString();
        const auto snap = nlohmann::json::parse(text);
        manduo::project::CanvasImportResult report;
        const int n = session_->store().importCanvas(snap,false,nullptr,&report);
        if (n > 0) ++canvasMediaEdits_;
        QString label;
        if (snap.contains("name") && snap["name"].is_string()) label = QString::fromStdString(snap["name"].get<std::string>());
        else if (snap.contains("canvasId") && snap["canvasId"].is_string()) label = QString::fromStdString(snap["canvasId"].get<std::string>());
        if (label.isEmpty() && snap.contains("versions") && snap["versions"].is_array() && !snap["versions"].empty()) {
            const auto& v0 = snap["versions"][0];
            if (v0.contains("alias") && v0["alias"].is_string()) label = QString::fromStdString(v0["alias"].get<std::string>());
        }
        if (!label.isEmpty() && QFileInfo(projectPath()).absolutePath() != canvasProjectsPath())
            canvasName_ = label;
        rebuildEngine();
        invalidateNames();
        refresh(QStringLiteral("已导入 %1 个画布版本").arg(n));
        emit projectChanged();
        emit selectionChanged();
        prepareImportThumbs(canvasIds(report));
        return n > 0;
    } catch (const std::exception& ex) {
        emit importThumbsPrepared({});
        refresh(QString::fromUtf8(ex.what()));
        return false;
    }
}


#include "application/EditingSkills.h"
#include "application/RuntimeRegistry.h"
#include <shobjidl.h>

static QString agentConfig(const QJsonObject& entry);

void Backend::clearAgentHttpSession() {
    if (agentHttpSessionPath_.isEmpty()) return;
    QFile::remove(agentHttpSessionPath_);
    agentHttpSessionPath_.clear();
}

bool Backend::writeAgentHttpSession() {
    if (!agentHttp_ || agentStopping_ || agentEndpoint_.isEmpty() || agentToken_.isEmpty()) return false;
    const auto root = QDir(qEnvironmentVariable("LOCALAPPDATA")).filePath(QStringLiteral("BGXiong/Manduo/mcp-http-session"));
    if (!QDir().mkpath(root)) return false;
    QFile::setPermissions(root, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    const auto path = QDir(root).filePath(QStringLiteral("session-%1.json").arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
    const auto json = agentConfig({{"url", agentEndpoint_}, {"headers", QJsonObject{{"Authorization", "Bearer " + agentToken_}}}});
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(json.toUtf8()) != json.toUtf8().size() || !file.commit()) return false;
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    clearAgentHttpSession();
    agentHttpSessionPath_ = path;
    return true;
}

bool Backend::copyAgentHandoff(const QString& profile, const QStringList& allowedDirs, const QString& purpose)
{
    const QString normProfile = (profile == QStringLiteral("standard") || profile == QStringLiteral("full"))
        ? profile : (profile.isEmpty() ? QStringLiteral("lite") : profile);
    if (profile.isEmpty() && allowedDirs.isEmpty() && purpose == QStringLiteral("connect") && !agentHttp_) {
        refresh("请从接入弹窗复制给智能体");
        return false;
    }
    const auto status = agentConnectStatus(normProfile, allowedDirs);
    const bool http = agentHttp_ && !agentStopping_ && !agentEndpoint_.isEmpty();
    if (agentHttp_ && !http) {
        refresh(agentHttpError_.isEmpty() ? QStringLiteral("本机 HTTP 尚未就绪，请稍后重试") : agentHttpError_);
        return false;
    }
    if (!http && !status.value("valid").toBool()) {
        refresh(status.value("error").toString().isEmpty() ? QStringLiteral("接入配置无效，请检查档位和授权目录") : status.value("error").toString());
        return false;
    }
    QString configBlock;
    if (http) {
        if (!writeAgentHttpSession()) {
            refresh("无法创建仅当前用户可读的本机会话配置，请检查权限后重试");
            return false;
        }
        configBlock = QStringLiteral("当前为 HTTP 本机环回。请在这台电脑读取仅当前用户可读的会话配置文件，不要把令牌、授权头或文件内容写进聊天：\n%1")
                          .arg(QDir::toNativeSeparators(agentHttpSessionPath_));
    } else {
        const auto json = status.value("mcpServersJson").toString();
        if (json.isEmpty()) {
            refresh("接入配置生成失败，请重试");
            return false;
        }
        configBlock = QStringLiteral("把下面这一份合法 mcpServers JSON 合并到当前客户端，只提取配置块，不要把整段文字当 JSON：\n```json\n%1\n```").arg(json);
    }
    QString text = QStringLiteral(
        "请连接独立剪辑台 bgxiong-manduo。方式为 %1，工具档位为 %2。保留其他 MCP 服务，不修改环境变量。"
        "优先用 Python 编排分支、循环和分页，短读和固定批次可选 JSON。"
        "支持脚本时在 initialize.capabilities 声明 manduoPython=1，未协商时沿用 JSON。"
        "HTTP 请求沿用初始化响应的 Mcp-Session-Id，勿回显。"
        "先 initialize 和 notifications/initialized，再核对 tools/list 的五个程序入口。"
        "读 manduo://docs/connect，按 manduo_describe 的当前 catalogRev 用 manduo_read 执行 manduo_connection_status，并报告是否连通。"
        "没有剪辑委托就不要调用 begin_editing。连接验证不授权工程写入或付费。\n\n%3")
                       .arg(http ? QStringLiteral("HTTP") : QStringLiteral("stdio"),
                            http ? status.value("profile").toString() : normProfile,
                            configBlock);
    if (purpose == QStringLiteral("subtitle-config")) {
        const auto sourcesPath = QDir(qEnvironmentVariable("LOCALAPPDATA")).filePath(QStringLiteral("BGXiong/Manduo/subtitle-sources.json"));
        text += QStringLiteral(
            "\n\n另外请按用户指定的字幕识别服务配置自配来源。优先复用已有服务，无需重配比格熊。"
            "非敏感资料写入本机文件 %1，格式为 "
            "{\"version\":1,\"sources\":[{\"id\":\"studio\",\"name\":\"工作室\",\"baseUrl\":\"https://speech.example.invalid/v1\","
            "\"credentialRef\":\"studio-asr\",\"models\":[{\"id\":\"asr-1\",\"name\":\"工作室语音\",\"languages\":[\"zh\",\"en\"],\"timings\":[\"segmentTimed\"]}]}]}。"
            "只允许 HTTPS 或本机回环 HTTP。凭据只使用系统凭据引用 BGXiong/Manduo/subtitle/{credentialRef}，由用户本机录入。"
            "合并时只改用户指定项并保留其他项，失败恢复前版。不要把配置内容读回聊天。配置后只查目录和时间码能力，返回可用模型或具体缺项。")
                    .arg(QDir::toNativeSeparators(sourcesPath));
    }
    if (copyPlainText(text)) {
        refresh("已复制，粘贴给智能体即可");
        return true;
    }
    refresh("复制失败，请检查剪贴板后重试");
    return false;
}

static QString agentConfig(const QJsonObject& entry) {
    const QJsonObject servers{{"bgxiong-manduo", entry}};
    return QString::fromUtf8(QJsonDocument(QJsonObject{{"mcpServers", servers}}).toJson(QJsonDocument::Indented)).trimmed();
}

QVariantMap Backend::agentConnectStatus(const QString& profile, const QStringList& allowedDirs) const {
    if (agentHttp_) {
        auto status = agentHttpSettings_;
        status["httpActive"] = true;
        status["httpStopping"] = agentStopping_;
        status["endpoint"] = agentEndpoint_;
        status["error"] = agentHttpError_;
        status.remove(QStringLiteral("mcpServersJson"));
        return status;
    }
    const QString normProfile = (profile == QStringLiteral("standard") || profile == QStringLiteral("full"))
        ? profile : QStringLiteral("lite");
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString mcpExe = QDir::toNativeSeparators(QDir(appDir).filePath(QStringLiteral("manduo-mcp.exe")));
    const bool mcpExists = QFileInfo(mcpExe).isExecutable() && QFileInfo(mcpExe).isFile();

    QStringList dirs, args{"--profile", normProfile};
    const auto project = QDir::toNativeSeparators(projectPath());
    if (!project.isEmpty()) dirs << project;
    for (const auto& path : allowedDirs) {
        const auto dir = QDir::toNativeSeparators(path);
        if (!dir.isEmpty() && !dirs.contains(dir)) dirs << dir;
    }
    QString error;
    for (const auto& dir : dirs) {
        if (!QDir::isAbsolutePath(dir) || !QFileInfo(dir).isDir()) error = "目录不可用，请移除后重新选择";
        args << "--allow-dir" << dir;
    }
    if (dirs.isEmpty()) error = "请先选择授权目录";
    if (!mcpExists) error = "缺少 manduo-mcp.exe，请修复漫朵安装";
    const auto mcpServersJson = agentConfig({{"command", mcpExe}, {"args", QJsonArray::fromStringList(args)}});
    const auto skills = manduo::application::listEditingSkills(manduo::pathFromUtf8(appDir.toStdString()));
    QStringList skillIds;
    for (const auto& s : skills) skillIds.push_back(QString::fromStdString(s.id));

    // Read-only RuntimeRegistry check: zero process spawn, zero model downloads.
    const auto rt = manduo::application::discoverRuntime();
    const QString asrStatus = !rt.any2textExe.empty()
        ? QStringLiteral("已就绪（比格熊语音识别，按需调用）")
        : QStringLiteral("未发现本机语音组件（不影响本地剪辑，可按需配置）");
    const QString creatorStatus = (!rt.creatorCli.empty() && !rt.creatorDataRoot.empty())
        ? QStringLiteral("已绑定（比格熊配乐/模板服务）")
        : QStringLiteral("未绑定（仍可独立剪辑本地素材与导入配乐）");

    QVariantMap out;
    out[QStringLiteral("profile")] = normProfile;
    out[QStringLiteral("mcpExe")] = mcpExe;
    out[QStringLiteral("mcpExists")] = mcpExists;
    out["allowedDirs"] = dirs;
    out["projectDir"] = project;
    out["args"] = args;
    out["error"] = error.isEmpty() ? agentHttpError_ : error;
    out["valid"] = error.isEmpty();
    out[QStringLiteral("mcpServersJson")] = mcpServersJson;
    out[QStringLiteral("skillCount")] = static_cast<int>(skills.size());
    out[QStringLiteral("skillIds")] = skillIds;
    out[QStringLiteral("asrReady")] = !rt.any2textExe.empty();
    out[QStringLiteral("asrStatus")] = asrStatus;
    out[QStringLiteral("creatorReady")] = (!rt.creatorCli.empty() && !rt.creatorDataRoot.empty());
    out[QStringLiteral("creatorStatus")] = creatorStatus;
    out[QStringLiteral("registrySource")] = QString::fromStdString(rt.source);
    return out;
}

void Backend::startAgentHttp(const QString& profile, const QStringList& allowedDirs) {
    if (agentHttp_) return;
    agentHttpError_.clear();
    agentHttpSettings_ = agentConnectStatus(profile, allowedDirs);
    if (!agentHttpSettings_.value("valid").toBool()) {
        emit agentHttpChanged();
        return;
    }
    auto* child = agentHttp_ = new QProcess(this);
    child->setStandardErrorFile(QProcess::nullDevice());
    auto finished = [this, child] {
        if (child != agentHttp_) return;
        if (!agentStopping_) agentHttpError_ = "本机 HTTP 服务已退出，请重新启动";
        agentHttp_ = nullptr;
        agentStopping_ = false;
        agentEndpoint_.clear();
        agentToken_.clear();
        agentHttpSettings_.clear();
        clearAgentHttpSession();
        child->deleteLater();
        emit agentHttpChanged();
    };
    connect(child, &QProcess::finished, this, finished);
    connect(child, &QProcess::errorOccurred, this, [finished](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) finished();
    });
    connect(child, &QProcess::readyReadStandardOutput, this, [this, child] {
        if (child != agentHttp_ || agentStopping_ || !agentEndpoint_.isEmpty() || !child->canReadLine()) return;
        const auto banner = QJsonDocument::fromJson(child->readLine()).object();
        const auto port = banner.value("port").toInt();
        const auto url = QStringLiteral("http://127.0.0.1:%1/mcp").arg(port);
        const auto token = banner.value("bearerToken").toString();
        if (port <= 0 || port > 65535 || banner.value("endpoint").toString() != url || token.isEmpty()
            || !banner.value("ok").toBool()) {
            agentHttpError_ = "本机 HTTP 服务启动失败，请重试";
            stopAgentHttp();
            return;
        }
        agentEndpoint_ = url;
        agentToken_ = token;
        emit agentHttpChanged();
    });
    QTimer::singleShot(10000, child, [this, child] {
        if (agentHttp_ == child && !agentStopping_ && agentEndpoint_.isEmpty()) {
            agentHttpError_ = "本机 HTTP 服务启动超时，请重试";
            stopAgentHttp();
        }
    });
    auto args = agentHttpSettings_.value("args").toStringList();
    args << "--http" << "--port" << "0" << "--parent-stdio";
    child->start(agentHttpSettings_.value("mcpExe").toString(), args);
    emit agentHttpChanged();
}

void Backend::stopAgentHttp() {
    if (!agentHttp_ || agentStopping_) return;
    agentStopping_ = true;
    clearAgentHttpSession();
    agentHttp_->closeWriteChannel();
    emit agentHttpChanged();
}

QString Backend::pickAgentAllowedDir(const QString& initialDir) {
#ifdef _WIN32
    QString chosen;
    IFileDialog* dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) && dlg) {
        DWORD opts = 0;
        if (SUCCEEDED(dlg->GetOptions(&opts))) {
            dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        }
        dlg->SetTitle(L"选择允许外部智能体访问的素材目录");
        if (!initialDir.trimmed().isEmpty()) {
            IShellItem* folderItem = nullptr;
            const std::wstring wdir = QDir::toNativeSeparators(initialDir.trimmed()).toStdWString();
            if (SUCCEEDED(SHCreateItemFromParsingName(wdir.c_str(), nullptr, IID_PPV_ARGS(&folderItem))) && folderItem) {
                dlg->SetFolder(folderItem);
                folderItem->Release();
            }
        }
        if (SUCCEEDED(dlg->Show(nativeDialogOwnerHwnd()))) {
            IShellItem* res = nullptr;
            if (SUCCEEDED(dlg->GetResult(&res)) && res) {
                PWSTR path = nullptr;
                if (SUCCEEDED(res->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    chosen = QDir::toNativeSeparators(QString::fromWCharArray(path));
                    CoTaskMemFree(path);
                }
                res->Release();
            }
        }
        dlg->Release();
    }
    return chosen;
#else
    (void)initialDir;
    return {};
#endif
}

#ifdef _WIN32
static QString nativeExportPath(bool video,const QString& format={})
{
    std::wstring buf(32768, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.lpstrFilter = format=="mov"?L"ProRes (*.mov)\0*.mov\0":format=="srt"?L"SRT\0*.srt\0":format=="vtt"?L"WebVTT\0*.vtt\0":format=="png"?L"PNG (*.png)\0*.png\0":format=="wav"?L"WAV (*.wav)\0*.wav\0":video ? L"MP4 (*.mp4)\0*.mp4\0" : L"JSON (*.json)\0*.json\0";
    ofn.nFilterIndex = 1;
    ofn.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_HIDEREADONLY | OFN_PATHMUSTEXIST;
    ofn.hwndOwner = nativeDialogOwnerHwnd();
    ofn.lpstrTitle = (format=="srt" || format=="vtt") ? L"导出字幕" :
                     format=="png" ? L"导出当前帧" : format=="wav" ? L"导出音频" :
                     video ? L"导出成片" : L"导出工程";
    ofn.lpstrDefExt = format=="mov"?L"mov":format=="srt"?L"srt":format=="vtt"?L"vtt":format=="png"?L"png":format=="wav"?L"wav":video ? L"mp4" : L"json";
    if (!GetSaveFileNameW(&ofn)) return {};
    return QString::fromWCharArray(buf.c_str());
}
#else
static QString nativeExportPath(bool,const QString& = {}) { return {}; }
#endif

QString Backend::captionData() const {
    if (!session_) return "[]";
    return QString::fromStdString(nlohmann::json(viewSequence().captions).dump());
}

void Backend::setRecognitionStage(const QString& stage, int done, int total,
                                  bool determinate, int winIdx, int winCount) {
    recognitionTask_.stage = stage;
    recognitionTask_.progressDone = done;
    recognitionTask_.progressTotal = total;
    recognitionTask_.hasDeterminateProgress = determinate;
    if (winIdx > 0) recognitionTask_.windowIndex = winIdx;
    if (winCount > 0) recognitionTask_.windowCount = winCount;
    emit recognitionStageChanged();
    emit recognitionTaskChanged();
}

QVariantMap Backend::recognitionTask() const {
    const auto& t = recognitionTask_;
    bool canLocate = false;
    if (t.status == QLatin1String("succeeded") && session_ && !t.addedIds.isEmpty()) {
        const auto& seq = viewSequence();
        if (QString::fromStdString(seq.sequenceId) == t.sequenceId) {
            const auto firstId = t.addedIds.first().toStdString();
            for (const auto& c : seq.captions) {
                if (c.id == firstId) { canLocate = true; break; }
            }
        }
    }
    return QVariantMap{
        {"taskId", t.taskId},
        {"attempt", t.attempt},
        {"sessionGen", static_cast<qulonglong>(t.sessionGen)},
        {"sequenceId", t.sequenceId},
        {"expectedRevision", t.expectedRevision},
        {"status", t.status},
        {"stage", t.stage},
        {"active", t.active},
        {"committing", t.committing},
        {"canStop", t.active && !t.committing && t.status != QLatin1String("stopping")},
        {"canRetry", t.status == QLatin1String("failed") && canRetryCaptions() && !t.unknownOutcome},
        {"unknownOutcome", t.unknownOutcome},
        {"stopConfirmed", t.stopConfirmed},
        {"elapsedSec", t.elapsedSec},
        {"progressDone", t.progressDone},
        {"progressTotal", t.progressTotal},
        {"hasDeterminateProgress", t.hasDeterminateProgress},
        {"windowIndex", t.windowIndex},
        {"windowCount", t.windowCount},
        {"summary", t.summary},
        {"message", t.message},
        {"addedCount", t.addedCount},
        {"addedIds", t.addedIds},
        {"canLocateAdded", canLocate},
        {"canUndo", canUndoLastRecognition()}
    };
}

void Backend::publishRecognitionTerminal(const QString& status, const QString& message,
                                         bool committed, int addedCount, const QStringList& addedIds,
                                         bool stopConfirmed, bool unknownOutcome) {
    if (recognitionTask_.terminalEmitted) return;
    recognitionTask_.terminalEmitted = true;
    recognitionTask_.active = false;
    recognitionTask_.committing = false;
    recognitionTask_.writeEligible = false;
    recognitionTask_.status = status;
    recognitionTask_.stage.clear();
    recognitionTask_.message = message;
    recognitionTask_.addedCount = addedCount;
    recognitionTask_.addedIds = addedIds;
    recognitionTask_.stopConfirmed = stopConfirmed;
    recognitionTask_.unknownOutcome = unknownOutcome;
    recognitionTask_.hasDeterminateProgress = false;
    if (recognitionClock_.isValid()) {
        recognitionTask_.elapsedSec = static_cast<int>(recognitionClock_.elapsed() / 1000);
    }
    recognitionElapsedTimer_.stop();
    recognition_.reset();
    emit recognizingChanged();
    emit recognitionStageChanged();
    emit recognitionTaskChanged();
    emit captionRecognitionFinished(committed, message, addedCount, addedIds);
}

bool Backend::stopRecognitionTask(const QString& taskId, int attempt) {
    if (!recognitionTask_.active || !recognition_) return false;
    if (!taskId.isEmpty() && taskId != recognitionTask_.taskId) return false;
    if (attempt >= 0 && attempt != recognitionTask_.attempt) return false;
    if (recognitionTask_.committing) {
        // Atomic write critical section cannot be stopped.
        return false;
    }
    if (recognitionTask_.status == QLatin1String("stopping")) return true; // idempotent
    recognitionTask_.writeEligible = false;
    recognitionTask_.status = QStringLiteral("stopping");
    recognitionTask_.message = QStringLiteral("正在请求停止识别…");
    recognition_->store(true);
    emit recognitionTaskChanged();
    return true;
}

void Backend::cancelRecognitionForLeave() {
    if (!recognitionTask_.active && !recognition_) return;
    recognitionTask_.writeEligible = false;
    if (recognition_) recognition_->store(true);
    if (recognitionTask_.active && !recognitionTask_.committing) {
        recognitionTask_.status = QStringLiteral("stopping");
        recognitionTask_.message = QStringLiteral("正在离开当前工程或序列，已停止采纳结果");
        emit recognitionTaskChanged();
    }
}

void Backend::dismissRecognitionResult() {
    if (recognitionTask_.active) return;
    recognitionTask_ = RecognitionTaskState{};
    emit recognitionTaskChanged();
}

bool Backend::locateRecognitionResult() {
    if (!session_ || recognitionTask_.status != QLatin1String("succeeded") || recognitionTask_.addedIds.isEmpty()) {
        return false;
    }
    const auto& seq = viewSequence();
    if (QString::fromStdString(seq.sequenceId) != recognitionTask_.sequenceId) {
        refresh(QStringLiteral("原序列已切换，无法定位本次新增字幕"));
        return false;
    }
    const auto firstId = recognitionTask_.addedIds.first();
    const auto firstStd = firstId.toStdString();
    const manduo::Cue* found = nullptr;
    for (const auto& c : seq.captions) {
        if (c.id == firstStd) { found = &c; break; }
    }
    if (!found) {
        refresh(QStringLiteral("该批字幕已被删除或撤销"));
        emit recognitionTaskChanged();
        return false;
    }
    selectCaptions({firstId}, firstId, seq.revision, recognitionTask_.sequenceId);
    setPlayhead(static_cast<int>(found->begin));
    return true;
}

bool Backend::canUndoLastRecognition() const {
    if (!session_ || recognitionTask_.status != QLatin1String("succeeded")) return false;
    if (lastRecognitionBatch_.isEmpty()) return false;
    return lastRecognitionBatch_.value("sequenceId").toString() == currentSequenceIdQml() &&
           lastRecognitionBatch_.value("revision").toInt(-1) == revision();
}

void Backend::setCaptionStyleScope(const QString& scope) {
    const QString norm = (scope == QLatin1String("single") || scope == QLatin1String("selected"))
        ? scope : QStringLiteral("track");
    if (captionStyleScope_ == norm) return;
    captionStyleScope_ = norm;
    emit captionStyleScopeChanged();
}

void Backend::setCaptionWorkspaceForeground(bool fg) {
    if (captionWorkspaceForeground_ == fg) return;
    captionWorkspaceForeground_ = fg;
    emit captionWorkspaceForegroundChanged();
}

QStringList Backend::resolveStyleTargetIds(const QString& scopeMode, const QString& activeCueId,
                                           const QStringList& selectedIds) const {
    if (!session_) return {};
    const auto& seq = viewSequence();
    const manduo::Cue* active = nullptr;
    for (const auto& c : seq.captions) {
        if (c.id == activeCueId.toStdString()) { active = &c; break; }
    }
    if (!active) return {};
    QStringList out;
    if (scopeMode == QLatin1String("single") || !active->isSubtitle()) {
        out.append(activeCueId);
    } else if (scopeMode == QLatin1String("selected")) {
        QSet<QString> sel(selectedIds.begin(), selectedIds.end());
        for (const auto& c : seq.captions) {
            const auto qid = QString::fromStdString(c.id);
            if (sel.contains(qid)) out.append(qid);
        }
        if (out.isEmpty()) out.append(activeCueId);
    } else {
        for (const auto& c : seq.captions) {
            if (c.isSubtitle() && c.language == active->language && c.layer == active->layer) {
                out.append(QString::fromStdString(c.id));
            }
        }
    }
    return out;
}

bool Backend::moveCaptionPosition(const QString& cueId, int x, int y,
                                  int expectedRevision, const QString& expectedSequence,
                                  const QString& scopeMode, const QStringList& selectedIds) {
    if (!session_ || cueId.isEmpty()) return false;
    const auto curSeq = currentSequenceIdQml();
    if (curSeq.isEmpty() || (!expectedSequence.isEmpty() && expectedSequence != curSeq)) {
        refresh(QStringLiteral("序列已切换，未保存位置"));
        return false;
    }
    if (revision() != expectedRevision) {
        refresh(QStringLiteral("工程已变化，未保存位置"));
        return false;
    }
    QStringList targetList = resolveStyleTargetIds(scopeMode, cueId, selectedIds);
    if (targetList.isEmpty()) targetList.append(cueId);
    const QSet<QString> targetSet(targetList.begin(), targetList.end());
    auto cues = viewSequence().captions;
    bool found = false;
    bool changed = false;
    const int cx = std::clamp(x, 0, 100);
    const int cy = std::clamp(y, 0, 100);
    for (auto& c : cues) {
        if (targetSet.contains(QString::fromStdString(c.id))) {
            found = true;
            if (c.x != cx || c.y != cy) {
                c.x = cx;
                c.y = cy;
                changed = true;
            }
        }
    }
    if (!found) return false;
    if (!changed) return true;
    lastRecognitionBatch_ = {};
    return commitOps({manduo::SetCaptions{std::move(cues)}}, QStringLiteral("移动字幕"),
                     nullptr, false, curSeq, expectedRevision);
}

int Backend::loadSubtitleCatalog(const QString& sourceId) {
#ifdef MANDUO_HAS_MEDIA
    const int requestId=++catalogRequest_;
    const auto source=sourceId.isEmpty()?QStringLiteral("bigbear"):sourceId;
    auto* job=new QFutureWatcher<QVariantMap>(this);
    connect(job,&QFutureWatcher<QVariantMap>::finished,this,[=,this] {
        const auto catalog=job->result();
        job->deleteLater();
        if (requestId!=catalogRequest_) return;
        emit subtitleCatalogLoaded(requestId, catalog);
    });
    job->setFuture(QtConcurrent::run([source]()->QVariantMap {
        nlohmann::json report;
        if (source==QLatin1String("bigbear")) report=manduo::application::listSubtitleModels();
        else report=manduo::application::listCustomSubtitleModels(source.toStdString());
        return QJsonDocument::fromJson(QByteArray::fromStdString(report.dump())).object().toVariantMap();
    }));
    return requestId;
#else
    Q_UNUSED(sourceId);
    emit subtitleCatalogLoaded(0, {{"ok",false},{"message","请检查媒体组件"}});
    return 0;
#endif
}

int Backend::loadCustomSubtitleSources() {
#ifdef MANDUO_HAS_MEDIA
    const int requestId=++sourcesRequest_;
    auto* job=new QFutureWatcher<QVariantMap>(this);
    connect(job,&QFutureWatcher<QVariantMap>::finished,this,[=,this] {
        const auto report=job->result();
        job->deleteLater();
        if (requestId!=sourcesRequest_) return;
        emit subtitleSourcesLoaded(requestId, report.value("sources").toList(),
                                   report.value("ok").toBool()?QString():report.value("message").toString());
    });
    job->setFuture(QtConcurrent::run([]()->QVariantMap {
        const auto report=manduo::application::listCustomSubtitleSources();
        return QJsonDocument::fromJson(QByteArray::fromStdString(report.dump())).object().toVariantMap();
    }));
    return requestId;
#else
    emit subtitleSourcesLoaded(0, {}, QStringLiteral("请检查媒体组件"));
    return 0;
#endif
}

QVariantMap Backend::rememberedSubtitleChoice() const {
    return {{"sourceId", layoutValue(QStringLiteral("subtitleSourceId"), QStringLiteral("bigbear"))},
            {"modelId", layoutValue(QStringLiteral("subtitleModelId"), QString())},
            {"followDefault", layoutValue(QStringLiteral("subtitleFollowDefault"), true)}};
}

void Backend::rememberSubtitleChoice(const QString& sourceId, const QString& modelId) {
    setLayoutValue(QStringLiteral("subtitleSourceId"), sourceId.isEmpty()?QStringLiteral("bigbear"):sourceId);
    setLayoutValue(QStringLiteral("subtitleModelId"), modelId);
    setLayoutValue(QStringLiteral("subtitleFollowDefault"), modelId.isEmpty());
}

void Backend::clearCaptionRetry() {
    recognitionRetry_ = {};
    recognitionWindows_.clear();
    recognitionHasRetryableFailures_ = false;
}

void Backend::resetCaptionEditState() {
    editTargetKind_.clear();
    selectedCaptionIds_.clear();
    activeCaptionId_.clear();
    referenceClipId_.clear();
    captionPreviewActive_ = false;
    captionPreviewJson_.clear();
    baseProgramFrame_ = {};
    baseProgramFrameIndex_ = -1;
    baseProgramRevision_ = -1;
    baseProgramSequence_.clear();
    lastRecognitionBatch_ = {};
}

QString Backend::currentSequenceIdQml() const {
    if (!session_) return {};
    try { return QString::fromStdString(session_->store().resolveSequence()); }
    catch (...) { return {}; }
}

int Backend::programVideoWidth() const {
    if (!session_) return 0;
    return viewSequence().width;
}

int Backend::programVideoHeight() const {
    if (!session_) return 0;
    return viewSequence().height;
}

QString Backend::allocateCaptionId(const QString& prefix) {
    const QString safe = prefix.isEmpty() ? QStringLiteral("cue") : prefix;
    const auto rev = session_ ? revision() : 0;
    const auto tick = ++captionIdSerial_;
    return QStringLiteral("%1-%2-%3-%4").arg(safe).arg(rev).arg(QDateTime::currentMSecsSinceEpoch()).arg(tick);
}

bool Backend::selectCaptions(const QStringList& ids, const QString& activeId,
                             int expectedRevision, const QString& expectedSequence) {
    if (!session_) return false;
    const auto& seq = viewSequence();
    if (!expectedSequence.isEmpty() && expectedSequence.toStdString() != seq.sequenceId) return false;
    if (expectedRevision >= 0 && seq.revision != expectedRevision) return false;

    QSet<QString> valid;
    for (const auto& c : seq.captions) valid.insert(QString::fromStdString(c.id));

    QStringList filtered;
    QSet<QString> seen;
    for (const auto& id : ids) {
        if (id.isEmpty() || !valid.contains(id) || seen.contains(id)) continue;
        seen.insert(id);
        filtered.append(id);
    }

    if (filtered.isEmpty()) {
        selectedCaptionIds_.clear();
        activeCaptionId_.clear();
        if (editTargetKind_ == QLatin1String("caption")) editTargetKind_.clear();
        emit captionSelectionChanged();
        emit editTargetChanged();
        return false;
    }

    selectedClips_.clear();
    selectedClipId_.clear();
    selectedCaptionIds_ = filtered;
    activeCaptionId_ = (!activeId.isEmpty() && seen.contains(activeId)) ? activeId : filtered.first();
    editTargetKind_ = QStringLiteral("caption");
    lastSelectionSource_ = QStringLiteral("caption");
    emit selectionChanged();
    emit captionSelectionChanged();
    emit editTargetChanged();
    return true;
}

void Backend::setEditTargetNote(bool active) {
    if (active) {
        selectedClips_.clear();
        selectedClipId_.clear();
        selectedCaptionIds_.clear();
        activeCaptionId_.clear();
        editTargetKind_ = QStringLiteral("note");
        emit selectionChanged();
        emit captionSelectionChanged();
        emit editTargetChanged();
    } else if (editTargetKind_ == QLatin1String("note")) {
        editTargetKind_.clear();
        emit editTargetChanged();
    }
}

void Backend::clearEditTarget() {
    const bool hadClip = !selectedClips_.isEmpty() || !selectedClipId_.isEmpty();
    const bool hadCap = !selectedCaptionIds_.isEmpty() || !activeCaptionId_.isEmpty();
    const bool hadTarget = !editTargetKind_.isEmpty();
    selectedClips_.clear();
    selectedClipId_.clear();
    selectedCaptionIds_.clear();
    activeCaptionId_.clear();
    editTargetKind_.clear();
    if (hadClip) emit selectionChanged();
    if (hadCap) emit captionSelectionChanged();
    if (hadTarget) emit editTargetChanged();
}

bool Backend::deleteCaptions(const QStringList& ids, int expectedRevision, const QString& expectedSequence) {
    if (!session_) return false;
    if (ids.isEmpty()) {
        refresh(QStringLiteral("未指定要删除的字幕编号"));
        return false;
    }
    const auto currentSeq = currentSequenceIdQml();
    if (currentSeq.isEmpty() || (!expectedSequence.isEmpty() && expectedSequence != currentSeq)) {
        refresh(QStringLiteral("序列已切换，未执行删除"));
        return false;
    }
    auto seq = session_->store().loadSequence(currentSeq.toStdString());
    if (seq.revision != expectedRevision) {
        refresh(QStringLiteral("工程或序列已变化，未执行删除"));
        return false;
    }
    QSet<QString> toDelete;
    for (const auto& id : ids) {
        if (id.isEmpty() || toDelete.contains(id)) {
            refresh(QStringLiteral("字幕删除集合无效或包含重复编号"));
            return false;
        }
        toDelete.insert(id);
    }
    QSet<QString> existingIds;
    std::vector<manduo::Cue> remaining;
    remaining.reserve(seq.captions.size());
    for (const auto& c : seq.captions) {
        const auto qid = QString::fromStdString(c.id);
        existingIds.insert(qid);
        if (!toDelete.contains(qid)) remaining.push_back(c);
    }
    for (const auto& id : toDelete) {
        if (!existingIds.contains(id)) {
            refresh(QStringLiteral("待删除的字幕已不存在，未执行删除"));
            return false;
        }
    }
    lastRecognitionBatch_ = {};
    if (!commitOps({manduo::SetCaptions{std::move(remaining)}}, QStringLiteral("删除字幕"),
                   nullptr, false, currentSeq, expectedRevision)) {
        return false;
    }
    // Keep only still-alive previously selected caption IDs; never select next cue or restore video clip.
    QStringList survivors;
    for (const auto& id : selectedCaptionIds_) {
        if (!toDelete.contains(id)) survivors.append(id);
    }
    selectedClips_.clear();
    selectedClipId_.clear();
    selectedCaptionIds_ = survivors;
    if (survivors.isEmpty()) {
        activeCaptionId_.clear();
        editTargetKind_.clear();
    } else if (toDelete.contains(activeCaptionId_)) {
        activeCaptionId_ = survivors.first();
        editTargetKind_ = QStringLiteral("caption");
    }
    emit selectionChanged();
    emit captionSelectionChanged();
    emit editTargetChanged();
    refresh(tr("已删除 %1 条字幕").arg(toDelete.size()));
    return true;
}

void Backend::ensureSystemFontsLoaded(bool forceRefresh) {
    if (systemFontsLoaded_ && !forceRefresh) return;
    static bool hooked = false;
    if (!hooked) {
        hooked = true;
    }
    QStringList fams = QFontDatabase::families();
    fams.removeDuplicates();
    std::sort(fams.begin(), fams.end(), [](const QString& a, const QString& b) {
        return QString::localeAwareCompare(a, b) < 0;
    });
    systemFontFamilies_ = std::move(fams);
    systemFontsLoaded_ = true;
    emit systemFontFamiliesChanged();
}

QVariantList Backend::captionBoxesAt(int frame) const {
    QVariantList out;
#ifdef MANDUO_HAS_MEDIA
    if (!session_) return out;
    const auto& seq = viewSequence();
    std::vector<manduo::Cue> cues = seq.captions;
    if (captionPreviewActive_ && !captionPreviewJson_.isEmpty()) {
        try {
            cues = nlohmann::json::parse(captionPreviewJson_.toStdString()).get<std::vector<manduo::Cue>>();
        } catch (...) {}
    }
    // D16: Use the active base frame dimensions when valid so hit boxes match rendered proxy text.
    const bool useBase = !baseProgramFrame_.isNull() && baseProgramFrameIndex_ == frame &&
                         baseProgramSequence_ == currentSequenceIdQml() && baseProgramRevision_ == revision();
    const int lw = useBase ? baseProgramFrame_.width() : seq.width;
    const int lh = useBase ? baseProgramFrame_.height() : seq.height;
    const double sx = (lw > 0 && seq.width > 0) ? (double(seq.width) / double(lw)) : 1.0;
    const double sy = (lh > 0 && seq.height > 0) ? (double(seq.height) / double(lh)) : 1.0;
    const auto boxes = manduo::media::layoutCaptions(lw, lh, cues, frame);
    for (const auto& b : boxes) {
        out.append(QVariantMap{
            {"id", QString::fromStdString(b.id)},
            {"layer", b.layer},
            {"role", QString::fromStdString(b.role)},
            {"x", b.x * sx},
            {"y", b.y * sy},
            {"w", b.w * sx},
            {"h", b.h * sy},
            {"anchorX", b.anchorX * sx},
            {"anchorY", b.anchorY * sy},
            {"size", b.size}
        });
    }
#else
    Q_UNUSED(frame);
#endif
    return out;
}

QVariantList Backend::previewCaptionDelta(const QStringList& targetIds, const QVariantMap& patch, int gestureGen) {
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || targetIds.isEmpty()) return captionBoxesAt(playhead_);
    const auto& seq = viewSequence();
    std::vector<manduo::Cue> tempCues = seq.captions;
    QSet<QString> ids(targetIds.begin(), targetIds.end());
    const bool hasX = patch.contains("x");
    const bool hasY = patch.contains("y");
    const bool hasSize = patch.contains("size");
    const bool hasText = patch.contains("text");
    const bool hasOutline = patch.contains("outline");
    const bool hasSpacing = patch.contains("spacing");
    const bool hasColor = patch.contains("color");
    const bool hasOutlineColor = patch.contains("outlineColor");
    const bool hasBg = patch.contains("background");
    const bool hasBgColor = patch.contains("backgroundColor");
    const bool hasBgRadius = patch.contains("backgroundRadius");
    const bool hasAlign = patch.contains("align");
    const bool hasFont = patch.contains("font");
    for (auto& c : tempCues) {
        if (!ids.contains(QString::fromStdString(c.id))) continue;
        if (hasX) c.x = std::clamp(patch.value("x").toInt(), 0, 100);
        if (hasY) c.y = std::clamp(patch.value("y").toInt(), 0, 100);
        if (hasSize) c.size = std::clamp(patch.value("size").toInt(), 8, 360);
        if (hasText) c.text = patch.value("text").toString().toStdString();
        if (hasOutline) c.outline = std::clamp(patch.value("outline").toInt(), 0, 20);
        if (hasSpacing) c.spacing = std::clamp(patch.value("spacing").toInt(), 0, 60);
        if (hasColor) c.color = patch.value("color").toString().toStdString();
        if (hasOutlineColor) c.outlineColor = patch.value("outlineColor").toString().toStdString();
        if (hasBg) c.background = patch.value("background").toBool();
        if (hasBgColor) c.backgroundColor = patch.value("backgroundColor").toString().toStdString();
        if (hasBgRadius) c.backgroundRadius = std::clamp(patch.value("backgroundRadius").toInt(), 0, 60);
        if (hasAlign) {
            const auto a = patch.value("align").toString();
            if (a == "left" || a == "center" || a == "right") c.align = a.toStdString();
        }
        if (hasFont) c.font = patch.value("font").toString().toStdString();
    }
    captionPreviewActive_ = true;
    captionPreviewGestureGen_ = gestureGen;
    captionPreviewJson_ = QString::fromStdString(nlohmann::json(tempCues).dump());
    renderCaptionPreviewOverlay();

    const bool useBase = !baseProgramFrame_.isNull() && baseProgramFrameIndex_ == playhead_ &&
                         baseProgramSequence_ == currentSequenceIdQml() && baseProgramRevision_ == revision();
    const int lw = useBase ? baseProgramFrame_.width() : seq.width;
    const int lh = useBase ? baseProgramFrame_.height() : seq.height;
    const double sx = (lw > 0 && seq.width > 0) ? (double(seq.width) / double(lw)) : 1.0;
    const double sy = (lh > 0 && seq.height > 0) ? (double(seq.height) / double(lh)) : 1.0;
    const auto boxes = manduo::media::layoutCaptions(lw, lh, tempCues, playhead_);
    QVariantList out;
    for (const auto& b : boxes) {
        out.append(QVariantMap{
            {"id", QString::fromStdString(b.id)},
            {"layer", b.layer},
            {"role", QString::fromStdString(b.role)},
            {"x", b.x * sx},
            {"y", b.y * sy},
            {"w", b.w * sx},
            {"h", b.h * sy},
            {"anchorX", b.anchorX * sx},
            {"anchorY", b.anchorY * sy},
            {"size", b.size}
        });
    }
    return out;
#else
    Q_UNUSED(targetIds); Q_UNUSED(patch); Q_UNUSED(gestureGen);
    return {};
#endif
}

void Backend::prepareCaptionPreviewBase() {
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || !scrubGraph_) return;
    const auto curSeq = currentSequenceIdQml();
    const int curRev = revision();
    const int curFrame = playhead_;
    const int limit = previewLimit_;
    if (!baseProgramFrame_.isNull() && baseProgramFrameIndex_ == curFrame &&
        baseProgramSequence_ == curSeq && baseProgramRevision_ == curRev &&
        baseProgramLimit_ == limit) return;
    decodeCleanProgramBaseAsync(curSeq, curRev, curFrame, limit);
#endif
}

void Backend::setCaptionPreview(const QString& json, int gestureGen) {
#ifdef MANDUO_HAS_MEDIA
    if (!session_) return;
    captionPreviewActive_ = true;
    captionPreviewGestureGen_ = gestureGen;
    captionPreviewJson_ = json;
    renderCaptionPreviewOverlay();
#else
    Q_UNUSED(json);
    Q_UNUSED(gestureGen);
#endif
}

void Backend::clearCaptionPreview() {
#ifdef MANDUO_HAS_MEDIA
    if (!captionPreviewActive_) return;
    captionPreviewActive_ = false;
    captionPreviewJson_.clear();
    if (!session_) return;
    if (!baseProgramFrame_.isNull() && baseProgramFrameIndex_ == playhead_ &&
        baseProgramSequence_ == currentSequenceIdQml() && baseProgramRevision_ == revision() &&
        baseProgramLimit_ == previewLimit_) {
        QImage composited = baseProgramFrame_.format() == QImage::Format_RGB32
            ? baseProgramFrame_.copy()
            : baseProgramFrame_.convertToFormat(QImage::Format_RGB32);
        const auto& seq = viewSequence();
        if (!seq.captions.empty()) {
            manduo::media::overlayMonitorCaptions(composited, seq.captions, playhead_);
        }
        publishMonitorFrame(true, composited, playhead_);
        emit framesChanged();
    } else {
        requestPicture(true, false);
    }
#endif
}

void Backend::decodeCleanProgramBaseAsync(const QString& curSeq, int curRev, int curFrame, int limit) {
#ifdef MANDUO_HAS_MEDIA
    if (!scrubGraph_) return;
    if (baseDecodeInFlight_) {
        baseDecodePending_ = true;
        return;
    }
    baseDecodeInFlight_ = true;
    baseDecodePending_ = false;
    auto graph = scrubGraph_;
    auto alive = alive_;
    QPointer<Backend> self(this);
    auto* watcher = new QFutureWatcher<QImage>(this);
    connect(watcher, &QFutureWatcher<QImage>::finished, this, [self, alive, watcher, curSeq, curRev, curFrame, limit] {
        const auto base = watcher->result();
        watcher->deleteLater();
        if (!alive->load() || !self) return;
        self->baseDecodeInFlight_ = false;
        const bool currentKeyMatches = (self->playhead_ == curFrame && self->revision() == curRev &&
                                        self->currentSequenceIdQml() == curSeq && self->previewLimit_ == limit);
        if (!base.isNull() && currentKeyMatches) {
            self->baseProgramFrame_ = base.format() == QImage::Format_RGB32
                ? base : base.convertToFormat(QImage::Format_RGB32);
            self->baseProgramFrameIndex_ = curFrame;
            self->baseProgramRevision_ = curRev;
            self->baseProgramLimit_ = limit;
            self->baseProgramSequence_ = curSeq;
        }
        const bool reRender = self->captionPreviewActive_ && (currentKeyMatches || self->baseDecodePending_);
        self->baseDecodePending_ = false;
        if (reRender) {
            self->renderCaptionPreviewOverlay();
        }
    });
    watcher->setFuture(QtConcurrent::run([graph, curFrame, limit]() -> QImage {
        try {
            const auto obsolete = [] { return false; };
            // Use a thread-local MonitorReader so we never race with renderPendingScrub on graph->reader.
            manduo::Sequence noCaps = graph->sequence;
            noCaps.captions.clear();
            noCaps.audioTracks.clear();
            manduo::media::MonitorReader localReader;
            if (manduo::media::MonitorReader::supportsSize(noCaps.width, noCaps.height)) {
                QImage img = localReader.program(noCaps, graph->paths, curFrame, limit, obsolete, false);
                if (!img.isNull()) {
                    return img.format() == QImage::Format_RGB32 ? img : img.convertToFormat(QImage::Format_RGB32);
                }
            }
            // Windowed picture-only copy matching ScrubGraph::preparePicture(curFrame) for fast decode.
            manduo::Sequence picture = noCaps;
            for (auto& track : picture.videoTracks) {
                manduo::Id incoming;
                std::erase_if(track.clips, [&](auto& clip) {
                    if (!clip.enabled || track.hidden) return true;
                    if (clip.timeline.end <= curFrame) return true;
                    if (!incoming.empty() && clip.clipId == incoming) {
                        clip.transform.transition = {};
                        return false;
                    }
                    if (clip.timeline.begin > curFrame) return true;
                    incoming = clip.transform.transition.incoming;
                    return false;
                });
            }
            const bool hasPicture = std::any_of(picture.videoTracks.begin(), picture.videoTracks.end(),
                                                [](const auto& track) { return !track.clips.empty(); });
            manduo::media::Engine eng;
            eng.setMediaInputs(graph->paths);
            eng.setMinFrames(graph->length);
            if (!eng.buildGraph(hasPicture ? picture : noCaps)) return {};
            int w = 0, h = 0;
            std::vector<uint8_t> rgb;
            if (!eng.getFrameRgb(curFrame, w, h, rgb, limit)) return {};
            return QImage(rgb.data(), w, h, w * 3, QImage::Format_RGB888).convertToFormat(QImage::Format_RGB32);
        } catch (...) { return {}; }
    }));
#else
    Q_UNUSED(curSeq); Q_UNUSED(curRev); Q_UNUSED(curFrame); Q_UNUSED(limit);
#endif
}

void Backend::renderCaptionPreviewOverlay() {
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || !captionPreviewActive_) return;
    const auto curSeq = currentSequenceIdQml();
    const int curRev = revision();
    const int curFrame = playhead_;
    std::vector<manduo::Cue> tempCues;
    try {
        tempCues = nlohmann::json::parse(captionPreviewJson_.toStdString()).get<std::vector<manduo::Cue>>();
    } catch (...) { return; }

    auto drawOnBase = [&](const QImage& base) {
        if (base.isNull()) return;
        QImage composited = base.format() == QImage::Format_RGB32
            ? base.copy()
            : base.convertToFormat(QImage::Format_RGB32);
        if (!tempCues.empty()) {
            manduo::media::overlayMonitorCaptions(composited, tempCues, curFrame);
        }
        publishMonitorFrame(true, composited, curFrame);
        emit framesChanged();
    };

    if (!baseProgramFrame_.isNull() && baseProgramFrameIndex_ == curFrame &&
        baseProgramSequence_ == curSeq && baseProgramRevision_ == curRev &&
        baseProgramLimit_ == previewLimit_) {
        drawOnBase(baseProgramFrame_);
        return;
    }
    decodeCleanProgramBaseAsync(curSeq, curRev, curFrame, previewLimit_);
#endif
}

QVariantMap Backend::planCaptionMixdown(const QVariantMap& request) const {
#ifdef MANDUO_HAS_MEDIA
    if (!session_) return {{"ok", false}, {"code", "no_project"}, {"message", "请先打开工程"}};
    try {
        auto jsonReq = nlohmann::json::parse(QJsonDocument(QJsonObject::fromVariantMap(request)).toJson(QJsonDocument::Compact).toStdString());
        const auto plan = manduo::application::planDesktopSpeechMixdown(session_->store(), jsonReq);
        return QJsonDocument::fromJson(QByteArray::fromStdString(plan.dump())).object().toVariantMap();
    } catch (const std::exception& e) {
        return {{"ok", false}, {"code", "invalid_request"}, {"message", QString::fromUtf8(e.what())}};
    }
#else
    Q_UNUSED(request);
    return {{"ok", false}, {"code", "no_media"}, {"message", "请检查媒体组件"}};
#endif
}

int Backend::verifyMixdownV14ForTest(const QString& audioPath) {
#ifdef MANDUO_HAS_MEDIA
    if (!session_) return 431;
    // Generate a deterministic 6s 440Hz mono 16kHz PCM16 WAV fixture inside the temp project dir
    // so V14 never depends on whether the passed sample has an audio stream.
    Q_UNUSED(audioPath);
    const QString wavSrc = QDir(projectPath()).filePath(QStringLiteral("v14_tone.wav"));
    {
        QFile f(wavSrc);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return 432;
        const uint32_t sampleRate = 16000;
        const uint32_t totalSamples = sampleRate * 6;
        const uint32_t dataBytes = totalSamples * 2;
        const uint32_t riffSize = 36 + dataBytes;
        QByteArray hdr;
        hdr.reserve(44);
        hdr.append("RIFF", 4);
        auto appendU32 = [&](uint32_t v) { hdr.append(reinterpret_cast<const char*>(&v), 4); };
        auto appendU16 = [&](uint16_t v) { hdr.append(reinterpret_cast<const char*>(&v), 2); };
        appendU32(riffSize);
        hdr.append("WAVEfmt ", 8);
        appendU32(16);
        appendU16(1); // PCM
        appendU16(1); // mono
        appendU32(sampleRate);
        appendU32(sampleRate * 2);
        appendU16(2);
        appendU16(16);
        hdr.append("data", 4);
        appendU32(dataBytes);
        f.write(hdr);
        std::vector<int16_t> samples(totalSamples);
        for (uint32_t i = 0; i < totalSamples; ++i) {
            samples[i] = static_cast<int16_t>(12000.0 * std::sin(2.0 * 3.14159265358979323846 * 440.0 * i / sampleRate));
        }
        f.write(reinterpret_cast<const char*>(samples.data()), dataBytes);
    }
    if (!importFiles({wavSrc})) return 433;
    const auto aid = selectedAssetId().toStdString();
    auto seq = viewSequence();
    if (seq.frameRate.num != 25 || seq.frameRate.den != 1) return 434;
    std::vector<manduo::Command> ops;
    if (seq.audioTracks.size() < 2) {
        ops.emplace_back(manduo::AddTrack{"A2", manduo::TrackKind::Audio});
    }
    // 40 contiguous 3-frame cut clips on A1 spanning [250, 370) (crosses frame 300).
    for (int i = 0; i < 40; ++i) {
        const int64_t t0 = 250 + i * 3;
        const int64_t t1 = t0 + 3;
        const int64_t s0 = i * 3;
        const int64_t s1 = s0 + 3;
        ops.emplace_back(manduo::InsertClip{
            "A1", "v14_a1_" + std::to_string(i), aid,
            {t0, t1}, sourceFromFrames(s0, seq.frameRate), sourceFromFrames(s1, seq.frameRate),
            std::nullopt
        });
    }
    // Separate clip on A2 at [0, 100) that must be excluded when trackIds=["A1"].
    ops.emplace_back(manduo::InsertClip{
        "A2", "v14_a2_0", aid,
        {0, 100}, sourceFromFrames(0, seq.frameRate), sourceFromFrames(100, seq.frameRate),
        std::nullopt
    });
    if (!commitOps(std::move(ops), QStringLiteral("V14 setup"))) return 435;
    const auto plan = planCaptionMixdown({
        {"scope", "track"},
        {"trackIds", QStringList{"A1"}},
        {"sequenceId", currentSequenceIdQml()},
        {"expectedRevision", revision()}
    });
    if (!plan.value("ok").toBool()) return 436;
    if (plan.value("beginFrame").toLongLong() != 250 || plan.value("endFrame").toLongLong() != 370) return 437;
    if (plan.value("estimatedRequests").toInt() != 1) return 438;
    const auto selIds = plan.value("selectedTrackIds").toStringList();
    if (selIds != QStringList{"A1"}) return 439;
    // Build isolated A1-only mixSeq and run Engine::exportMixdownWav.
    auto mixSeq = viewSequence();
    mixSeq.videoTracks.clear();
    mixSeq.audioTracks.erase(std::remove_if(mixSeq.audioTracks.begin(), mixSeq.audioTracks.end(),
        [](const manduo::Track& t) { return t.trackId != "A1"; }), mixSeq.audioTracks.end());
    for (auto& t : mixSeq.audioTracks) { t.muted = false; t.solo = false; t.hidden = true; }
    const auto asset = session_->store().getAsset(aid);
    if (!asset) return 440;
    std::filesystem::path srcPath;
    if (asset->relativePath && !asset->relativePath->empty()) srcPath = session_->store().root() / manduo::pathFromUtf8(*asset->relativePath);
    else if (asset->originalPath && !asset->originalPath->empty()) srcPath = manduo::pathFromUtf8(*asset->originalPath);
    manduo::media::MediaInputs inputs;
    inputs[aid] = manduo::media::MediaInput{srcPath, asset->kindName(), asset->hasAudio};
    manduo::media::Engine engine;
    engine.setMediaInputs(inputs);
    if (!engine.buildGraph(mixSeq)) return 441;
    const std::filesystem::path outWav = (QDir(projectPath()).filePath(QStringLiteral("v14_mix.wav"))).toStdWString();
    const auto report = engine.exportMixdownWav(outWav, 250, 370);
    if (!report.ok || report.metrics.digitalSilence) return 442;
    const int64_t expectedSamples = 120LL * 16000 / 25; // 76800
    if (report.metrics.totalSamples != expectedSamples) return 443;
    // Inspect WAV header bytes for 1ch, 16000 Hz, 16-bit PCM.
    QFile wf(QString::fromStdWString(outWav.wstring()));
    if (!wf.open(QIODevice::ReadOnly)) return 444;
    const QByteArray wh = wf.read(44);
    if (wh.size() != 44 || wh.mid(0, 4) != "RIFF" || wh.mid(8, 4) != "WAVE") return 445;
    uint16_t channels = 0, bps = 0;
    uint32_t srate = 0;
    std::memcpy(&channels, wh.constData() + 22, 2);
    std::memcpy(&srate, wh.constData() + 24, 4);
    std::memcpy(&bps, wh.constData() + 34, 2);
    if (channels != 1 || srate != 16000 || bps != 16) return 446;
    // Verify commitRecognizedCaptions maps 1200ms..3600ms from F0=250 at 25fps to [280, 340) timeline-bound.
    QJsonArray segs;
    segs.append(QJsonObject{{"startMs", 1200}, {"endMs", 3600}, {"text", "跨切点验证"}});
    QString notice;
    int added = 0;
    QStringList addedIds;
    if (!commitRecognizedCaptions(segs, QStringLiteral("zh"), QStringLiteral("track"), QString(),
                                  250, 370, 6, 16, revision(), currentSequenceIdQml(),
                                  notice, added, addedIds, false) || added != 1 || addedIds.size() != 1) {
        return 447;
    }
    const auto caps = QJsonDocument::fromJson(captionData().toUtf8()).array();
    bool foundCross = false;
    for (const auto& v : caps) {
        const auto o = v.toObject();
        if (o["id"].toString() == addedIds.first()) {
            foundCross = (o["begin"].toInt() == 280 && o["end"].toInt() == 340 &&
                          o["binding"].toString() == "timeline" && o["clipId"].toString().isEmpty());
        }
    }
    if (!foundCross) return 448;
    return 0;
#else
    Q_UNUSED(audioPath);
    return 0;
#endif
}

QVariantList Backend::mergeShortCaptionCues(const QString& json, int minChars, int maxChars) const {
    QVariantList out;
#ifdef MANDUO_HAS_MEDIA
    std::string err;
    if (!manduo::application::validateLengthPrefs(minChars, maxChars, &err)) return out;
    try {
        auto cues = nlohmann::json::parse(json.toStdString()).get<std::vector<manduo::Cue>>();
        std::vector<manduo::application::TimedSegment> segs;
        segs.reserve(cues.size());
        const auto rate = viewSequence().frameRate;
        for (const auto& c : cues) {
            manduo::application::TimedSegment s;
            s.startMs = manduo::mulDivRound(c.begin, 1000LL * rate.den, rate.num);
            s.endMs = manduo::mulDivRound(c.end, 1000LL * rate.den, rate.num);
            s.text = c.text;
            segs.push_back(std::move(s));
        }
        int merged = 0;
        const auto result = manduo::application::mergeShortCues(segs, {minChars, maxChars}, &merged);
        for (const auto& s : result) {
            out.append(QVariantMap{
                {"begin", int(manduo::mulDivRound(s.startMs, rate.num, 1000LL * rate.den))},
                {"end", int(manduo::mulDivRound(s.endMs, rate.num, 1000LL * rate.den))},
                {"text", QString::fromStdString(s.text)}
            });
        }
    } catch (...) {}
#else
    Q_UNUSED(json); Q_UNUSED(minChars); Q_UNUSED(maxChars);
#endif
    return out;
}

QVariantMap Backend::splitCaptionAtText(const QString& cueId, int cursorPos, int playheadFrame,
                                        int expectedRevision, const QString& expectedSequence) {
    if (!session_) return {{"ok", false}, {"message", "请先打开工程"}};
    const auto curSeq = currentSequenceIdQml();
    if (!expectedSequence.isEmpty() && expectedSequence != curSeq)
        return {{"ok", false}, {"message", "序列已切换"}};
    auto seq = session_->store().loadSequence(curSeq.toStdString());
    if (seq.revision != expectedRevision)
        return {{"ok", false}, {"message", "工程或序列已变化，请刷新"}};
    auto idx = -1;
    for (int i = 0; i < int(seq.captions.size()); ++i) {
        if (seq.captions[i].id == cueId.toStdString()) { idx = i; break; }
    }
    if (idx < 0) return {{"ok", false}, {"message", "未找到目标字幕"}};
    const auto orig = seq.captions[idx];
    const QString text = QString::fromStdString(orig.text);
    const int pos = std::clamp(cursorPos, 0, int(text.size()));
    const QString leftText = text.left(pos).trimmed();
    const QString rightText = text.mid(pos).trimmed();
    if (leftText.isEmpty() || rightText.isEmpty())
        return {{"ok", false}, {"message", "拆分点两侧都必须有文字"}};
    if (playheadFrame <= orig.begin || playheadFrame >= orig.end)
        return {{"ok", false}, {"message", "请先将播放头移动到该字幕内部作为拆分时间锚点"}};
    manduo::Cue left = orig;
    left.end = playheadFrame;
    left.text = leftText.toStdString();
    manduo::Cue right = orig;
    right.id = allocateCaptionId(QStringLiteral("cue")).toStdString();
    right.begin = playheadFrame;
    right.text = rightText.toStdString();
    auto next = seq.captions;
    next[idx] = left;
    next.insert(next.begin() + idx + 1, right);
    lastRecognitionBatch_ = {};
    if (!commitOps({manduo::SetCaptions{std::move(next)}}, QStringLiteral("拆分字幕"),
                   nullptr, false, curSeq, expectedRevision)) {
        return {{"ok", false}, {"message", statusText()}};
    }
    return {{"ok", true}, {"leftId", QString::fromStdString(left.id)},
            {"rightId", QString::fromStdString(right.id)}, {"revision", revision()}};
}

QString Backend::applySingleStyleField(const QString& scopeMode, const QString& activeCueId,
                                       const QStringList& selectedIds, const QString& field,
                                       const QVariant& value, int expectedRevision,
                                       const QString& expectedSequence) {
    if (!session_) return QStringLiteral("未打开工程");
    static const QSet<QString> allowedFields = {
        "font", "size", "spacing", "color", "outlineColor", "outline",
        "background", "backgroundColor", "backgroundRadius", "align", "x", "y"
    };
    if (!allowedFields.contains(field)) return QStringLiteral("不支持的样式字段");
    const auto curSeq = currentSequenceIdQml();
    if (!expectedSequence.isEmpty() && expectedSequence != curSeq)
        return QStringLiteral("序列已切换");
    auto seq = session_->store().loadSequence(curSeq.toStdString());
    if (seq.revision != expectedRevision) return QStringLiteral("工程或序列已变化");

    const manduo::Cue* active = nullptr;
    for (const auto& c : seq.captions) {
        if (c.id == activeCueId.toStdString()) { active = &c; break; }
    }
    if (!active) return QStringLiteral("未找到目标字幕");

    const QSet<QString> explicitSet(selectedIds.begin(), selectedIds.end());
    auto isTarget = [&](const manduo::Cue& c) -> bool {
        if (scopeMode == QLatin1String("single")) return c.id == active->id;
        if (scopeMode == QLatin1String("selected")) return explicitSet.contains(QString::fromStdString(c.id));
        // Default S9: whole subtitle track (same language & layer, subtitle role only, including hidden).
        if (!active->isSubtitle()) return c.id == active->id;
        return c.isSubtitle() && c.language == active->language && c.layer == active->layer;
    };

    auto next = seq.captions;
    int changed = 0;
    for (auto& c : next) {
        if (!isTarget(c)) continue;
        if (field == QLatin1String("font")) c.font = value.toString().toStdString();
        else if (field == QLatin1String("size")) c.size = std::clamp(value.toInt(), 8, 360);
        else if (field == QLatin1String("spacing")) c.spacing = std::clamp(value.toInt(), 0, 60);
        else if (field == QLatin1String("color")) c.color = value.toString().toStdString();
        else if (field == QLatin1String("outlineColor")) c.outlineColor = value.toString().toStdString();
        else if (field == QLatin1String("outline")) c.outline = std::clamp(value.toInt(), 0, 20);
        else if (field == QLatin1String("background")) c.background = value.toBool();
        else if (field == QLatin1String("backgroundColor")) c.backgroundColor = value.toString().toStdString();
        else if (field == QLatin1String("backgroundRadius")) c.backgroundRadius = std::clamp(value.toInt(), 0, 60);
        else if (field == QLatin1String("x")) c.x = std::clamp(value.toInt(), 0, 100);
        else if (field == QLatin1String("y")) c.y = std::clamp(value.toInt(), 0, 100);
        else if (field == QLatin1String("align")) {
            const auto a = value.toString();
            if (a != "left" && a != "center" && a != "right") return QStringLiteral("无效对齐方式");
            c.align = a.toStdString();
        }
        ++changed;
    }
    if (!changed) return QStringLiteral("没有可更新的字幕");
    lastRecognitionBatch_ = {};
    if (!commitOps({manduo::SetCaptions{std::move(next)}}, QStringLiteral("修改字幕样式"),
                   nullptr, false, curSeq, expectedRevision)) {
        return statusText();
    }
    return {};
}

bool Backend::canRelayoutLastRecognition() const {
    if (!session_ || lastRecognitionBatch_.isEmpty()) return false;
    return lastRecognitionBatch_.value("revision").toInt(-1) == revision() &&
           lastRecognitionBatch_.value("sequenceId").toString() == currentSequenceIdQml();
}

QVariantMap Backend::relayoutLastRecognition(int minChars, int maxChars) {
#ifdef MANDUO_HAS_MEDIA
    if (!canRelayoutLastRecognition())
        return {{"ok", false}, {"message", "工程已变化，无法重新排版上次识别结果"}};
    std::string err;
    if (!manduo::application::validateLengthPrefs(minChars, maxChars, &err))
        return {{"ok", false}, {"message", QString::fromStdString(err)}};

    const auto batch = lastRecognitionBatch_;
    const auto oldIdsList = batch.value("addedIds").toArray();
    QSet<QString> oldIds;
    for (const auto& v : oldIdsList) oldIds.insert(v.toString());
    const auto curSeq = currentSequenceIdQml();
    const int baseRev = revision();
    auto seq = session_->store().loadSequence(curSeq.toStdString());
    auto savedCaptions = seq.captions;
    // Temporarily remove old batch IDs from the working copy before committing replacements.
    std::vector<manduo::Cue> kept;
    for (const auto& c : seq.captions) {
        if (!oldIds.contains(QString::fromStdString(c.id))) kept.push_back(c);
    }
    QString notice;
    int added = 0;
    QStringList newIds;
    // Re-run layout and layer assignment against kept captions in one atomic SetCaptions.
    const auto segments = batch.value("segments").toArray();
    const auto language = batch.value("language").toString();
    const auto scope = batch.value("scope").toString();
    const auto clipId = batch.value("clipId").toString();
    const int64_t f0 = batch.value("f0").toInteger();
    const int64_t f1 = batch.value("f1").toInteger();

    std::vector<manduo::application::TimedSegment> raw;
    for (const auto& sv : segments) {
        const auto obj = sv.toObject();
        manduo::application::TimedSegment seg;
        seg.startMs = obj.value("startMs").toInteger();
        seg.endMs = obj.value("endMs").toInteger();
        seg.text = obj.value("text").toString().toStdString();
        for (const auto& uv : obj.value("units").toArray()) {
            const auto uo = uv.toObject();
            seg.units.push_back({uo.value("startMs").toInteger(), uo.value("endMs").toInteger(),
                                 uo.value("text").toString().toStdString()});
        }
        raw.push_back(std::move(seg));
    }
    const auto laid = manduo::application::layoutRecognizedSubtitles(raw, {minChars, maxChars});
    const auto rate = seq.frameRate;
    std::vector<manduo::Cue> incoming;
    for (const auto& ls : laid.cues) {
        manduo::Cue c;
        c.id = allocateCaptionId(QStringLiteral("cue")).toStdString();
        c.begin = f0 + manduo::mulDivRound(ls.startMs, rate.num, 1000LL * rate.den);
        c.end = f0 + manduo::mulDivRound(ls.endMs, rate.num, 1000LL * rate.den);
        if (c.end <= c.begin && c.begin < f1) c.end = c.begin + 1;
        if (c.end <= c.begin) continue;
        c.text = ls.text;
        c.language = language.toStdString();
        c.title = false;
        c.role = "subtitle";
        c.binding = (scope == QLatin1String("clip") && !clipId.isEmpty()) ? "clip" : "timeline";
        c.clipId = (c.binding == "clip") ? clipId.toStdString() : std::string{};
        incoming.push_back(std::move(c));
    }
    auto overlaps = [](const manduo::Cue& a, const manduo::Cue& b) { return a.begin < b.end && b.begin < a.end; };
    for (auto& cue : incoming) {
        int chosenLayer = -1;
        for (int cand = 0; cand <= 999; ++cand) {
            bool blocked = false;
            for (const auto& old : kept) {
                if (old.visible && old.isSubtitle() && old.language == cue.language && old.layer == cand && overlaps(old, cue)) {
                    blocked = true;
                    break;
                }
            }
            if (!blocked) { chosenLayer = cand; break; }
        }
        if (chosenLayer < 0) return {{"ok", false}, {"message", "字幕层已满，无法重新排版"}};
        cue.layer = chosenLayer;
        newIds.append(QString::fromStdString(cue.id));
        kept.push_back(cue);
        ++added;
    }
    std::stable_sort(kept.begin(), kept.end(), [](const auto& a, const auto& b) { return a.begin < b.begin; });
    if (!commitOps({manduo::SetCaptions{std::move(kept)}}, QStringLiteral("字幕重新排版"),
                   nullptr, false, curSeq, baseRev)) {
        return {{"ok", false}, {"message", statusText()}};
    }
    QJsonArray idArr;
    for (const auto& id : newIds) idArr.append(id);
    lastRecognitionBatch_["addedIds"] = idArr;
    lastRecognitionBatch_["revision"] = revision();
    if (!newIds.isEmpty()) selectCaptions({newIds.first()}, newIds.first(), revision(), curSeq);
    return {{"ok", true}, {"addedCount", added}, {"splitCount", laid.splitCount},
            {"mergedCount", laid.mergedCount}, {"overflowCount", laid.overflowCount},
            {"addedIds", newIds}};
#else
    Q_UNUSED(minChars); Q_UNUSED(maxChars);
    return {{"ok", false}, {"message", "请检查媒体组件"}};
#endif
}

bool Backend::commitRecognizedCaptions(const QJsonArray& segments, const QString& language,
                                       const QString& scope, const QString& clipId,
                                       int64_t f0, int64_t f1, int minChars, int maxChars,
                                       int expectedRevision, const QString& sequenceId,
                                       QString& notice, int& addedCount, QStringList& addedIds,
                                       bool cacheForRelayout) {
    addedCount = 0;
    addedIds.clear();
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || revision() != expectedRevision || viewSequence().sequenceId != sequenceId.toStdString()) {
        notice = QStringLiteral("工程或序列已变化，请重新选择识别范围");
        return false;
    }
    try {
        std::vector<manduo::application::TimedSegment> raw;
        raw.reserve(size_t(segments.size()));
        for (const auto& sv : segments) {
            const auto obj = sv.toObject();
            manduo::application::TimedSegment seg;
            seg.startMs = obj.value("startMs").toInteger();
            seg.endMs = obj.value("endMs").toInteger();
            seg.text = obj.value("text").toString().toStdString();
            for (const auto& uv : obj.value("units").toArray()) {
                const auto uo = uv.toObject();
                seg.units.push_back({uo.value("startMs").toInteger(), uo.value("endMs").toInteger(),
                                     uo.value("text").toString().toStdString()});
            }
            if (!seg.text.empty() && seg.endMs > seg.startMs) raw.push_back(std::move(seg));
        }
        if (raw.empty()) {
            notice = QStringLiteral("服务未返回有效句段");
            return false;
        }
        std::string prefErr;
        if (!manduo::application::validateLengthPrefs(minChars, maxChars, &prefErr)) {
            notice = QString::fromStdString(prefErr);
            return false;
        }
        const auto laid = manduo::application::layoutRecognizedSubtitles(raw, {minChars, maxChars});
        auto existing = viewSequence().captions;
        const auto rate = viewSequence().frameRate;
        std::vector<manduo::Cue> incoming;
        incoming.reserve(laid.cues.size());
        for (const auto& ls : laid.cues) {
            manduo::Cue c;
            c.id = allocateCaptionId(QStringLiteral("cue")).toStdString();
            // Exact integer time base mapping: F0 + round((tMs / 1000) * N / D).
            c.begin = f0 + manduo::mulDivRound(ls.startMs, rate.num, 1000LL * rate.den);
            c.end = f0 + manduo::mulDivRound(ls.endMs, rate.num, 1000LL * rate.den);
            if (c.end <= c.begin && c.begin < f1) c.end = c.begin + 1;
            if (c.begin < 0 || c.end <= c.begin) continue;
            c.text = ls.text;
            c.language = language.toStdString();
            c.title = false;
            c.role = "subtitle";
            // Mixdown sentences spanning cut points use timeline binding; only explicit clip mode binds clipId.
            if (scope == QLatin1String("clip") && !clipId.isEmpty()) {
                c.binding = "clip";
                c.clipId = clipId.toStdString();
            } else {
                c.binding = "timeline";
                c.clipId.clear();
            }
            incoming.push_back(std::move(c));
        }
        if (incoming.empty()) {
            notice = QStringLiteral("未生成有效时间线字幕");
            return false;
        }

        // Per-cue layer assignment (0..999): prefer one free layer for the entire batch first;
        // on internal overlaps or occupied slots, assign minimal non-overlapping layers per cue.
        auto overlaps = [](const manduo::Cue& a, const manduo::Cue& b) { return a.begin < b.end && b.begin < a.end; };
        int singleBatchLayer = -1;
        for (int cand = 0; cand <= 999; ++cand) {
            bool blocked = false;
            for (size_t i = 0; i < incoming.size() && !blocked; ++i) {
                for (size_t j = 0; j < i; ++j) if (overlaps(incoming[i], incoming[j])) { blocked = true; break; }
                for (const auto& old : existing) {
                    if (old.visible && old.isSubtitle() && old.language == incoming[i].language &&
                        old.layer == cand && overlaps(old, incoming[i])) { blocked = true; break; }
                }
            }
            if (!blocked) { singleBatchLayer = cand; break; }
        }
        if (singleBatchLayer >= 0) {
            for (auto& cue : incoming) cue.layer = singleBatchLayer;
        } else {
            std::vector<manduo::Cue> placed = existing;
            for (auto& cue : incoming) {
                int chosenLayer = -1;
                for (int cand = 0; cand <= 999; ++cand) {
                    bool blocked = false;
                    for (const auto& p : placed) {
                        if (p.visible && p.isSubtitle() && p.language == cue.language &&
                            p.layer == cand && overlaps(p, cue)) { blocked = true; break; }
                    }
                    if (!blocked) { chosenLayer = cand; break; }
                }
                if (chosenLayer < 0) {
                    notice = tr("字幕层已满（冲突起帧 %1），未写入").arg(cue.begin);
                    return false;
                }
                cue.layer = chosenLayer;
                placed.push_back(cue);
            }
        }

        // Visual bounding-box avoidance against existing visible cues at the same frame.
        const auto seqW = viewSequence().width;
        const auto seqH = viewSequence().height;
        if (seqW > 0 && seqH > 0) {
            for (auto& cue : incoming) {
                const auto oldBoxes = manduo::media::layoutCaptions(seqW, seqH, existing, cue.begin);
                if (oldBoxes.empty()) continue;
                for (int step = 0; step < 8; ++step) {
                    const auto myBoxes = manduo::media::layoutCaptions(seqW, seqH, {cue}, cue.begin);
                    if (myBoxes.empty()) break;
                    const auto& mb = myBoxes.front();
                    bool hit = false;
                    for (const auto& ob : oldBoxes) {
                        if (ob.x < mb.x + mb.w && mb.x < ob.x + ob.w &&
                            ob.y < mb.y + mb.h && mb.y < ob.y + ob.h) {
                            hit = true;
                            break;
                        }
                    }
                    if (!hit || cue.y <= 12) break;
                    cue.y = std::max(8, cue.y - 9);
                }
            }
        }

        for (auto& cue : incoming) {
            addedIds.append(QString::fromStdString(cue.id));
            existing.push_back(std::move(cue));
            ++addedCount;
        }
        std::stable_sort(existing.begin(), existing.end(), [](const auto& a, const auto& b) { return a.begin < b.begin; });
        if (!commitOps({manduo::SetCaptions{std::move(existing)}}, QStringLiteral("识别字幕"),
                       nullptr, false, sequenceId, expectedRevision)) {
            notice = statusText();
            addedCount = 0;
            addedIds.clear();
            return false;
        }
        if (cacheForRelayout) {
            QJsonArray idArr;
            for (const auto& id : addedIds) idArr.append(id);
            lastRecognitionBatch_ = {
                {"segments", segments},
                {"language", language},
                {"scope", scope},
                {"clipId", clipId},
                {"f0", f0},
                {"f1", f1},
                {"addedIds", idArr},
                {"sequenceId", sequenceId},
                {"revision", revision()}
            };
        }
        notice = tr("已写入 %1 条字幕").arg(addedCount);
        if (laid.overflowCount > 0) notice += tr("（%1 条超长因缺词时码保留原句）").arg(laid.overflowCount);
        return true;
    } catch (...) {
        notice = QStringLiteral("请检查识别字幕的文字和时间");
        addedCount = 0;
        addedIds.clear();
        return false;
    }
#else
    Q_UNUSED(segments); Q_UNUSED(language); Q_UNUSED(scope); Q_UNUSED(clipId);
    Q_UNUSED(f0); Q_UNUSED(f1); Q_UNUSED(minChars); Q_UNUSED(maxChars);
    Q_UNUSED(expectedRevision); Q_UNUSED(sequenceId); Q_UNUSED(cacheForRelayout);
    notice = QStringLiteral("请检查媒体组件");
    return false;
#endif
}

bool Backend::saveCaptions(const QString& json,int expectedRevision,const QString& expectedSequence) {
    if (!session_) return false;
    const auto curSeq = currentSequenceIdQml();
    if (curSeq.isEmpty() || (!expectedSequence.isEmpty() && expectedSequence != curSeq)) {
        refresh("工程或序列已变化，请重新打开字幕");
        return false;
    }
    if (revision() != expectedRevision) {
        refresh("工程或序列已变化，请重新打开字幕");
        return false;
    }
    try {
        auto cues=nlohmann::json::parse(json.toStdString()).get<std::vector<manduo::Cue>>();
        std::stable_sort(cues.begin(),cues.end(),[](const auto& a,const auto& b){return a.begin<b.begin;});
        lastRecognitionBatch_ = {};
        return commitOps({manduo::SetCaptions{std::move(cues)}},"编辑字幕", nullptr, false, curSeq, expectedRevision);
    } catch (...) { refresh("请检查字幕文字、时间和样式");return false; }
}

bool Backend::captionFontAvailable(const QString& family) const {
    return family.isEmpty() || QFontDatabase::families().contains(family,Qt::CaseInsensitive);
}

bool Backend::recognizeCaptions(const QString& language,const QString& scope,const QString& sourceId,
                                const QString& modelId,const QString& configRevision,bool cloudConsent,
                                const QStringList& trackIds,int minChars,int maxChars,
                                bool allowChunking,qint64 maxInputBytes,qint64 maxDurationMs) {
#ifndef MANDUO_HAS_MEDIA
    refresh("请检查媒体组件");return false;
#else
    if (!session_ || recognitionTask_.active) return false;
    auto owner=session_;
    const auto seq=viewSequence();
    QJsonObject request;
    QVariantMap retryWindows;
    int attempt = 1;
    QString taskId;
    if (scope=="retry") {
        if (recognitionRetry_.isEmpty() || !recognitionHasRetryableFailures_) {
            refresh("没有可重试的失败窗口");
            return false;
        }
        // D12: Restore frozen request FIRST before validating source/model/consent.
        request = recognitionRetry_;
        retryWindows = recognitionWindows_;
        if (request["projectPath"].toString()!=projectPath() || request["expectedRevision"].toInteger()!=seq.revision ||
            request["sequenceId"].toString().toStdString()!=seq.sequenceId) {
            clearCaptionRetry();
            refresh("工程已变化，请重新选择识别范围");
            return false;
        }
        taskId = recognitionTask_.taskId.isEmpty() ? QStringLiteral("asr-%1").arg(++taskIdSerial_) : recognitionTask_.taskId;
        attempt = recognitionTask_.attempt + 1;
    } else {
        if (language.trimmed().isEmpty()) return false;
        std::string prefErr;
        if (!manduo::application::validateLengthPrefs(minChars, maxChars, &prefErr)) {
            refresh(QString::fromStdString(prefErr));
            return false;
        }
        const auto source=sourceId.isEmpty()?QStringLiteral("bigbear"):sourceId;
        QJsonArray tracksArr;
        for (const auto& tid : trackIds) if (!tid.isEmpty()) tracksArr.append(tid);
        const QString clipTarget = (scope == QLatin1String("clip")) ? referenceClipId_ : QString();
        if (scope == QLatin1String("range") && programOut_ <= programIn_) {
            refresh("请先设置时间线入出点");
            return false;
        }
        if ((scope == QLatin1String("track") || scope == QLatin1String("range")) && tracksArr.isEmpty()) {
            refresh("请至少勾选一条有效声音轨");
            return false;
        }
        if (scope == QLatin1String("clip") && clipTarget.isEmpty()) {
            refresh("片段模式下请先选择一个声音片段");
            return false;
        }
        request = QJsonObject{
            {"scope", scope},
            {"trackIds", tracksArr},
            {"clipId", clipTarget},
            {"language", language},
            {"sequenceId", QString::fromStdString(seq.sequenceId)},
            {"expectedRevision", qint64(seq.revision)},
            {"beginFrame", programIn_},
            {"endFrame", programOut_},
            {"projectPath", projectPath()},
            {"sourceId", source},
            {"modelId", modelId},
            {"configRevision", configRevision},
            {"desktopSubtitle", true},
            {"cloudConsent", cloudConsent},
            {"minChars", minChars},
            {"maxChars", maxChars},
            {"allowChunking", allowChunking},
            {"maxInputBytes", maxInputBytes},
            {"maxDurationMs", maxDurationMs}
        };
        clearCaptionRetry();
        taskId = QStringLiteral("asr-%1").arg(++taskIdSerial_);
    }

    const QString effSource = request.value("sourceId").toString(QStringLiteral("bigbear"));
    const bool custom = effSource != QLatin1String("bigbear");
    const QString effLang = request.value("language").toString();
    const QString effScope = request.value("scope").toString();
    const int effTrackCount = request.value("trackIds").toArray().size();
    const auto service=QString::fromStdString(manduo::application::discoverAny2Text());
    if (!custom && (!QFileInfo(service).isAbsolute() || !QFileInfo(service).isExecutable())) {
        refresh("请先打开比格熊后再识别字幕");return false;
    }
    if (!custom && manduo::application::readDesktopSubtitleGrant().empty()) {
        refresh("请先打开比格熊后再识别字幕");return false;
    }

    const auto rev = seq.revision;
    const QString seqId = request.value("sequenceId").toString();
    const quint64 batchToken = ++recognitionToken_;
    const quint64 sessGen = sessionGen_;
    auto token = recognition_ = std::make_shared<std::atomic_bool>(false);
    auto alive = alive_;
    QPointer<Backend> self(this);

    recognitionTask_ = RecognitionTaskState{};
    recognitionTask_.taskId = taskId;
    recognitionTask_.attempt = attempt;
    recognitionTask_.sessionGen = sessGen;
    recognitionTask_.sequenceId = seqId;
    recognitionTask_.expectedRevision = rev;
    recognitionTask_.status = QStringLiteral("running");
    recognitionTask_.stage = QStringLiteral("prepare");
    recognitionTask_.active = true;
    recognitionTask_.committing = false;
    recognitionTask_.writeEligible = true;
    recognitionTask_.summary = QStringLiteral("%1 · %2 · %3 · %4")
        .arg(custom ? QStringLiteral("自配服务") : QStringLiteral("比格熊"))
        .arg(effScope == QLatin1String("clip") ? QStringLiteral("所选片段")
             : effScope == QLatin1String("range") ? QStringLiteral("时间线选区")
             : QStringLiteral("%1 轨整轨").arg(effTrackCount))
        .arg(effLang)
        .arg(request.value("modelId").toString().isEmpty() ? QStringLiteral("默认模型") : request.value("modelId").toString());
    recognitionTask_.startedAtMs = QDateTime::currentMSecsSinceEpoch();
    recognitionTask_.elapsedSec = 0;
    recognitionClock_.restart();
    recognitionElapsedTimer_.start();
    emit recognizingChanged();
    emit recognitionStageChanged();
    emit recognitionTaskChanged();

    auto logDiag = [&](const QString& status, bool stopConfirmed, int addedCount, const QString& rejectReason) {
        const nlohmann::json diag{
            {"taskId", taskId.toStdString()},
            {"attempt", attempt},
            {"sessionGen", sessGen},
            {"status", status.toStdString()},
            {"elapsedSec", recognitionTask_.elapsedSec},
            {"stopConfirmed", stopConfirmed},
            {"addedCount", addedCount},
            {"rejectReason", rejectReason.toStdString()}
        };
        std::cerr << "[MANDUO_ASR_DIAG] " << diag.dump() << std::endl;
    };

    auto* job=new QFutureWatcher<QJsonObject>(this);
    connect(job,&QFutureWatcher<QJsonObject>::finished,this,[=,this] {
        const auto result=job->result();job->deleteLater();
        if (!alive->load()) return;
        if (batchToken != recognitionToken_) return;

        // D12: Do NOT release active slot before validation & atomic commit.
        const bool cancelled = (*token) || !recognitionTask_.writeEligible ||
                               result.value("code").toString() == QLatin1String("cancelled");
        if (cancelled) {
            const bool stopConfirmed = result.value("stopConfirmed").toBool(false);
            const QString msg = stopConfirmed
                ? QStringLiteral("已停止识别")
                : QStringLiteral("已停止等待，本次结果不会写入，服务可能仍在运行或计费");
            const QString st = stopConfirmed ? QStringLiteral("stopped") : QStringLiteral("unconfirmed_stop");
            clearCaptionRetry();
            logDiag(st, stopConfirmed, 0, QStringLiteral("cancelled"));
            publishRecognitionTerminal(st, msg, false, 0, {}, stopConfirmed, !stopConfirmed);
            return;
        }
        if (owner != session_) {
            clearCaptionRetry();
            logDiag(QStringLiteral("failed"), false, 0, QStringLiteral("project_changed"));
            publishRecognitionTerminal(QStringLiteral("failed"), QStringLiteral("工程已切换，未写入识别结果"), false, 0, {}, false, false);
            return;
        }
        if (revision() != rev || viewSequence().sequenceId != seqId.toStdString()) {
            clearCaptionRetry();
            logDiag(QStringLiteral("failed"), false, 0, QStringLiteral("stale_revision"));
            publishRecognitionTerminal(QStringLiteral("failed"), QStringLiteral("工程或序列已有新编辑，已拒绝过期识别结果"), false, 0, {}, false, false);
            return;
        }
        if (captionPreviewActive_ || hasPendingCaptionEdit_) {
            clearCaptionRetry();
            logDiag(QStringLiteral("failed"), false, 0, QStringLiteral("pending_user_edit"));
            publishRecognitionTerminal(QStringLiteral("failed"), QStringLiteral("存在未提交的字幕编辑，已保留您的编辑并拒绝覆盖"), false, 0, {}, false, false);
            return;
        }

        const auto failedWindows = result.value("failedWindows").toArray();
        const bool unknownOutcome = result.value("unknownOutcome").toBool(false);
        QString notice = result.value("message").toString();
        if (!failedWindows.isEmpty()) {
            const auto winResults = result.value("windowResults").toObject().toVariantMap();
            if (!unknownOutcome && result.value("code").toString() != QLatin1String("asr_catalog_error")) {
                bool allRetryable = true;
                for (const auto& fw : failedWindows) {
                    if (!fw.toObject().value("retryable").toBool(false)) allRetryable = false;
                }
                if (allRetryable) {
                    recognitionWindows_ = winResults;
                    recognitionRetry_ = request;
                    recognitionHasRetryableFailures_ = true;
                    notice = tr("%1 个窗口失败，可仅重试失败窗口：%2").arg(failedWindows.size()).arg(notice);
                } else {
                    clearCaptionRetry();
                }
            } else {
                clearCaptionRetry();
            }
            logDiag(QStringLiteral("failed"), false, 0, result.value("code").toString());
            publishRecognitionTerminal(QStringLiteral("failed"), notice, false, 0, {}, false, unknownOutcome);
            return;
        }
        if (!result.value("ok").toBool(false)) {
            clearCaptionRetry();
            const QString msg = notice.isEmpty() ? QStringLiteral("识别未完成") : notice;
            logDiag(QStringLiteral("failed"), false, 0, result.value("code").toString());
            publishRecognitionTerminal(QStringLiteral("failed"), msg, false, 0, {}, false, unknownOutcome);
            return;
        }

        // Enter non-cancellable atomic write critical section.
        recognitionTask_.committing = true;
        setRecognitionStage(QStringLiteral("write"), 100, 100, true);
        int added=0;
        QStringList addedIds;
        QString commitNotice;
        const bool committed = commitRecognizedCaptions(
            result.value("segments").toArray(),
            effLang,
            result.value("scope").toString(),
            result.value("clipId").toString(),
            result.value("f0").toInteger(),
            result.value("f1").toInteger(),
            request.value("minChars").toInt(6),
            request.value("maxChars").toInt(16),
            rev,
            seqId,
            commitNotice, added, addedIds, true);
        clearCaptionRetry();
        // D12: Only auto-select & steal focus when the user is actively viewing the recognition page.
        if (committed && !addedIds.isEmpty() && captionWorkspaceForeground_ && !playing_) {
            selectCaptions({addedIds.first()}, addedIds.first(), revision(), seqId);
        }
        logDiag(committed ? QStringLiteral("succeeded") : QStringLiteral("failed"),
                false, added, committed ? QString() : QStringLiteral("commit_failed"));
        publishRecognitionTerminal(committed ? QStringLiteral("succeeded") : QStringLiteral("failed"),
                                   commitNotice, committed, added, addedIds, false, false);
        if (!committed) refresh(commitNotice);
    });
    job->setFuture(QtConcurrent::run([=]()->QJsonObject {
        try {
            QString chosenModel=request.value("modelId").toString();
            QString cfgRev=request.value("configRevision").toString();
            QString location;
            nlohmann::json catalog;
            if (custom) catalog=manduo::application::listCustomSubtitleModels(effSource.toStdString());
            else catalog=manduo::application::listSubtitleModels();
            if (!catalog.value("ok", false)) {
                return QJsonObject{{"ok",false},{"code","asr_catalog_error"},
                                   {"message",QString::fromStdString(catalog.value("message", std::string("无法读取识别模型")))},
                                   {"segments",QJsonArray()},{"failedWindows",QJsonArray()}};
            }
            const auto models=catalog.value("models", nlohmann::json::array());
            int defaults=0;
            nlohmann::json picked;
            bool found=false;
            for (const auto& model:models) {
                if (model.value("isDefault", false)) ++defaults;
                if (!chosenModel.isEmpty() && model.value("id","")==chosenModel.toStdString()) { picked=model; found=true; }
            }
            if (chosenModel.isEmpty()) {
                if (defaults!=1) return QJsonObject{{"ok",false},{"message","没有唯一默认模型，请先选择"},{"segments",QJsonArray()},{"failedWindows",QJsonArray()}};
                for (const auto& model:models) if (model.value("isDefault", false)) { picked=model; found=true; chosenModel=QString::fromStdString(model.value("id","")); }
            }
            if (!found) return QJsonObject{{"ok",false},{"message","所选识别模型已不可用，请刷新后重选"},{"segments",QJsonArray()},{"failedWindows",QJsonArray()}};
            location=QString::fromStdString(picked.value("location", picked.value("runtimeScope", std::string("local"))));
            if (cfgRev.isEmpty()) cfgRev=QString::fromStdString(picked.value("configRevision", catalog.value("configRevision", std::string())));
            if (!cfgRev.isEmpty() && picked.contains("configRevision") && picked.value("configRevision","")!=cfgRev.toStdString())
                return QJsonObject{{"ok",false},{"message","识别配置已更新，请刷新后重选"},{"segments",QJsonArray()},{"failedWindows",QJsonArray()}};
            if (location==QLatin1String("cloud") && !request.value("cloudConsent").toBool())
                return QJsonObject{{"ok",false},{"message","请确认将所选音频发送到云端或外部服务后再识别"},{"segments",QJsonArray()},{"failedWindows",QJsonArray()}};
            manduo::application::SpeechAnalysisOptions opts;
            opts.asrCommand=service.toStdString();
            opts.asrArgs={"--mcp"};
            opts.language=effLang.toStdString();
            opts.modelId=chosenModel.toStdString();
            opts.sourceId=effSource.toStdString();
            opts.configRevision=cfgRev.toStdString();
            opts.expectedLocation=location.toStdString();
            opts.desktopSubtitle=true;
            auto params=nlohmann::json::parse(QJsonDocument(request).toJson(QJsonDocument::Compact).toStdString());
            if (picked.contains("maxInputBytes") && picked["maxInputBytes"].is_number_unsigned())
                params["maxInputBytes"] = picked["maxInputBytes"];
            if (picked.contains("maxDurationMs") && picked["maxDurationMs"].is_number_unsigned())
                params["maxDurationMs"] = picked["maxDurationMs"];
            auto retryJson = nlohmann::json::parse(QJsonDocument(QJsonObject::fromVariantMap(retryWindows)).toJson(QJsonDocument::Compact).toStdString());
            const auto report=manduo::application::runDesktopMixdownSpeech(owner->store(),params,opts,token.get(),
                [self, alive, batchToken](int done,int total,const std::string& stage){
                    if (!alive->load() || !self) return;
                    const QString qstage = QString::fromStdString(stage);
                    QMetaObject::invokeMethod(self.data(), [self,alive,batchToken,done,total,qstage]{
                        if (!alive->load() || !self || batchToken != self->recognitionToken_ || !self->recognitionTask_.active) return;
                        const bool isMix = (qstage == QLatin1String("mix"));
                        const int winIdx = (!isMix && total > 1) ? std::min(total, done + 1) : 0;
                        const int winCnt = (!isMix && total > 1) ? total : 0;
                        self->setRecognitionStage(qstage, done, total, isMix && total > 0, winIdx, winCnt);
                    }, Qt::QueuedConnection);
                }, retryJson);
            return QJsonDocument::fromJson(QByteArray::fromStdString(report.dump())).object();
        } catch (...) {
            return QJsonObject{{"ok",false},{"message","读取素材失败，请检查原件"},{"segments",QJsonArray()},{"failedWindows",QJsonArray()}};
        }
    }));
    return true;
#endif
}

QString Backend::importCaptions(const QString& path) {
    if (!session_) return {};
    auto file=path.isEmpty()?nativeOpenJsonFile(nativeDialogOwnerWindow(),true):path;
    if (file.isEmpty()) return {};
    QFile input(file);
    if (!input.open(QIODevice::ReadOnly) || input.size()>16*1024*1024) {refresh("请检查字幕文件及大小（最大 16 MB）");return {}; }
    auto bytes=input.readAll();
    if (!bytes.isValidUtf8()) {refresh("请先将字幕另存为 UTF-8");return {}; }
    QString doc=QString::fromUtf8(bytes).replace("\r\n","\n").replace('\r','\n').trimmed();
    static const QRegularExpression timing(R"(^(?:(\d{1,3}):)?(\d\d):(\d\d)[,.](\d{3})\s+-->\s+(?:(\d{1,3}):)?(\d\d):(\d\d)[,.](\d{3})(?:\s+.*)?$)");
    auto& store=session_->store();
    const double fps=double(store.frameRateNum())/store.frameRateDen();
    std::vector<manduo::Cue> cues;
    auto invalid=[this]()->QString {refresh("字幕时码或正文有误，请检查文件");return {};};
    for (auto block:doc.split(QRegularExpression("\\n(?:[ \\t]*\\n)+(?=(?:[^\\n]*\\n)?[^\\n]*-->|NOTE |STYLE|REGION)"),Qt::SkipEmptyParts)) {
        auto lines=block.trimmed().split('\n');
        if (lines.first().startsWith("WEBVTT") || lines.first().startsWith("NOTE ") ||
            lines.first()=="STYLE" || lines.first()=="REGION") continue;
        if (!lines.first().contains("-->")) lines.removeFirst();
        if (lines.size()<2) return invalid();
        const auto match=timing.match(lines.takeFirst().trimmed());
        if (!match.hasMatch()) return invalid();
        auto frame=[&](int i) -> qint64 {
            auto n=[&](int j){return match.captured(i+j).toInt();};
            if (n(1)>59 || n(2)>59) return -1;
            return qRound64((n(0)*3600+n(1)*60+n(2)+n(3)/1000.)*fps);
        };
        manduo::Cue cue;
        cue.id = allocateCaptionId(QStringLiteral("cue")).toStdString();
        cue.begin=frame(1);
        cue.end=frame(5);
        // SRT and VTT sidecars encode interior empty lines as a single space.
        for (auto& line:lines) if (line==" ") line.clear();
        cue.text=lines.join('\n').trimmed().toStdString();
        if (cue.begin<0 || cue.end<=cue.begin || cue.text.empty()) return invalid();
        cues.push_back(std::move(cue));
    }
    if (cues.empty()) return invalid();
    return QString::fromStdString(nlohmann::json(cues).dump());
}

bool Backend::exportCaptions(const QString& json,const QString& format,const QString& path) {
    if (!session_ || (format!="srt" && format!="vtt")) return false;
    auto& store=session_->store();
    auto stamp=[&](qint64 f) {
        auto t=qRound64(1000.*f*store.frameRateDen()/store.frameRateNum());
        return QString("%1:%2:%3%4%5").arg(t/3600000,2,10,QChar('0')).arg(t/60000%60,2,10,QChar('0'))
            .arg(t/1000%60,2,10,QChar('0')).arg(format=="srt"?",":".").arg(t%1000,3,10,QChar('0'));
    };
    QString body=format=="vtt"?"WEBVTT\n\n":"";
    int index=0;
    try {
        auto cues=nlohmann::json::parse(json.toStdString()).get<std::vector<manduo::Cue>>();
        std::stable_sort(cues.begin(),cues.end(),[](const auto& a,const auto& b){return a.begin<b.begin;});
        for (const auto& c:cues) {
            if (!c.isSubtitle()) continue;
            if (c.begin<0 || c.end<=c.begin || c.text.empty()) {refresh("请检查字幕起止帧及正文");return false;}
            auto text=QString::fromStdString(c.text);
            text.replace(QRegularExpression("\\n(?=\\n)"),"\n ");
            body+=QString::number(++index)+"\n"+stamp(c.begin)+" --> "+stamp(c.end)+"\n"+text+"\n\n";
        }
    } catch (...) {refresh("请检查字幕格式");return false;}
    if (!index) {refresh("当前语言没有可导出的字幕");return false;}
    auto file=path.isEmpty()?nativeExportPath(false,format):path;
    if (file.isEmpty()) return false;
    if (QFileInfo(file).suffix().toLower()!=format) {refresh("请选择对应的字幕扩展名");return false;}
    QSaveFile out(file);
    auto data=body.toUtf8();
    if (!out.open(QIODevice::WriteOnly) || out.write(data)!=data.size() || !out.commit()) {
        refresh("未能保存字幕，请更换目录");return false;
    }
    refresh("已导出字幕 "+file);
    return true;
}

bool Backend::exportProjectFile(const QString& path)
{
    if (!session_ || path.isEmpty()) return false;
    nlohmann::json doc;
    doc["schema"] = 1;
    doc["project"] = session_->store().projectName();
    doc["projectId"] = session_->projectId();
    doc["canvas"] = canvasName_.toStdString();
    doc["revision"] = session_->store().currentRevision();
    doc["fps"] = {
        {"num", session_->store().frameRateNum()},
        {"den", session_->store().frameRateDen()}
    };
    const auto ids = session_->store().sequenceIds();
    if (!ids.empty())
        doc["sequence"] = nlohmann::json::parse(manduo::toJson(session_->store().loadSequence(ids.front())).dump());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        refresh("无法写入 " + path);
        return false;
    }
    const auto text = QByteArray::fromStdString(doc.dump(2));
    if (f.write(text) != text.size()) {
        refresh("导出写入不完整");
        return false;
    }
    refresh("已导出剪辑工程 JSON");
    return true;
}

bool Backend::exportProjectPrompt()
{
    if (!session_) {
        refresh("请先打开或新建工程");
        return false;
    }
    const auto path = nativeExportPath(false);
    if (path.isEmpty()) return false;
    return exportProjectFile(path);
}

void Backend::probeDeliveryCodecs() {
#ifdef MANDUO_HAS_MEDIA
    auto* task=new QFutureWatcher<QStringList>(this);
    connect(task,&QFutureWatcher<QStringList>::finished,this,[this,task]{
        task->deleteLater();
        emit deliveryCodecsReady(task->result());
    });
    task->setFuture(QtConcurrent::run([] {
        QStringList available;
        for (const auto& codec:manduo::media::Engine::deliveryCodecs()) available<<QString::fromStdString(codec);
        return available;
    }));
#else
    emit deliveryCodecsReady({});
#endif
}

QVariantMap Backend::deliveryPresets() const {
    return appSettings().value("delivery/presets").toMap();
}

bool Backend::setDeliveryPreset(const QString& name,const QVariantMap& value) {
    const auto key=name.trimmed();
    if (key.isEmpty() || key.size()>48) return false;
    auto all=deliveryPresets();
    if (value.isEmpty()) all.remove(key); else all.insert(key,value);
    auto settings=appSettings();
    settings.setValue("delivery/presets",all);
    settings.sync();
    if (settings.status()!=QSettings::NoError) { refresh("保存导出预设失败");return false; }
    refresh(value.isEmpty()?"已移除预设":"已保存预设");
    return true;
}

QString Backend::renderWarnings() const {
    if (!session_) return "请先打开工程";
    auto& store=session_->store();
    manduo::Sequence seq;
    try { seq=store.renderSequence(store.resolveSequence()); }
    catch (const std::exception& e) {return QString::fromUtf8(e.what());}
    QStringList muted,missing,fonts;
    for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks}) for (const auto& track:*tracks) {
        const auto name=QString::fromStdString(track.name.empty()?track.trackId:track.name);
        if (track.clips.empty()) continue;
        if (track.muted) muted<<name;
        for (const auto& clip:track.clips) {
            if (!clip.enabled) continue;
            const auto rec=store.getAsset(clip.assetVersionId);
            const auto label=QString::fromStdString(rec?rec->alias:clip.assetVersionId);
            if (!rec || !rec->originalPath || !QFileInfo::exists(QString::fromStdString(*rec->originalPath))) missing<<label;
            if (!track.muted && clip.audio.muted) muted<<label;
        }
    }
    const auto families=QFontDatabase::families();
    for (const auto& cue:seq.captions) {
        const auto family=QString::fromStdString(cue.font);
        if (cue.visible && !family.isEmpty() && !families.contains(family,Qt::CaseInsensitive)) fonts<<family;
    }
    QStringList warnings;
    auto append=[&](QString title,QStringList list) {
        if (list.empty()) return;
        list.removeDuplicates();
        warnings<<title+" "+list.mid(0,4).join("、")+(list.size()>4?QString(" 等 %1 项").arg(list.size()):QString{});
    };
    append("离线",missing);append("缺少字体，将使用替代字体",fonts);append("静音",muted);
    return warnings.join("  ·  ");
}

bool Backend::exportMediaPrompt(const QString& format,bool range,const QVariantMap& settings)
{
#ifdef MANDUO_HAS_MEDIA
    if (format!="mp4" && format!="mov" && format!="wav" && format!="png") return false;
    if (!session_ || session_->store().sequenceIds().empty()) {
        refresh(QStringLiteral("请先打开工程"));
        return false;
    }
    auto path=nativeExportPath(true,format);
    if (path.isEmpty()) return false;
    if (QFileInfo(path).suffix().toLower()!=format) { refresh(QStringLiteral("请选择匹配的文件扩展名")); return false; }
    return exportMediaFile(path,range,settings);
#else
    return false;
#endif
}

QString Backend::renderTargetIssue(const QString& path, const QJsonObject& expected) {
    const QFileInfo destination(path);
    if (!expected.isEmpty() && !samePathSizeMtime(expected,sourceFingerprint(path)))
        return QStringLiteral("目标文件已变化，请另选文件重新导出");
    if (session_) {
        try {
            const auto absolute=destination.absoluteFilePath();
            const auto canonical=destination.canonicalFilePath();
#ifdef Q_OS_WIN
            constexpr auto sensitivity=Qt::CaseInsensitive;
#else
            constexpr auto sensitivity=Qt::CaseSensitive;
#endif
            for (const auto& media:session_->store().mediaPaths()) {
                const auto original=QDir::cleanPath(QString::fromStdString(media));
                if (original.compare(absolute,sensitivity)==0 ||
                    (!canonical.isEmpty() && original.compare(canonical,sensitivity)==0))
                    return QStringLiteral("请另选文件，不能覆盖原素材");
            }
        } catch (const std::exception&) {
            return QStringLiteral("无法核对工程素材，请检查工程连接后重试");
        }
    }
    if (!destination.exists()) return {};
    if (!destination.isFile() || !destination.isWritable())
        return QStringLiteral("目标不可写，请更换文件或目录");
#ifdef Q_OS_WIN
    // Probe delete sharing without truncating or marking the target for deletion.
    // Replacement still has to succeed after encoding.
    const auto native=QDir::toNativeSeparators(destination.absoluteFilePath()).toStdWString();
    const auto handle=CreateFileW(native.c_str(),DELETE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                                  nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (handle!=INVALID_HANDLE_VALUE) CloseHandle(handle);
    else {
        const auto error=GetLastError();
        if (error==ERROR_SHARING_VIOLATION || error==ERROR_LOCK_VIOLATION)
            return QStringLiteral("目标文件被占用，请关闭后重试或更换文件名");
    }
#endif
    return {};
}

bool Backend::exportMediaFile(const QString& path,bool range,const QVariantMap& settings) {
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || session_->store().sequenceIds().empty()) return false;
    if (path.isEmpty()) return false;
    auto& store = session_->store();
    const auto revision = store.currentRevision();
    manduo::Sequence sequence;
    try { sequence=store.renderSequence(store.resolveSequence()); }
    catch (const std::exception& e) {refresh(QString::fromUtf8(e.what()));return false;}
    const auto format=QFileInfo(path).suffix().toLower();
    const bool still=format=="png";
    const int first=still?playhead_:range?programIn_:0;
    const int last=still?playhead_+1:range?programOut_:programLength_;
    if (first<0 || last<=first || last>programLength_) {refresh(QStringLiteral("请先选择有效的时间线范围"));return false;}
    if (format!="png" && format!="mp4" && format!="mov" && format!="wav") return false;
    for (const auto& job:renders_) if ((job.status=="queued" || job.status=="running")
        && QFileInfo(job.path).absoluteFilePath().compare(QFileInfo(path).absoluteFilePath(),Qt::CaseInsensitive)==0) {
        refresh(QStringLiteral("该文件已在队列中，请选择其他文件名"));return false;
    }
    QStringList offline;
    nlohmann::json media = nlohmann::json::object();
    const auto add = [&](const auto& tracks) {
        for (const auto& track : tracks) {
            for (const auto& clip : track.clips) {
                if (!clip.enabled || media.contains(clip.assetVersionId)) continue;
                const auto record = store.getAsset(clip.assetVersionId);
                if (!record || !record->originalPath || !QFileInfo::exists(QString::fromStdString(*record->originalPath))) {
                    offline<<QString::fromStdString(record?record->alias:clip.assetVersionId);continue;
                }
                if (record->originalPath) media[clip.assetVersionId] = {
                    {"sha256",record->sha256.value_or("")},
                    {"path",*record->originalPath},{"kind",record->kindName()},{"hasAudio",!record->kind || record->hasAudio}};
            }
        }
    };
    add(sequence.videoTracks);
    add(sequence.audioTracks);
    if (!offline.empty()) {refresh(QStringLiteral("请重新链接 ")+offline.join("、"));return false;}
    if (media.empty() || revision != store.currentRevision()) {
        refresh(QStringLiteral("请补齐时间线素材后重试导出"));
        return false;
    }
    const auto output=manduo::pathFromUtf8(path.toStdString());
    for (const auto& input : media) {
        std::error_code ec;
        if (std::filesystem::equivalent(output,manduo::pathFromUtf8(input.at("path").get<std::string>()),ec)) {
            refresh(QStringLiteral("请另选文件，不能覆盖原素材"));
            return false;
        }
    }
    const QFileInfo destination(path);
    const auto target=sourceFingerprint(path);
    if (const auto issue=renderTargetIssue(path); !issue.isEmpty()) {
        refresh(issue);
        return false;
    }
    auto options=QJsonObject::fromVariantMap(settings);
    options.insert("progress",true);
    const auto rate=options.value("rate").toInt(sequence.audioSampleRate),ch=options.value("channels").toInt(sequence.audioChannels);
    const auto duration=(last-first)/sequence.frameRate.toDouble();
    const auto kbps=options.value("kbps").toInt();
    const double proresRate=options.value("width").toDouble(sequence.width)*options.value("height").toDouble(sequence.height)*
        (options.value("fps").toDouble()>0 ? options.value("fps").toDouble()/std::max(1,options.value("fpsDen").toInt(1)) : sequence.frameRate.toDouble())*.25;
    const qint64 need=still?0:qint64(duration*(format=="wav"?rate*ch*2.:format=="mov"?proresRate+rate*ch*2.:(kbps+128)*125.));
    const QStorageInfo disk(destination.absolutePath());
    if (disk.isValid() && disk.bytesAvailable()>=0 && disk.bytesAvailable()<need) {
        refresh("保存空间不足，请更换磁盘");return false;
    }
    auto parsed=nlohmann::json::parse(QJsonDocument(options).toJson().toStdString());
    const auto snapshot=QByteArray::fromStdString(nlohmann::json{
        {"output",parsed},{"sequence",manduo::toJson(sequence)},{"media",media},{"beginFrame",first},{"endFrame",last}
    }.dump());
    renders_.append(RenderJob{++nextRender_,path,snapshot,revision,"queued",target});
    exportInProgress_=true;
    emit exportChanged();
    refresh(QStringLiteral("已加入导出队列"));
    QTimer::singleShot(0,this,&Backend::startRender);
    return true;
#else
    return false;
#endif
}

QVariantList Backend::exportJobs() const {
    QVariantList jobs;
    for (const auto& j:renders_) jobs.append(QVariantMap{{"id",j.id},{"file",QFileInfo(j.path).fileName()},
        {"revision",j.revision},{"state",j.status},{"percent",j.percent},{"error",j.error}});
    return jobs;
}

void Backend::manageExport(int id,const QString& action) {
    for (auto& j:renders_) if (j.id==id) {
        if (action=="folder") QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(j.path).absolutePath()));
        if (action=="cancel" && j.status=="running") {
            j.canceled=true;
            if (exportWorker_) exportWorker_->kill();
        } else if (action=="cancel" && j.status=="queued") {j.status="canceled";j.canceled=true;}
        else if (action=="retry" && (j.status=="failed" || j.status=="canceled")) {
            for (const auto& job:renders_) if ((job.status=="queued" || job.status=="running") &&
                QFileInfo(job.path).absoluteFilePath().compare(QFileInfo(j.path).absoluteFilePath(),Qt::CaseInsensitive)==0) return;
            j.status="queued";
            j.canceled=false;
            j.percent=0;
            j.error.clear();
            exportInProgress_=true;
        }
        emit exportChanged();
        QTimer::singleShot(0,this,&Backend::startRender);
        return;
    }
}

void Backend::endRender(bool success) {
    for (auto& job:renders_) if (job.id==runningRender_) {
        job.status=job.canceled?"canceled":success?"done":"failed";
        if (success) {job.snapshot.clear();job.percent=100;}
        break;
    }
    if (exportWorker_) exportWorker_->deleteLater();
    exportWorker_=nullptr;
    runningRender_=0;
    exportInProgress_=std::any_of(renders_.cbegin(),renders_.cend(),[](const auto& j){return j.status=="queued";});
    emit exportChanged();
    refresh(success?QStringLiteral("已导出成片"):QStringLiteral("导出已停止，请检查队列"));
    QTimer::singleShot(0,this,&Backend::startRender);
}

void Backend::startRender() {
    if (runningRender_) return;
    auto it=std::find_if(renders_.begin(),renders_.end(),[](const auto& j){return j.status=="queued";});
    if (it==renders_.end()) { exportInProgress_=false;return; }
    const auto path=it->path;
    const auto snapshot=it->snapshot;
    runningRender_=it->id;
    it->status="running";
    if (const auto issue=renderTargetIssue(path,it->target); !issue.isEmpty()) {
        it->error=issue;
        endRender(false);
        return;
    }
    auto* worker=exportWorker_=new QProcess(this);
    auto temporary=std::make_shared<QTemporaryDir>(QFileInfo(path).absolutePath()+"/.render-XXXXXX");
    if (!temporary->isValid()) {endRender(false);return;}
    const auto staged=temporary->filePath("result."+QFileInfo(path).suffix().toLower());
    connect(worker,&QProcess::readyReadStandardError,this,[this,worker] {
        if (worker!=exportWorker_) return;
        worker->setReadChannel(QProcess::StandardError);
        int percent=-1;
        while (worker->canReadLine()) {
            const auto line=worker->readLine().trimmed();
            if (line.startsWith("MD_PROGRESS ")) percent=line.mid(12).toInt();
            else qWarning().noquote()<<line;
        }
        if (percent<0) return;
        for (auto& j:renders_) if (j.id==runningRender_) {
            j.percent=std::clamp(percent,0,99);
            break;
        }
        emit exportChanged();
    });
    connect(worker,&QProcess::started,worker,[worker,snapshot]{
        worker->write(snapshot);
        worker->closeWriteChannel();
    });
    connect(worker,&QProcess::errorOccurred,this,[this,worker](QProcess::ProcessError error) {
        if (worker==exportWorker_ && error==QProcess::FailedToStart) endRender(false);
    });
    connect(worker,&QProcess::finished,this,[this,worker,path,staged,temporary](int code,QProcess::ExitStatus status) {
        if (worker!=exportWorker_) return;
        bool promoted=false;
        const auto found=std::find_if(renders_.cbegin(),renders_.cend(),[this](const auto& j){return j.id==runningRender_;});
        if (found!=renders_.cend() && !found->canceled && code==0 && status==QProcess::NormalExit && QFileInfo(staged).size()>0) {
            const auto issue=renderTargetIssue(path,found->target);
            if (issue.isEmpty()) {
                std::error_code ec;
                std::filesystem::rename(manduo::pathFromUtf8(staged.toStdString()),manduo::pathFromUtf8(path.toStdString()),ec);
                promoted=!ec;
            } else {
                for (auto& job:renders_) if (job.id==runningRender_) job.error=issue;
            }
        }
        if (!promoted) {
            const auto message=worker->readAllStandardOutput()+worker->readAllStandardError();
            qWarning().noquote()<<message;
            for (auto& j:renders_) if (j.id==runningRender_ && !j.canceled && j.error.isEmpty())
                j.error=message.contains("media_changed")?"原件已变更":message.contains("short_")?"请提高帧率":
                    message.contains("media_graph")?"检查素材和效果":message.contains("disk space")?"保存空间不足":
                    message.contains("encoder unavailable") || message.contains("hevc_") || message.contains("prores_")?
                        "编码不可用，请更换编码或检查驱动":code==0?"请关闭目标文件":"检查参数及空间";
        }
        endRender(promoted);
    });
    worker->setWorkingDirectory(QCoreApplication::applicationDirPath());
    worker->start(QCoreApplication::applicationDirPath()+"/manduo-cli.exe",{"export-snapshot","-",staged});
    emit exportChanged();
}

bool Backend::previewClipTransform(double scale, double rotationDeg, double x, double y)
{
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || !media_ || session_->store().sequenceIds().empty()) return false;
    ensureProgramGraph();
    auto seq = session_->store().renderSequence(session_->store().resolveSequence());
    auto* clip = manduo::findClip(seq, selectedClipId_.toStdString());
    if (!clip) return false;
    auto& t=clip->transform;
    t.scale=scale;t.rotationDeg=rotationDeg;t.x=x;t.y=y;
    if (!media_->buildGraph(seq)) return false;
    pullFrames();
    return true;
#else
    Q_UNUSED(scale); Q_UNUSED(rotationDeg); Q_UNUSED(x); Q_UNUSED(y);
    return false;
#endif
}

bool Backend::previewClipGain(double gainDb)
{
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || !media_ || session_->store().sequenceIds().empty()) return false;
    ensureProgramGraph();
    auto seq = session_->store().renderSequence(session_->store().resolveSequence());
    auto* clip = manduo::findClip(seq, selectedClipId_.toStdString());
    if (!clip) return false;
    clip->audio.gainDb = gainDb;
    clip->audio.muted=gainDb<=-60.;
    if (!media_->buildGraph(seq)) return false;
    pullFrames();
    return true;
#else
    Q_UNUSED(gainDb);
    return false;
#endif
}

QString Backend::clipPreviewUrl(const QString& clipId, int width, int height, bool defer, int offset, int fullWidth, double pixelsPerFrame)
{
    if (!session_ || clipId.isEmpty()) return {};
    // A zoomed strip can end with a single pixel. Padding its last page
    // would shift the source interval back into the preceding page.
    width = std::clamp(width,1,2048);
    height = std::clamp(height,8,768);
    // The timeline can expose whole pages outside the committed edit. Offsets
    // stay relative to the original cut, independent of the moving trim edge.
    const bool extension=pixelsPerFrame>0 && (offset<0 || offset>=fullWidth);
    if (!extension) {
        fullWidth=std::max(width,fullWidth);
        offset=std::clamp(offset,0,fullWidth-width);
    }
    const auto& seq=viewSequence();
    const auto item=stripClips_.find(clipId.toStdString());
    if (item==stripClips_.end()) return {};
    const auto* clip=item->second;
    const auto rec = session_->store().getAsset(clip->assetVersionId);
    QString mediaPath;
    if (rec && rec->originalPath) mediaPath = QString::fromStdString(*rec->originalPath);
    const auto* lane=manduo::findTrack(seq,clip->trackId);
    const bool audioClip=lane && lane->kind==manduo::TrackKind::Audio;
    QString accent = skinToken("accent");
    if (audioClip) {
        const QColor matte(displaySkin_.value("mediaMatte").toString());
        if (!clip->labelColor.empty()) {
            const auto key = QString::fromStdString(clip->labelColor);
            const auto waveMap = displaySkin_.value("clipLabelWave").toMap();
            accent = waveMap.value(key).toString();
            if (accent.isEmpty()) {
                const auto swatch = clipLabelSwatchColor(key);
                accent = swatch.isValid()
                    ? readableColor(swatch, mixColor(matte, swatch, 0.16), 5.0).name()
                    : readableColor(QColor(displaySkin_.value("dot").toString()), matte, 5.).name();
            }
        } else {
            accent = readableColor(QColor(displaySkin_.value("dot").toString()), matte, 5.).name();
        }
    }
    const auto keySrc = (audioClip ? (clip->speed?"wave7|":"wave6|")+QString::number(clip->audio.audioStreamIndex)+"|"+
        QString::fromStdString(clip->audio.channel)+"|" : QStringLiteral("strip4|"))+QString::number(offset)+"|"+QString::number(fullWidth)+"|"
        + (pixelsPerFrame>0 ? QString::number(pixelsPerFrame,'g',16)+"|" : QString{})
        + accent+"|"+QString::number(QFileInfo(mediaPath).lastModified().toMSecsSinceEpoch())+"|"
        + QString::fromStdString(clip->sourceStart.timeBase.toString())+"|"+QString::fromStdString(seq.frameRate.toString())+"|"+QString::fromStdString(rec?rec->sha256.value_or(""):"")+"|"+clipId + "|" + QString::fromStdString(clip->assetVersionId) + "|"
        + QString::number(clip->sourceStart.pts) + "|" + QString::number(clip->sourceEnd.pts) + "|"
        + (clip->speed ? QString::fromStdString(nlohmann::json(*clip->speed).dump()) : QString{}) + "|"
        + QString::number(width) + "x" + QString::number(height) + "|" + mediaPath;
    const auto digest = QCryptographicHash::hash(keySrc.toUtf8(), QCryptographicHash::Sha1).toHex();
    const auto dir = QDir(thumbCacheDir()).filePath("strips");
    QDir().mkpath(dir);
    const auto outPath = dir + "/" + digest + ".png";
    if (QFileInfo::exists(outPath) && QFileInfo(outPath).size() > 32)
        return QUrl::fromLocalFile(outPath).toString();

#ifdef MANDUO_HAS_MEDIA
    if (mediaPath.isEmpty() || !QFileInfo::exists(mediaPath) || (defer && pendingStrips_.contains(outPath))) return {};
    // Snapshot values only. The session can close or change while decoding.
    const auto make=[outPath,mediaPath,accent,width,height,offset,fullWidth,pixelsPerFrame,extension,audioClip,clip=*clip,rate=seq.frameRate,
                     schedule=defer?thumbnails_:nullptr,
                     hash=QString::fromStdString(rec?rec->sha256.value_or(""):"")] {
        try {
            auto save=[&](const QImage& strip) {
                QSaveFile file(outPath);
                return !strip.isNull() && file.open(QIODevice::WriteOnly) && strip.save(&file,"PNG") && file.commit();
            };
            if (audioClip) {
                std::vector<double> boundaries;
                if (clip.speed || pixelsPerFrame>0) {
                    const manduo::SpeedMap map(clip.speed,
                        manduo::ticksToProjectFrameDouble(clip.sourceStart.pts,clip.sourceStart.timeBase,rate),
                        manduo::ticksToProjectFrameDouble(clip.sourceEnd.pts,clip.sourceEnd.timeBase,rate));
                    boundaries.reserve(width+1);
                    for (int x=0;x<=width;++x) {
                        const auto t=pixelsPerFrame>0 ? (double(offset)+x)/pixelsPerFrame
                                                     : double(offset+x)*clip.timeline.duration()/fullWidth;
                        boundaries.push_back(std::max(0.,map.sourceAtTimeline(t)/rate.toDouble()));
                    }
                }
                if (extension) {
                    auto start=clip.sourceStart, end=clip.sourceEnd;
                    start.pts=end.pts=0; // Envelope clamps each column to media, not the old cut.
                    return save(waveform(mediaPath,hash,{width,height},accent,start,end,true,0,width,clip.audio,boundaries));
                }
                return save(waveform(mediaPath,hash,{width,height},accent,clip.sourceStart,clip.sourceEnd,true,
                                     offset,fullWidth,clip.audio,boundaries));
            }
            const auto fsPath=manduo::pathFromUtf8(mediaPath.toStdString());
            const auto src0=manduo::ticksToProjectFrame(clip.sourceStart.pts,clip.sourceStart.timeBase,rate);
            const auto src1=std::max(src0+1,manduo::ticksToProjectFrame(clip.sourceEnd.pts,clip.sourceEnd.timeBase,rate));
            const int tileW = std::max(16, height * 16 / 9);
            QImage img(width,height,QImage::Format_RGB888);
            img.fill(QColor("#2a2e36"));
            QPainter p(&img);
            // The guard must outlive the MLT decoder, including its close.
            ThumbnailSchedule::Decode background(schedule);
            manduo::media::Engine decoder;
            bool decoded=false;
            std::optional<manduo::SpeedMap> sm;
            if (clip.speed && !clip.speed->keys.empty()) {
                const double u0 = manduo::ticksToProjectFrameDouble(clip.sourceStart.pts, clip.sourceStart.timeBase, rate);
                const double u1 = manduo::ticksToProjectFrameDouble(clip.sourceEnd.pts, clip.sourceEnd.timeBase, rate);
                sm.emplace(clip.speed, u0, u1);
            }
            // Lock tile boundaries to source time. In particular, committing
            // a left trim must not renumber all thumbnails from the new edge.
            const double origin=sm ? -sm->timelineAtSource(0) : double(src0);
            const double phase=pixelsPerFrame>0 ? std::fmod(origin*pixelsPerFrame,tileW) : 0;
            const int firstTile=int(std::floor((double(offset)+std::round(phase))/tileW));
            const int lastTile=int(std::floor((double(offset)+width-1+std::round(phase))/tileW));
            for (int i=firstTile; i<=lastTile; ++i) {
                if (!background.continueWork()) return false;
                const double tileX=double(i)*tileW-phase;
                const double t=pixelsPerFrame>0 ? tileX/pixelsPerFrame : tileX*clip.timeline.duration()/fullWidth;
                const int64_t fr = std::max<int64_t>(0,sm ? std::llround(sm->sourceAtTimeline(t))
                    : pixelsPerFrame>0 ? std::llround(src0+t)
                    : src0+static_cast<int64_t>((src1-src0-1)*tileX/fullWidth));
                int w = 0, h = 0;
                std::vector<uint8_t> rgb;
                if (!decoder.getMediaFrameRgb(fsPath, fr, w, h, rgb, tileW, height,rate)) continue;
                decoded=true;
                QImage tile = QImage(rgb.data(), w, h, w * 3, QImage::Format_RGB888).copy();
                p.drawImage(QRect(int(double(i)*tileW-std::round(phase)-offset), 0, tileW, height), tile);
            }
            p.end();
            return decoded && save(img);
        } catch (const std::exception&) { return false; }
    };
    if (!defer) return make()?QUrl::fromLocalFile(outPath).toString():QString{};
    pendingStrips_.insert(outPath);
    auto* watcher=new QFutureWatcher<bool>(this);
    connect(watcher,&QFutureWatcher<bool>::finished,this,[this,watcher,outPath,clipId] {
        pendingStrips_.remove(outPath);
        watcher->deleteLater();
        if (watcher->result() && stripClips_.contains(clipId.toStdString())) emit stripReady(clipId);
    });
    watcher->setFuture(QtConcurrent::run(audioClip ? &waveformPool_ : &stripPool_,make));
#endif
    return {};
}


void Backend::agentSubstep(const QString& id,qint64 seq,int count,int total,int order) {
    if (!agentMonitor_.progress(id,seq,count,total,order) || !agentWatching() || playing_) return;
    const auto changes=agentStep().value("changes").toList();
    const auto after=changes.value(order).toMap().value("after").toMap();
    if (!after.contains("begin")) return;
    const int position=std::clamp(after.value("begin").toInt(),0,std::max(0,programLength_-1));
    if (position==playhead_) return; // Linked audio and video often land on the same frame.
    QScopedValueRollback<bool> guard(presentingAgent_,true);
    activateMonitor("program");
    scrubMonitor(true,position,false);
}

void Backend::locateAgentStep(const QVariantMap& entry) {
    if (!session_ || entry.value("runId").toString()!=agentRunId()) return;
    QScopedValueRollback<bool> guard(presentingAgent_,true);
    const auto phase=entry.value("phase").toString();
    if (phase=="observe") {
        const auto target=entry.value("target").toMap();
        const auto asset=target.value("assetVersionId").toString();
        if (asset.isEmpty() || !session_->store().getAsset(asset.toStdString())) return;
        const auto pts=target.value("sourceStart").toMap();
        const auto tb=pts.value("timeBase").toMap();
        const auto den=tb.value("den").toDouble();
        selectAsset(asset);
        activateMonitor("source");
        if (den>0) {
            const auto frame=pts.value("pts").toDouble()*tb.value("num").toDouble()*sourceFps()/den;
            setSourcePlayhead(qRound(std::clamp(frame,0.,double(std::max(0,sourceLength_-1)))));
        }
    } else if (phase=="committed") {
        const auto changes=entry.value("changes").toList();
        for (const auto& item:changes) {
            const auto change=item.toMap();
            const auto span=change.value("after",change.value("before")).toMap();
            if (!span.contains("begin")) continue;
            activateMonitor("program");
            setPlayhead(std::clamp(span.value("begin").toInt(),0,std::max(0,programLength_-1)));
            break;
        }
    }
}

bool Backend::agentRunActive() const { return agentMonitor_.active(); }
QString Backend::agentRunId() const { return agentMonitor_.runId(); }
QString Backend::agentRunStatus() const { return agentMonitor_.status(); }
QString Backend::agentRunPhase() const { return agentMonitor_.phase(); }
QString Backend::agentRunStep() const { return agentMonitor_.stepSummary(); }
bool Backend::agentFollowLive() const { return agentMonitor_.followLive(); }
qint64 Backend::agentRunRevision() const { return agentMonitor_.revision(); }
void Backend::setAgentFollowLive(bool on) { agentMonitor_.setFollowLive(on); }
bool Backend::stopAgentRun() { return agentMonitor_.stopRun(); }

QString Backend::checkProgramUpdateJson(const QString& latestJson, const QString& currentVersion) {
    try {
        const auto latest = nlohmann::json::parse(latestJson.toStdString());
        const auto out = manduo::application::ProgramUpdate::parseLatest(latest, currentVersion.toStdString());
        return QString::fromStdString(out.dump());
    } catch (const std::exception& ex) {
        return QString::fromStdString(nlohmann::json({{"ok", false}, {"error", {{"code", "exception"}, {"message", ex.what()}}}}).dump());
    }
}

QString Backend::updateStatusJson(const QString& argsJson) {
    try {
        const auto args = nlohmann::json::parse(argsJson.isEmpty() ? "{}" : argsJson.toStdString());
        return QString::fromStdString(manduo::application::ProgramUpdate::queryStatus(args).dump());
    } catch (const std::exception& ex) {
        return QString::fromStdString(nlohmann::json({{"ok", false}, {"error", {{"code", "exception"}, {"message", ex.what()}}}}).dump());
    }
}

QString Backend::planRulePackSwitchJson(const QString& activeJson, const QString& incomingJson, bool compileOk) {
    try {
        nlohmann::json active = nlohmann::json::parse(activeJson.isEmpty() ? "null" : activeJson.toStdString());
        const auto incoming = nlohmann::json::parse(incomingJson.toStdString());
        const auto out = manduo::application::RulePackUpdate::planSwitch(active, incoming, compileOk);
        return QString::fromStdString(out.dump());
    } catch (const std::exception& ex) {
        return QString::fromStdString(nlohmann::json({{"ok", false}, {"error", {{"code", "exception"}, {"message", ex.what()}}}}).dump());
    }
}
