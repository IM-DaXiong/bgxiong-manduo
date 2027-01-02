#pragma once
#include "application/Session.h"
#include "AgentRunMonitor.h"
#include "ThumbnailSchedule.h"
#include "ProxyQueue.h"
#include "project/ProjectStore.h"
#include <QCache>
#include <QMap>
#include <QImage>
#include <QProcess>
#include <QPointer>
#include <QQuickWindow>
#include <QQueue>
#include <QSet>
#include <QSemaphore>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QThreadPool>
#include <QUrl>
#include <QTemporaryFile>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QVariant>
#include <QSettings>
#include <filesystem>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#ifdef MANDUO_HAS_MEDIA
#include "media/Engine.h"
#endif

class QLockFile;
class PreviewCache;

struct CanvasActivity {
    qint64 lastMs = 0;
    int phase = 0;
    int done = -1;
    bool advance(const QJsonObject& event, qint64 now) {
        const auto name = event["phase"].toString();
        const int next = event.contains("projectId") ? 1 : name == "scan" ? 2 : name == "probe" ? 3 : 0;
        const int count = next == 1 ? 0 : event["done"].toInt(-1);
        if (!next || next < phase || count < 0 || (phase == next && count <= done)) return false;
        phase = next;
        done = count;
        lastMs = now;
        return true;
    }
    bool expired(qint64 now) const { return now - lastMs >= 10 * 60 * 1000; }
};

class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool recognizing READ recognizing NOTIFY recognizingChanged)
    Q_PROPERTY(QString recognitionStage READ recognitionStage NOTIFY recognitionStageChanged)
    Q_PROPERTY(int recognitionDone READ recognitionDone NOTIFY recognitionStageChanged)
    Q_PROPERTY(int recognitionTotal READ recognitionTotal NOTIFY recognitionStageChanged)
    Q_PROPERTY(QVariantMap recognitionTask READ recognitionTask NOTIFY recognitionTaskChanged)
    Q_PROPERTY(QString captionStyleScope READ captionStyleScope NOTIFY captionStyleScopeChanged)
    Q_PROPERTY(bool captionWorkspaceForeground READ captionWorkspaceForeground WRITE setCaptionWorkspaceForeground NOTIFY captionWorkspaceForegroundChanged)
    Q_PROPERTY(QString voiceState READ voiceState NOTIFY voiceChanged)
    Q_PROPERTY(bool processingClip READ processingClip NOTIFY processingClipChanged)
    Q_PROPERTY(bool importing READ importing NOTIFY importingChanged)
    Q_PROPERTY(QString projectPath READ projectPath NOTIFY projectChanged)
    Q_PROPERTY(QString projectId READ projectId NOTIFY projectChanged)
    Q_PROPERTY(int labelRevision READ labelRevision NOTIFY projectChanged)
    Q_PROPERTY(QString projectName READ projectName NOTIFY projectChanged)
    Q_PROPERTY(QString canvasName READ canvasName NOTIFY projectChanged)
    Q_PROPERTY(QString formatSummary READ formatSummary NOTIFY projectChanged)
    Q_PROPERTY(int revision READ revision NOTIFY timelineMetadataChanged)
    Q_PROPERTY(QVariantList timelineMarkers READ timelineMarkers NOTIFY timelineMetadataChanged)
    Q_PROPERTY(QVariantList timelineNotes READ timelineNotes NOTIFY timelineNotesChanged)
    Q_PROPERTY(QVariantMap timelineTrackFlags READ timelineTrackFlags NOTIFY timelineTrackFlagsChanged)
    Q_PROPERTY(QVariantMap timelineColors READ timelineColors NOTIFY timelineColorsChanged)
    Q_PROPERTY(QString sequenceJson READ sequenceJson NOTIFY projectChanged)
    Q_PROPERTY(bool exporting READ exporting NOTIFY exportChanged)
    Q_PROPERTY(QVariantList exportJobs READ exportJobs NOTIFY exportChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY timelineMetadataChanged)
    Q_PROPERTY(QString proxyState READ proxyState NOTIFY proxyChanged)
    Q_PROPERTY(int proxyProgress READ proxyProgress NOTIFY proxyChanged)
    Q_PROPERTY(int previewLimit READ previewLimit WRITE setPreviewLimit NOTIFY previewLimitChanged)
    Q_PROPERTY(QString previewCacheState READ previewCacheState NOTIFY previewCacheChanged)
    Q_PROPERTY(QVariantList proxyJobs READ proxyJobs NOTIFY proxyChanged)
    Q_PROPERTY(bool playing READ playing NOTIFY playingChanged)
    Q_PROPERTY(QString outputDevice READ outputDevice NOTIFY outputDeviceChanged)
    Q_PROPERTY(double busPeak READ busPeak NOTIFY levelsChanged)
    Q_PROPERTY(QVariantMap mixLevels READ mixLevels NOTIFY mixLevelsChanged)
    Q_PROPERTY(double busLufs READ busLufs NOTIFY levelsChanged)
    Q_PROPERTY(double leftPeak READ leftPeak NOTIFY levelsChanged)
    Q_PROPERTY(double rightPeak READ rightPeak NOTIFY levelsChanged)
    Q_PROPERTY(int playhead READ playhead NOTIFY playheadChanged)
    Q_PROPERTY(int sourcePlayhead READ sourcePlayhead NOTIFY sourcePlayheadChanged)
    Q_PROPERTY(double sourceFps READ sourceFps NOTIFY selectionChanged)
    Q_PROPERTY(bool hasSourceMarks READ hasSourceMarks NOTIFY marksChanged)
    Q_PROPERTY(int programIn READ programIn NOTIFY marksChanged)
    Q_PROPERTY(int programOut READ programOut NOTIFY marksChanged)
    Q_PROPERTY(int markIn READ markIn NOTIFY marksChanged)
    Q_PROPERTY(int markOut READ markOut NOTIFY marksChanged)
    Q_PROPERTY(int shuttleRate READ shuttleRate NOTIFY playingChanged)
    Q_PROPERTY(QString activeMonitor READ activeMonitor NOTIFY activeMonitorChanged)
    Q_PROPERTY(QStringList selectedClips READ selectedClips NOTIFY selectionChanged)
    Q_PROPERTY(QString selectedClipId READ selectedClipId NOTIFY selectionChanged)
    Q_PROPERTY(QString editTargetKind READ editTargetKind NOTIFY editTargetChanged)
    Q_PROPERTY(QStringList selectedCaptionIds READ selectedCaptionIds NOTIFY captionSelectionChanged)
    Q_PROPERTY(QString activeCaptionId READ activeCaptionId NOTIFY captionSelectionChanged)
    Q_PROPERTY(QString referenceClipId READ referenceClipId NOTIFY referenceClipChanged)
    Q_PROPERTY(QStringList systemFontFamilies READ systemFontFamilies NOTIFY systemFontFamiliesChanged)
    Q_PROPERTY(QString currentSequenceId READ currentSequenceIdQml NOTIFY projectChanged)
    Q_PROPERTY(int programVideoWidth READ programVideoWidth NOTIFY projectChanged)
    Q_PROPERTY(int programVideoHeight READ programVideoHeight NOTIFY projectChanged)
    Q_PROPERTY(QString selectedMediaKind READ selectedMediaKind NOTIFY selectionChanged)
    Q_PROPERTY(QString selectedAssetId READ selectedAssetId NOTIFY selectionChanged)
    Q_PROPERTY(QString selectedClipJson READ selectedClipJson NOTIFY selectionChanged)
    Q_PROPERTY(QString lastSelectionSource READ lastSelectionSource NOTIFY selectionChanged)
    Q_PROPERTY(QString activeContextAssetId READ activeContextAssetId NOTIFY selectionChanged)
    Q_PROPERTY(bool framesReady READ framesReady NOTIFY framesChanged)
    Q_PROPERTY(QImage programFrame READ programFrame NOTIFY framesChanged)
    Q_PROPERTY(QImage sourceFrame READ sourceFrame NOTIFY framesChanged)
    Q_PROPERTY(QString programFrameUrl READ programFrameUrl NOTIFY framesChanged)
    Q_PROPERTY(QString sourceFrameUrl READ sourceFrameUrl NOTIFY framesChanged)
    Q_PROPERTY(QString actionsJson READ actionsJson NOTIFY actionsChanged)
    Q_PROPERTY(QString skinJson READ skinJson NOTIFY skinChanged)
    Q_PROPERTY(QString skinId READ skinId NOTIFY skinChanged)
    Q_PROPERTY(QVariantMap displaySkin READ displaySkin NOTIFY skinChanged)
    Q_PROPERTY(bool canvasLinked READ canvasLinked NOTIFY canvasWorkflowChanged)
    Q_PROPERTY(bool canvasBusy READ canvasBusy NOTIFY canvasWorkflowChanged)
    Q_PROPERTY(bool canSaveCanvas READ canSaveCanvas NOTIFY projectChanged)
    Q_PROPERTY(QVariantList recentProjects READ recentProjects NOTIFY recentProjectsChanged)
    Q_PROPERTY(QVariantMap agentStep READ agentStep NOTIFY agentRunChanged)
    Q_PROPERTY(QVariantList agentRecords READ agentRecords NOTIFY agentRecordsChanged)
    Q_PROPERTY(bool agentWatching READ agentWatching NOTIFY agentRunChanged)
    Q_PROPERTY(bool agentBatch READ agentBatch NOTIFY agentRunChanged)
    Q_PROPERTY(bool agentVisualRun READ agentVisualRun NOTIFY agentRunChanged)
    Q_PROPERTY(int agentBacklog READ agentBacklog NOTIFY agentRunChanged)
    Q_PROPERTY(bool agentRunActive READ agentRunActive NOTIFY agentRunChanged)
    Q_PROPERTY(QString agentRunId READ agentRunId NOTIFY agentRunChanged)
    Q_PROPERTY(QString agentRunStatus READ agentRunStatus NOTIFY agentRunChanged)
    Q_PROPERTY(QString agentRunPhase READ agentRunPhase NOTIFY agentRunChanged)
    Q_PROPERTY(QString agentRunStep READ agentRunStep NOTIFY agentRunChanged)
    Q_PROPERTY(bool agentFollowLive READ agentFollowLive WRITE setAgentFollowLive NOTIFY agentFollowLiveChanged)
    Q_PROPERTY(qint64 agentRunRevision READ agentRunRevision NOTIFY agentRunChanged)
public:
    Q_PROPERTY(bool preparingTrailer READ preparingTrailer NOTIFY preparingTrailerChanged)
    explicit Backend(QObject* parent = nullptr,bool prepareTrailer=false);
    void setWorkspaceWindow(QQuickWindow* window) { workspaceWindow_=window; }
    bool preparingTrailer() const { return preparingTrailer_; }
    void finishTrailerPreparation();
    ~Backend() override;
    QString voiceState() const {return voiceLabel_;}
    Q_INVOKABLE QStringList voiceDevices() const;
    Q_INVOKABLE bool beginVoice(const QString& name,int count,int delay,bool retake);
    Q_INVOKABLE bool endVoice(bool keep);
    bool processingClip() const {return bool(processing_);}
    Q_INVOKABLE int transitionFrames(int duration=0,const QString& type="dissolve",int expected=-1);
    Q_INVOKABLE bool processClip(const QString& action,double parameter=1,bool pitch=true);
    Q_INVOKABLE void cancelProcessing() { if (processing_) processing_->store(true); }
    Q_INVOKABLE void proxyAction(const QString& action);
    Q_INVOKABLE void previewCacheAction(const QString& action);
    int previewLimit() const { return previewLimit_; }
    void setPreviewLimit(int limit);
    QString previewCacheState() const;
    Q_INVOKABLE void enqueueLightProxies(const QStringList& ids);
    Q_INVOKABLE void enqueueProxies(const QStringList& ids);
    Q_INVOKABLE void openProxyQueue() { emit showProxyQueue(); }
    Q_INVOKABLE bool proxyJobAction(const QString& key,const QString& action);
    QVariantList proxyJobs() const {return proxyQueue_.items();}
    QString proxyState() const;
    int proxyProgress() const { return proxyQueue_.progress(proxyKey_); }
    QString projectPath() const;
    Q_INVOKABLE QVariantMap audioChoices(bool source);
    Q_INVOKABLE bool chooseAudioRoute(bool source,const QString& owner,int revision,int ordinal,const QString& channel);
    QString projectId() const;
    QString projectName() const;
    QString canvasName() const { return canvasName_; }
    QString formatSummary() const;
    int revision() const;
    Q_INVOKABLE QSize sequenceSize() const;
    QString sequenceJson() const;
    QString statusText() const { return status_; }
    bool playing() const { return playing_; }
    int playhead() const { return playhead_; }
    int sourcePlayhead() const { return sourcePlayhead_; }
    bool hasSourceMarks() const { return marked_; }
    int programIn() const { return programIn_; }
    int programOut() const { return programOut_; }
    Q_INVOKABLE bool markProgram(bool out);
    Q_INVOKABLE void clearProgramMarks();
    int markIn() const { return markIn_; }
    int markOut() const { return markOut_; }
    int shuttleRate() const { return shuttleRate_; }
    QString activeMonitor() const { return activeMonitor_; }
    QString selectedClipId() const { return selectedClipId_; }
    QString selectedMediaKind() const;
    QString selectedAssetId() const { return selectedAssetId_; }
    QString selectedClipJson() const;
    QString lastSelectionSource() const { return lastSelectionSource_; }
    QString activeContextAssetId() const;
    Q_INVOKABLE QString episodeContextListJson() const;
    Q_INVOKABLE QString episodeContextSectionJson(const QString& contextId, const QString& section, const QString& cursor = {}, int limit = 0) const;
    Q_INVOKABLE QString assetDetailJson(const QString& assetVersionId, bool includeAnalysis = false) const;
    Q_INVOKABLE QString saveAssetEditorNotes(const QString& assetVersionId, int expectedRevision, const QString& editorNotes);
    Q_INVOKABLE bool copyPlainText(const QString& text) const;
    Q_INVOKABLE void startShotAnalysisAsync(const QString& reqJson);
    Q_INVOKABLE QString readShotAnalysisJson(const QString& analysisRef, int revision = 0, const QString& view = QStringLiteral("summary"), const QString& cursor = {}, int limit = 50) const;
    Q_INVOKABLE QString reviseShotAnalysisJson(const QString& reqJson);
    Q_INVOKABLE QString exportShotFramesJson(const QString& reqJson);
    bool framesReady() const { return framesReady_; }
    int monitorImageIndex(bool program) const { return monitorIndex_[program]; }
    QImage programFrame() const { return programFrame_; }
    QImage sourceFrame() const { return sourceFrame_; }
    QString programFrameUrl() const { return programUrl_; }
    QString sourceFrameUrl() const { return sourceUrl_; }

    Q_INVOKABLE bool createProject(const QString& path, const QString& id, const QString& name,
                                   int width=1920,int height=1080,int num=25,int den=1);
    Q_INVOKABLE bool createWithFormat(int width,int height,int num,int den);
    Q_INVOKABLE void createFromVideo();
    Q_INVOKABLE bool openProject(const QString& path);
    Q_INVOKABLE bool createProjectPrompt(const QString& fallbackPath = {});
    Q_INVOKABLE bool openProjectPrompt(const QString& fallbackPath = {});
    Q_INVOKABLE QString droppedProjectDirectory(const QUrl& url) const;
    Q_INVOKABLE bool openRecentProject(const QString& path);
    Q_INVOKABLE void removeRecentProject(const QString& path);
    Q_INVOKABLE void refreshRecentProjects();
    Q_INVOKABLE void rememberRecentIfEligible(const QString& path);
    QVariantList recentProjects() const { return recentProjects_; }
    void setImportTailGateForTest(std::shared_ptr<QSemaphore> gate) { tailGate_=std::move(gate); }
    void setSettingsFileForTest(const QString& path);
    int verifyMixdownV14ForTest(const QString& audioPath);
    void setRememberRecentEnabled(bool enabled) { rememberRecentEnabled_ = enabled; }
    Q_INVOKABLE QString search(const QString& text) const;
    Q_INVOKABLE QVariantList sequences() const;
    Q_INVOKABLE bool sequenceAction(const QString& action,const QVariantMap& params);
    Q_PROPERTY(bool insideSequence READ insideSequence NOTIFY projectChanged)
    bool insideSequence() const { return !sequenceParents_.isEmpty(); }
    Q_INVOKABLE bool undo();
    Q_INVOKABLE bool redo();
    Q_INVOKABLE bool splitAtPlayhead();
    Q_INVOKABLE QStringList recoveryPoints() const;
    Q_INVOKABLE void saveRecoveryPoint(bool automatic=false);
    Q_INVOKABLE void recoverCopy(const QString& id, QString destination={});
    Q_INVOKABLE void inspectBackups(QString original={});
    Q_INVOKABLE void recoverFrom(const QString& original,const QString& id,QString destination={});
    Q_INVOKABLE void inspectPackage(bool used);
    Q_INVOKABLE void publishPackage(const QString& original,const QString& id,qint64 rev,QString destination={});
    Q_PROPERTY(bool copyingProject READ copyingProject NOTIFY canvasWorkflowChanged)
    bool copyingProject() const {return bool(copyCancel_);}
    Q_INVOKABLE void cancelProjectCopy() {if (copyCancel_) copyCancel_->store(true);}
    Q_PROPERTY(bool relinking READ relinking NOTIFY canvasWorkflowChanged)
    bool relinking() const { return bool(relinkCancel_); }
    Q_INVOKABLE void cancelRelink() { if (relinkCancel_) relinkCancel_->store(true); }
    Q_INVOKABLE void relinkPrompt();
    Q_INVOKABLE QVariantMap previewRate(int num,int den) const;
    Q_INVOKABLE bool copyRate(int num,int den,int revision);
    Q_INVOKABLE void saveCopyPrompt(bool portable = false);
    void saveCopyAsync(const QString& directory, bool leaving);
    Q_INVOKABLE bool saveAs(const QString& path);
    Q_INVOKABLE void togglePlay();
    Q_INVOKABLE void pause();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void step(int frames);
    Q_INVOKABLE void setPlayhead(int frame);
    QVariantList timelineMarkers() const;
    QVariantList timelineNotes() const;
    QVariantMap timelineColors() const;
    Q_INVOKABLE bool quickMarker();
    Q_INVOKABLE bool setSelectionColor(const QString& labelColor);
    Q_INVOKABLE bool setMarker(int frame,const QString& name,const QString& binding="timeline",const QString& clipId={});
    Q_INVOKABLE QVariantMap addTimelineNote(int begin, int end, const QString& text, int expectedRevision = -1);
    Q_INVOKABLE QVariantMap setTimelineNoteRange(const QString& id, int begin, int end, int expectedRevision = -1);
    Q_INVOKABLE QVariantMap setTimelineNoteText(const QString& id, const QString& text, int expectedRevision = -1);
    Q_INVOKABLE QVariantMap updateTimelineNote(const QString& id, int begin, int end, const QString& text, int expectedRevision = -1);
    Q_INVOKABLE QVariantMap deleteTimelineNote(const QString& id, int expectedRevision = -1);
    Q_INVOKABLE void setSourcePlayhead(int frame);
    Q_INVOKABLE void scrubMonitor(bool program, int frame, bool dragging = false);
    Q_INVOKABLE void activateMonitor(const QString& which);
    Q_INVOKABLE void pressJ();
    Q_INVOKABLE void pressK();
    Q_INVOKABLE void pressL();
    QStringList selectedClips() const { return selectedClips_; }
    QString editTargetKind() const { return editTargetKind_; }
    QStringList selectedCaptionIds() const { return selectedCaptionIds_; }
    QString activeCaptionId() const { return activeCaptionId_; }
    QString referenceClipId() const { return referenceClipId_; }
    QStringList systemFontFamilies() const { return systemFontFamilies_; }
    QString currentSequenceIdQml() const;
    int programVideoWidth() const;
    int programVideoHeight() const;
    Q_INVOKABLE void focusSelectedClip(const QString& id) {
        if (selectedClips_.contains(id)) {
            selectedClipId_=id;
            referenceClipId_=id;
            editTargetKind_=QStringLiteral("clip");
            selectedCaptionIds_.clear();
            activeCaptionId_.clear();
            emit selectionChanged();
            emit captionSelectionChanged();
            emit referenceClipChanged();
            emit editTargetChanged();
        }
    }
    Q_INVOKABLE void chooseClip(const QString& id,bool toggle,bool extend);
    Q_INVOKABLE void selectRange(const QStringList& tracks,int begin,int end,bool additive,bool unlockedOnly=false);
    Q_INVOKABLE bool selectCaptions(const QStringList& ids, const QString& activeId = {},
                                    int expectedRevision = -1, const QString& expectedSequence = {});
    Q_INVOKABLE void setEditTargetNote(bool active);
    Q_INVOKABLE void clearEditTarget();
    Q_INVOKABLE bool deleteCaptions(const QStringList& ids, int expectedRevision, const QString& expectedSequence = {});
    Q_INVOKABLE QString allocateCaptionId(const QString& prefix = QStringLiteral("cue"));
    Q_INVOKABLE void ensureSystemFontsLoaded(bool forceRefresh = false);
    Q_INVOKABLE QVariantList captionBoxesAt(int frame) const;
    Q_INVOKABLE QVariantList previewCaptionDelta(const QStringList& targetIds, const QVariantMap& patch, int gestureGen);
    Q_INVOKABLE void prepareCaptionPreviewBase();
    Q_INVOKABLE void setCaptionPreview(const QString& json, int gestureGen);
    Q_INVOKABLE void clearCaptionPreview();
    QString captionStyleScope() const { return captionStyleScope_; }
    Q_INVOKABLE void setCaptionStyleScope(const QString& scope);
    bool captionWorkspaceForeground() const { return captionWorkspaceForeground_; }
    Q_INVOKABLE void setCaptionWorkspaceForeground(bool fg);
    Q_INVOKABLE QStringList resolveStyleTargetIds(const QString& scopeMode, const QString& activeCueId,
                                                    const QStringList& selectedIds) const;
    Q_INVOKABLE bool moveCaptionPosition(const QString& cueId, int x, int y,
                                         int expectedRevision, const QString& expectedSequence = {},
                                         const QString& scopeMode = QStringLiteral("single"),
                                         const QStringList& selectedIds = {});
    Q_INVOKABLE QVariantMap planCaptionMixdown(const QVariantMap& request) const;
    Q_INVOKABLE QVariantMap relayoutLastRecognition(int minChars, int maxChars);
    Q_INVOKABLE bool canRelayoutLastRecognition() const;
    Q_INVOKABLE QVariantList mergeShortCaptionCues(const QString& json, int minChars, int maxChars) const;
    Q_INVOKABLE QVariantMap splitCaptionAtText(const QString& cueId, int cursorPos, int playheadFrame,
                                               int expectedRevision, const QString& expectedSequence = {});
    Q_INVOKABLE QString applySingleStyleField(const QString& scopeMode, const QString& activeCueId,
                                              const QStringList& selectedIds, const QString& field,
                                              const QVariant& value, int expectedRevision,
                                              const QString& expectedSequence = {});
    Q_INVOKABLE void selectClip(const QString& clipId);
    Q_INVOKABLE void selectAsset(const QString& assetVersionId);
    Q_INVOKABLE bool setMarkIn();
    Q_INVOKABLE bool setMarkOut();
    Q_INVOKABLE bool deleteSelected();
    Q_INVOKABLE bool rippleDeleteSelected();
    Q_INVOKABLE int silenceSelectionCount() const;
    Q_INVOKABLE void analyzeSilence(int track,int thresholdDb,int headFrames,int tailFrames,int minFrames);
    Q_INVOKABLE void cancelSilence();
    Q_INVOKABLE bool applySilence();
    Q_INVOKABLE bool trimInToPlayhead();
    Q_INVOKABLE bool trimOutToPlayhead();
    Q_INVOKABLE bool beginTimelineGesture();
    Q_INVOKABLE void endTimelineGesture() { timelineLease_.reset(); }
    Q_INVOKABLE QVariantMap finishTimelineGesture(const QVariantMap& draft, int expected, bool preview);
    Q_INVOKABLE QVariantMap trimBounds(const QString& clipId) const;
    Q_INVOKABLE bool trimSelected(int newBegin, int newEnd, const QString& clipId = {},
                                  int expectedRevision = -1, const QString& ownerPath = {});
    Q_INVOKABLE bool slipSelected(int deltaFrames);
    Q_INVOKABLE bool slideSelected(int deltaFrames);
    bool precisionEdit(const QString& mode,int delta,bool preview=false,const QString& edge={},const QString& id={});
    Q_INVOKABLE QVariantMap rollLimits();
    Q_INVOKABLE bool rollAt(const QString& clip,int revision,int delta,bool preview);
    Q_PROPERTY(QString trimState READ trimState NOTIFY trimChanged)
    QString trimState() const {return trimStatus_;}
    QImage trimImage(bool right) const {return trimImages_[right];}

    Q_INVOKABLE bool moveSelected(int toBegin, const QString& toTrackId);
    Q_INVOKABLE QVariantMap previewRangeEdit(const QString& action);
    Q_INVOKABLE bool applyRangeEdit();
    Q_INVOKABLE void cancelRangeEdit() {rangeOps_.clear();}
    Q_INVOKABLE bool insertFromMarks();
    Q_INVOKABLE bool appendFromMarks();
    Q_INVOKABLE QString pairedDropTrack(const QString& videoTrack, int begin, int length) const;
    Q_INVOKABLE bool insertAssetAt(const QString& assetId, int atFrame, int duration, const QString& trackId = {},
                                   const QString& paired = {});
    Q_INVOKABLE bool overwriteFromMarks();
    bool importing() const { return bool(importCancel_); }
    Q_INVOKABLE void cancelImport();
    Q_INVOKABLE bool queueImport(const QVariant& urls, int atFrame=-1, const QString& trackId={});
    Q_INVOKABLE QString pickAudioVideo();
    Q_INVOKABLE QString pickAudioDestination();
    Q_INVOKABLE bool importPrompt();
    Q_INVOKABLE bool importDirectoryPrompt();
    Q_INVOKABLE bool importDirectory(const QString& directory, bool byAgent=false);
    QJsonObject importSummary() const;
    void prepareImportThumbs(const QStringList& ids);
    Q_INVOKABLE QVariantList projectLibrary() const;
    Q_INVOKABLE bool openLibraryProject(const QString& key);
    Q_INVOKABLE bool cleanLibraryProject(const QString& key, bool removeProject);
    Q_INVOKABLE bool pasteImage(bool timeline, const QString& trackId);
    Q_INVOKABLE bool importFiles(const QStringList& paths);
    Q_INVOKABLE bool importUrls(const QVariant& urls);
    Q_INVOKABLE QString binJson(const QString& scope = QStringLiteral("all"), const QString& text = {},
                                  int limit=-1, int offset=0, const QString& filters=QStringLiteral("{}")) const;
    Q_INVOKABLE bool editBin(const QStringList& ids, const QString& action, const QString& value={});
    Q_INVOKABLE QStringList binDirectories() const;
    Q_INVOKABLE QStringList binSelection() const;
    Q_INVOKABLE void saveBinSelection(const QStringList& ids);
    Q_INVOKABLE QString assetThumbUrl(const QString& assetVersionId);
    Q_INVOKABLE QString assetThumbPath(const QString& assetVersionId) const;
    Q_INVOKABLE QString existingThumbUrl(const QString& id) const;
    Q_INVOKABLE QString ensureBinThumbs();
    Q_INVOKABLE void requestBinInfo(const QString& id, bool visible);
    Q_INVOKABLE void requestThumb(const QString& id, bool visible);
    Q_INVOKABLE void minimizeMainWindow();
    Q_INVOKABLE QVariantMap beginSourceDrag();
    Q_INVOKABLE bool dropSource(const QString& token,int frame,const QString& track,const QString& paired);
    Q_INVOKABLE bool dropOnTimeline(const QString& assetId, int atFrame, const QString& trackId = {});
    Q_INVOKABLE bool importAndDropUrls(const QVariant& urls, int atFrame, const QString& trackId = {});
    Q_INVOKABLE bool arrangeByShot();
    Q_INVOKABLE bool renameAsset(const QString& assetVersionId, const QString& alias);
    int labelRevision() const { return labelRevision_; }
    Q_INVOKABLE QString assetDisplayName(const QString& id) const;
    Q_INVOKABLE QString assetAlias(const QString& assetVersionId) const;
    QString outputDevice() const { return outputDevice_; }
    Q_INVOKABLE QStringList outputDevices() const;
    Q_INVOKABLE void selectOutputDevice(const QString& name);
    double busPeak() const {return busPeak_;}
    double busLufs() const {return busLufs_;}
    double leftPeak() const { return peaks_[0]; }
    double rightPeak() const { return peaks_[1]; }
    qint64 deviceSamples() const;
    qint64 lastPulse() const;
    qint64 playedSamples() const { return playedSamples_; }
    double sourceFps() const { return sourceRate_.toDouble(); }
    Q_INVOKABLE int sourceDurationFrames() const;
    Q_INVOKABLE bool replaceSelected(const QString& component={});
    Q_INVOKABLE bool pasteToTrack(const QString& id,bool push);
    Q_INVOKABLE int soundOffset(const QString& edge) const;
    Q_INVOKABLE bool setSoundOffset(const QString& edge,int frames,int expected,bool preview);
    Q_INVOKABLE bool addVideoTrack();
    Q_INVOKABLE bool addAudioTrack();
    Q_INVOKABLE bool unlinkSelected();
    Q_INVOKABLE bool importCanvasPrompt();
    Q_INVOKABLE bool importCanvasFile(const QString& path);
    Q_INVOKABLE QVariantList canvasProjects() const;
    Q_INVOKABLE bool switchCanvasProject(const QString& id);
    Q_INVOKABLE bool openCanvasFile(const QString& path);
    Q_INVOKABLE QString chooseCanvasFile();
    bool openHostCanvas(const QString& path);
    void startCanvasBridge(const QString& directory);
    bool canvasLinked() const { return !canvasBridge_.isEmpty(); }
    bool canvasBusy() const { return !canvasRequest_.isEmpty() || !firstSync_.isEmpty() || canvasJob_; }
    bool canSaveCanvas() const;
    Q_INVOKABLE void syncCanvas();
    Q_INVOKABLE void answerSync(bool accept);
    Q_PROPERTY(QString syncProgress READ syncProgress NOTIFY syncProgressChanged)
    QString syncProgress() const { return syncProgress_; }
    Q_INVOKABLE QString syncDiagJson() const;
    void resetSyncDiagCounters();
    Q_INVOKABLE void saveCanvas();
    Q_INVOKABLE bool requestCanvasClose();
    Q_INVOKABLE void resolveCanvasChange(const QString& action);
    Q_INVOKABLE bool copyAgentHandoff(const QString& profile = {},
                                    const QStringList& allowedDirs = {},
                                    const QString& purpose = QStringLiteral("connect"));
    Q_INVOKABLE QVariantMap agentConnectStatus(const QString& profile = QStringLiteral("lite"),
                                               const QStringList& allowedDirs = {}) const;
    Q_INVOKABLE void startAgentHttp(const QString& profile, const QStringList& allowedDirs);
    Q_INVOKABLE void stopAgentHttp();
    Q_INVOKABLE QString pickAgentAllowedDir(const QString& initialDir = {});
    Q_INVOKABLE QString captionData() const;
    Q_INVOKABLE bool saveCaptions(const QString& json,int expectedRevision,const QString& expectedSequence={});
    bool recognizing() const { return recognitionTask_.active; }
    QString recognitionStage() const { return recognitionTask_.stage; }
    int recognitionDone() const { return recognitionTask_.progressDone; }
    int recognitionTotal() const { return recognitionTask_.progressTotal; }
    QVariantMap recognitionTask() const;
    Q_INVOKABLE bool stopRecognitionTask(const QString& taskId = {}, int attempt = -1);
    Q_INVOKABLE void dismissRecognitionResult();
    Q_INVOKABLE bool locateRecognitionResult();
    Q_INVOKABLE bool canUndoLastRecognition() const;
    Q_INVOKABLE void setPendingCaptionEditFlag(bool pending) { hasPendingCaptionEdit_ = pending; }
    Q_INVOKABLE int loadSubtitleCatalog(const QString& sourceId);
    Q_INVOKABLE int loadCustomSubtitleSources();
    Q_INVOKABLE QVariantMap rememberedSubtitleChoice() const;
    Q_INVOKABLE void rememberSubtitleChoice(const QString& sourceId, const QString& modelId);
    Q_INVOKABLE bool recognizeCaptions(const QString& language,const QString& scope,
                                       const QString& sourceId = QStringLiteral("bigbear"),
                                       const QString& modelId = {},
                                       const QString& configRevision = {},
                                       bool cloudConsent = false,
                                       const QStringList& trackIds = {},
                                       int minChars = 6,
                                       int maxChars = 16,
                                       bool allowChunking = false,
                                       qint64 maxInputBytes = 0,
                                       qint64 maxDurationMs = 0);
    Q_INVOKABLE bool canRetryCaptions() const { return recognitionHasRetryableFailures_ && !recognitionRetry_.isEmpty(); }
    Q_INVOKABLE void clearCaptionRetry();
    Q_INVOKABLE bool captionFontAvailable(const QString& family) const;
    Q_INVOKABLE void cancelRecognition() { stopRecognitionTask(); }
    Q_INVOKABLE void cancelRecognitionForLeave();
    Q_INVOKABLE QString importCaptions(const QString& path = {});
    Q_INVOKABLE bool exportCaptions(const QString& json,const QString& format,const QString& path = {});
    Q_INVOKABLE bool exportProjectPrompt();
    Q_INVOKABLE QString renderWarnings() const;
    Q_INVOKABLE bool exportMediaPrompt(const QString& format=QStringLiteral("mp4"),bool range=false,const QVariantMap& settings={});
    Q_INVOKABLE QVariantMap deliveryPresets() const;
    Q_INVOKABLE void probeDeliveryCodecs();
    Q_INVOKABLE bool setDeliveryPreset(const QString& name,const QVariantMap& value);
    bool exportMediaFile(const QString& path,bool range=false,const QVariantMap& settings={});
    QVariantList exportJobs() const;
    Q_INVOKABLE void manageExport(int id,const QString& action);
    bool exporting() const { return exportInProgress_; }
    Q_INVOKABLE bool exportProjectFile(const QString& path);
    Q_INVOKABLE bool previewClipTransform(double scale, double rotationDeg, double x, double y);
    Q_INVOKABLE bool previewClipGain(double gainDb);
    Q_INVOKABLE QString clipPreviewUrl(const QString& clipId, int width, int height, bool defer=false, int offset=0, int fullWidth=0, double pixelsPerFrame=0);
    Q_INVOKABLE bool setVisual(const QString& json,bool preview=false,bool monitorGesture=false);
    Q_INVOKABLE int prepareTransformPreview(bool active,int viewportPixels=0);
    QImage transformLayer(const QString& name) const;
    Q_INVOKABLE QString visualDraft() const;
    Q_INVOKABLE QString importColorCube(const QString& path);
    Q_INVOKABLE QString sampleProgramColor(double x,double y) const;
    Q_INVOKABLE bool saveLayer(const QString& clipId,const QString& json,int revision,bool preview,int selected=-1);
    Q_INVOKABLE void discardVisualPreview() { rebuildEngine(); }
    Q_INVOKABLE int visualFrame() const;
    Q_INVOKABLE QString speedCurveDraft(const QString& clipId = {}) const;
    Q_INVOKABLE bool setSpeedCurve(const QString& clipId, const QString& curveJson, bool preview = false);
    Q_INVOKABLE bool applySlowMoTemplate(const QString& clipId, const QString& templateKind, const QString& durationMode = {});
    Q_INVOKABLE bool restoreSpeedPreset(const QString& clipId, int segmentIndex);
    Q_INVOKABLE bool addSpeedKeyAtPlayhead(const QString& clipId = {});
    Q_INVOKABLE double sourceFpsForClip(const QString& clipId) const;
    Q_INVOKABLE double speedTimelineToSource(const QString& clipId, double relTimelineFrame) const;
    Q_INVOKABLE void openCurveWindow(const QString& tab = QStringLiteral("speed"));
    Q_INVOKABLE bool setClipTransform(double scale, double rotationDeg, double x, double y);
    Q_INVOKABLE bool setClipGain(double gainDb);
    Q_INVOKABLE bool setTimelineGain(const QString& clipId, double gainDb, int expectedRevision);
    Q_INVOKABLE void previewTimelineGain(const QString& clipId, double gainDb);
    Q_INVOKABLE QVariantMap timelineGainSelection(int revision, double begin, double end,
                                                 int firstRow, int lastRow) const;
    Q_INVOKABLE void cancelGainMarquee();
    Q_INVOKABLE QVariantMap timelineGainKeys(const QString& clipId, int expectedRevision, const QString& action,
                                            qint64 sourceFrame, double relativeFrame, double db,
                                            const QString& targetClipId = QString(),
                                            const QVariantList& selectedGroups = QVariantList());
    Q_INVOKABLE QVariantList duckMusic(const QString& clip,const QString& speech,int reduction,int ramp,int revision,bool apply);
    Q_INVOKABLE void previewDuck(const QString& clip,const QString& speech,int reduction,int ramp,int rev);
    Q_INVOKABLE void cancelDuck();
    Q_INVOKABLE bool applyDuck(const QString& clip,int rev,bool bypass);
    Q_INVOKABLE bool mixerEdit(const QString& track,const QString& field,double value,int rev,bool commit);
    Q_INVOKABLE void cancelMixerEdit();
    QVariantMap mixLevels() const {return mixLevels_;}
    Q_INVOKABLE bool setMix(bool track,const QString& id,double db,double pan,bool mute,int fadeIn,int fadeOut);
    QVariantMap timelineTrackFlags() const;
    Q_INVOKABLE bool setTrackFlags(const QStringList& trackIds, const QString& field, bool value, int expectedRevision);
    Q_INVOKABLE bool editTrack(const QString& id,const QString& op,const QString& value);
    Q_INVOKABLE bool setTrackLocked(const QString& trackId, bool locked);
    Q_INVOKABLE bool setTrackMuted(const QString& trackId, bool muted);
    Q_INVOKABLE bool seedTestTimeline();
    bool seedDragFixture(int total);
    Q_INVOKABLE QVariant layoutValue(const QString& key, const QVariant& fallback) const;
    Q_INVOKABLE void setLayoutValue(const QString& key, const QVariant& value);
    Q_SIGNAL void actionsChanged();
    Q_INVOKABLE QString actionsJson() const;
    Q_INVOKABLE QString changeShortcut(const QString& id,int slot,const QString& text);
    Q_INVOKABLE bool uiAnimationsEnabled() const;
    Q_INVOKABLE QString actionLabel(const QString& actionId) const;
    Q_INVOKABLE bool invokeAction(const QString& actionId);
    Q_INVOKABLE QString skinJson() const;
    Q_INVOKABLE QString skinId() const;
    QVariantMap displaySkin() const { return displaySkin_; }
    Q_INVOKABLE QString skinToken(const QString& name) const;
    Q_INVOKABLE bool applySkinFile(const QString& path);
    Q_INVOKABLE bool reloadSkin();
    Q_INVOKABLE QString lastAuditionJson() const;
    Q_INVOKABLE void monitorOptions(bool program, int loop, int volume, bool muted);
    Q_INVOKABLE void clearMarks();
    Q_INVOKABLE bool auditionSpeakers(int milliseconds = 180);
    QVariantMap agentStep() const { return agentMonitor_.step(); }
    QVariantList agentRecords() const { return agentMonitor_.records(); }
    int agentBacklog() const { return agentMonitor_.backlog(); }
    bool agentWatching() const { return agentMonitor_.watching(); }
    bool agentBatch() const { return agentMonitor_.automaticBatch(); }
    bool agentVisualRun() const { return agentMonitor_.visual(); }
    Q_INVOKABLE void pauseAgentFollow(bool paused) { agentMonitor_.pauseFollow(paused); }
    Q_INVOKABLE void agentPoolCompleted(int count) { agentMonitor_.setPoolCompleted(count); }
    Q_INVOKABLE void agentPoolBusy(bool busy) { agentMonitor_.poolBusy(busy); }
    Q_INVOKABLE void skipAgentSteps() { agentMonitor_.skip(); }
    Q_INVOKABLE void agentSubstep(const QString& id,qint64 seq,int count,int total,int order);
    Q_INVOKABLE void agentLanded(const QString& id,qint64 seq,int) { agentMonitor_.landed(id,seq); }
    Q_INVOKABLE void locateAgentStep(const QVariantMap& entry);
    bool agentRunActive() const;
    QString agentRunId() const;
    QString agentRunStatus() const;
    QString agentRunPhase() const;
    QString agentRunStep() const;
    bool agentFollowLive() const;
    qint64 agentRunRevision() const;
    Q_INVOKABLE void setAgentFollowLive(bool on);
    Q_INVOKABLE bool stopAgentRun();
    Q_INVOKABLE QString checkProgramUpdateJson(const QString& latestJson, const QString& currentVersion = QStringLiteral("0.0.0"));
    Q_INVOKABLE QString updateStatusJson(const QString& argsJson);
    Q_INVOKABLE QString planRulePackSwitchJson(const QString& activeJson, const QString& incomingJson, bool compileOk);
    bool grabEvidence(int frame, const QString& programPpm, const QString& sourcePpm);

    Q_INVOKABLE bool startMulticam(const QString& request) { return runWorkspaceTool("multicam",request); }
    Q_INVOKABLE void cancelMulticam() { cancelWorkspaceTool("multicam"); }
    Q_INVOKABLE bool runWorkspaceTool(const QString& tool,const QString& request);
    Q_INVOKABLE void pythonAnswer(bool allowed) { emit pythonAnswered(allowed); }
    Q_INVOKABLE void cancelWorkspaceTool(const QString& tool);
    Q_INVOKABLE QString exchangeDirectory();
    Q_INVOKABLE void requestMotion(int token,const QString& request);
signals:
    void pythonRequested(QVariantMap request);
    void pythonAnswered(bool allowed);
    void pythonDismiss();
    void agentHttpChanged();
    void multicamFinished(const QString& resultJson);
    void workspaceToolFinished(const QString& tool,const QString& resultJson);
    void motionFinished(int token,const QString& response);
    void stripReady(const QString& id);
    void binInfoReady(const QString& id, const QString& info);
    void thumbReady(const QString& id,const QString& url);
    void transformPreviewInvalidated();
    void transformPreviewReady(int token,bool hasAbove);
    void projectChanged();
    void timelineMetadataChanged();
    void timelineNotesChanged();
    void timelineColorsChanged();
    void timelineTrackFlagsChanged();
    void playingChanged();
    void playbackStarted();
    void recoveryChanged();
    void recoveryInspected(QString original,QString points);
    void packageInspected(QString original,QString report);
    void outputDeviceChanged();
    void levelsChanged();
    void mixLevelsChanged();
    void duckPreviewReady(QVariantList points,QString message);
    void playheadChanged();
    void sourcePlayheadChanged();
    void marksChanged();
    void exportChanged();
    void deliveryCodecsReady(QStringList codecs);
    void proxyChanged();
    void previewLimitChanged();
    void previewCacheChanged();
    void showProxyQueue();
    void activeMonitorChanged();
    void fitProgramViewRequested();
    void toggleFullscreenRequested();
    void timelineCommand(const QString& command);
    void selectionChanged();
    void editTargetChanged();
    void captionSelectionChanged();
    void captionStyleScopeChanged();
    void captionWorkspaceForegroundChanged();
    void referenceClipChanged();
    void systemFontFamiliesChanged();
    void captionsChanged();
    void silenceAnalyzed(int cuts,int frames,QString message);
    void framesChanged();
    void skinChanged();
    void trimChanged();
    void recognizingChanged();
    void recognitionStageChanged();
    void recognitionTaskChanged();
    void subtitleCatalogLoaded(int requestId, QVariantMap catalog);
    void subtitleSourcesLoaded(int requestId, QVariantList sources, QString error);
    void captionRecognitionFinished(bool committed, QString notice, int addedCount, QStringList addedIds);
    void voiceChanged();
    void processingClipChanged();
    void importingChanged();
    void preparingTrailerChanged();
    void agentPreparing(bool active);
    void agentReadActivity(QString source, QString label, QString target, bool started, QString outcome);
    void agentTimelineActivity(bool active);
    void agentTimelineCommitted(QVariantList changes);
    void importFlowStarted(QString stage, bool byAgent=false);
    void importRegistered(QVariantMap item);
    void importSkipped(int index,QString reason);
    void importRowsFinished(bool cancelled);
    void importThumbProgress(int done, int total);
    void importThumbsPrepared(QVariantList items);
    void directoryImportFinished(bool success, QString error);
    void libraryCleaned(QString message);
    void imagePasted(QString id, int binIndex);
    void importRequested();
    void canvasWorkflowChanged();
    void syncProgressChanged();
    void confirmFirstSync(QString name);
    void confirmCanvasChange(const QString& name, const QString& purpose);
    void closeSaveStarted();
    void canvasCloseApproved();
    void recentProjectsChanged();
    void agentRunChanged();
    void agentPresentationChanged();
    void agentRecordsChanged();
    void agentAnalysisProgress(QString stage,int done,int total,bool byAgent=false);
    void shotAnalysisFinished(QString result);
    void agentFollowLiveChanged();
    void speedDraftChanged(const QString& clipId, const QString& draftJson);
    void curveWindowRequested(const QString& tab);
    void adjustmentSelected(const QString& trackId);

private:
    friend class AgentWorkspace;
    QPointer<QQuickWindow> workspaceWindow_;
    int previewLimit_=0;
    bool preparingTrailer_=false;
    bool shotAnalysisBusy_{};
    std::shared_ptr<std::atomic_bool> importCancel_;
    bool queuePaths(const QStringList& paths, int atFrame=-1, const QString& trackId={}, bool fromDirectory=false);
    int discovered_=0, registered_=0;
    QVariantList importIssues_;
    bool registering_=false;
    std::shared_ptr<QSemaphore> tailGate_;
    void registerImportItem(const QVariantMap& item);
    void finishImportRows();
    void finishImportThumb(const QString& id, const QString& url);
    void endThumbBatch();
    QHash<QString,int> preparingThumbs_;
    QVariantList preparedItems_;
    bool createMediaProject(const QString& source);
    bool pendingDirectory_ = false;
    bool libraryCleaning_ = false;
    std::shared_ptr<QLockFile> libraryLease_;
    void activateProject(std::shared_ptr<manduo::application::Session> next, std::shared_ptr<QLockFile> lease = {});
    void refresh(const QString& status);
    QTimer visibilityTimer_;
    void rebuildEngine(bool deferProgram = false, bool proxyOnly = false, bool visibilityOnly = false);
    void pullFrames(bool playback = false, bool fullResolution = false);
    void pullSourceFrame();
    QImage blankProgramFrame();
    int monitorIndex_[2]{-1,-1};
    void publishMonitorFrame(bool program, QImage frame, int index=-1);
    QString thumbCacheDir() const;
    QString cachedThumbUrl(const manduo::project::AssetVersionRecord& rec) const;
    QHash<QString,int> thumbUsers_;
    QStringList thumbQueue_;
    QCache<QString,QString> binInfoCache_{512};
    QStringList binInfoQueue_;
    bool binInfoRunning_{};
    void nextBinInfo();
    std::shared_ptr<ThumbnailSchedule> thumbnails_=std::make_shared<ThumbnailSchedule>();
    QThreadPool stripPool_;
    QThreadPool waveformPool_;
    QSet<QString> pendingStrips_;
    const manduo::Sequence& viewSequence() const;
    int labelRevision_{};
    mutable QHash<QString,QString> displayNames_;
    void invalidateNames() { displayNames_.clear(); ++labelRevision_; }
    mutable QString viewJson_;
    mutable int64_t stripRevision_{-1};
    mutable manduo::Sequence stripSequence_;
    mutable std::unordered_map<std::string,const manduo::Clip*> stripClips_;
    QString audioDemand_;
    bool thumbRunning_{};
    void nextThumb();
    bool writeAssetThumb(const manduo::project::AssetVersionRecord& rec);
    void applyShuttleTimer();
    void startPlaybackClock();
    void startAudition();
    bool placeDrop(const manduo::Sequence& seq, const QString& track, const QString& paired,
                   const std::string& asset, manduo::HalfOpenRange range, manduo::SourceTime start,
                   manduo::SourceTime end, bool audio, bool linked);
    bool commitOps(std::vector<manduo::Command> ops, const QString& label,
                   const manduo::Sequence* finishingTimelineGesture = nullptr, bool liveGain = false,
                   const QString& expectedSequence = {}, int expectedRevision = -1);
    const manduo::Clip* resolveTargetClip(const manduo::Sequence& seq, manduo::Track** trackOut = nullptr,
                                           bool atPlayhead = false) const;
    manduo::SourceTime sourceAtFrame(const manduo::SourceTime& start, int64_t frames, const manduo::Rational& rate) const;
    manduo::SourceTime sourceFromFrames(int64_t frames, const manduo::Rational& rate) const;
    bool placeFromMarks(bool overwrite,bool push=false,bool preview=false,bool append=false);
    bool extractTimeline(bool gap,bool preview=false);
    manduo::project::DbPtr timelineLease_;
    enum class MarqueeEdit { Move, Copy, Levels };
    QVariantMap editGainMarquee(const manduo::Sequence& seq, const QVariantList& selection,
                                const manduo::Id& grabbed, int64_t inner, double at, double change,
                                const manduo::Id& target, MarqueeEdit edit, bool preview);
    struct GestureCheck { int expected; bool preview; int imageDropFrame = -1; };
    const GestureCheck* gestureCheck_ = nullptr;
    bool droppingImage() const { return gestureCheck_ && gestureCheck_->imageDropFrame>=0; }
    struct SilenceJob;
    std::shared_ptr<SilenceJob> silenceJob_;
    bool silenceCurrent() const;
    void checkSilenceContext();
    std::vector<manduo::Command> rangeOps_;
    std::weak_ptr<manduo::application::Session> rangeSession_;
    std::string rangeSequence_;
    int64_t rangeRevision_=-1;
    std::string newClipId(const std::string& prefix) const;
    void readCanvasReply();
    void acceptCanvasSnapshot(const QJsonObject& snapshot);
    void switchToPendingCanvas();
    enum class SwitchPurpose { None, Close, Sync, OpenDir, CreateDir };
    struct PendingSwitch {
        SwitchPurpose purpose{SwitchPurpose::None};
        QString targetPath;
        QString sourceRoot;
        quint64 serial{0};
        bool rememberRecent{false};
        bool savingContinuation{false};
        int width=1920,height=1080,num=24,den=1;
        QStringList media;
    };
    bool beginUserDirectoryAction(SwitchPurpose purpose, const QString& directPath, bool allowPicker, int width=1920,int height=1080,int num=25,int den=1,QStringList media={});
    bool preflightDirectory(SwitchPurpose purpose, const QString& path, QString* error) const;
    bool switchBlockedByBusy(QString* reason) const;
    void askLeaveCanvasOrContinue();
    void continuePendingSwitch();
    bool commitIndependentDirectory();
    void clearCanvasBindingKeepBridge();
    void clearPendingSwitch();
    void rememberRecentProject(const QString& path);
    void loadRecentProjects();
    QString normalizeProjectDir(const QString& path) const;
    bool sameProjectDir(const QString& a, const QString& b) const;
    bool isInternalManagedPath(const QString& path) const;
    bool isCanvasSnapshotPath(const QString& path) const;
    bool isManagedCanvas() const;
    QString mapProjectError(const QString& detail) const;
    QSettings appSettings() const;
    void finishCanvasChange();
    bool canvasDirty() const;
    QHash<QString,std::shared_ptr<std::atomic_bool>> toolTokens_;
    std::shared_ptr<manduo::application::Session> session_;
    AgentRunMonitor agentMonitor_;
    bool presentingAgent_=false, pendingAgentRefresh_=false;
    struct RecognitionTaskState {
        QString taskId;
        int attempt{0};
        quint64 sessionGen{0};
        QString sequenceId;
        int expectedRevision{-1};
        QString status{QStringLiteral("idle")}; // idle|running|stopping|succeeded|failed|stopped|unconfirmed_stop
        QString stage;
        bool active{false};
        bool committing{false};
        bool writeEligible{false};
        bool stopConfirmed{false};
        bool unknownOutcome{false};
        bool hasDeterminateProgress{false};
        int progressDone{0};
        int progressTotal{0};
        int windowIndex{0};
        int windowCount{0};
        QString summary;
        QString message;
        int addedCount{0};
        QStringList addedIds;
        qint64 startedAtMs{0};
        int elapsedSec{0};
        bool terminalEmitted{false};
    };
    RecognitionTaskState recognitionTask_;
    QTimer recognitionElapsedTimer_;
    QElapsedTimer recognitionClock_;
    std::shared_ptr<std::atomic_bool> recognition_;
    std::shared_ptr<std::atomic_bool> alive_{std::make_shared<std::atomic_bool>(true)};
    quint64 recognitionToken_{0};
    quint64 sessionGen_{0};
    quint64 taskIdSerial_{0};
    bool recognitionHasRetryableFailures_{false};
    bool hasPendingCaptionEdit_{false};
    bool captionWorkspaceForeground_{false};
    QString captionStyleScope_{QStringLiteral("track")};
    QJsonObject recognitionRetry_;
    QVariantMap recognitionWindows_;
    QJsonObject lastRecognitionBatch_;
    int catalogRequest_{};
    int sourcesRequest_{};
    void setRecognitionStage(const QString& stage, int done, int total,
                             bool determinate = false, int winIdx = 0, int winCount = 0);
    void publishRecognitionTerminal(const QString& status, const QString& message,
                                    bool committed, int addedCount, const QStringList& addedIds,
                                    bool stopConfirmed, bool unknownOutcome);
    bool baseDecodeInFlight_{false};
    bool baseDecodePending_{false};
    void clearAgentHttpSession();
    bool writeAgentHttpSession();
    bool commitRecognizedCaptions(const QJsonArray& segments, const QString& language,
                                  const QString& scope, const QString& clipId,
                                  int64_t f0, int64_t f1, int minChars, int maxChars,
                                  int expectedRevision, const QString& sequenceId,
                                  QString& notice, int& addedCount, QStringList& addedIds,
                                  bool cacheForRelayout = true);
    void resetCaptionEditState();
    QString editTargetKind_;
    QStringList selectedCaptionIds_;
    QString activeCaptionId_;
    QString referenceClipId_;
    QStringList systemFontFamilies_;
    bool systemFontsLoaded_{false};
    quint64 captionIdSerial_{0};
    bool captionPreviewActive_{false};
    int captionPreviewGestureGen_{0};
    QString captionPreviewJson_;
    QImage baseProgramFrame_;
    int baseProgramFrameIndex_{-1};
    int baseProgramRevision_{-1};
    int baseProgramLimit_{-1};
    QString baseProgramSequence_;
    void renderCaptionPreviewOverlay();
    void decodeCleanProgramBaseAsync(const QString& curSeq, int curRev, int curFrame, int limit);
    void releaseInput();
    void voiceTick();
    bool pumpVoice();
    QTimer voiceTimer_;
    QElapsedTimer voiceClock_;
    QString voiceLabel_,voiceName_;
    unsigned inputId_=0;
    int voiceCount_=0,voiceSkip_=0,voiceStart_=0,voiceRevision_=0,voiceLoop_=0;
    bool retake_=false;
    std::string priorVoice_;
    std::unique_ptr<QTemporaryFile> take_;
    QTimer agentPoll_;
    QString canvasBridge_;
    QString canvasRequest_;
    QString liveCanvasId_;
    QString liveCanvasName_;
    QJsonObject pendingCanvas_;
    QTimer canvasPoll_;
    QElapsedTimer syncIdle_;
    CanvasActivity syncActivity_;
    QString syncProgress_, approvedCanvas_;
    QJsonObject firstSync_;
    void showSyncProgress(const QString& text);
    void endCanvasRequest(bool aborted = true);
    void checkFirstSync(const QJsonObject& canvas, bool preview);
    bool syncPreview_{false};
    int savedCanvasRevision_{-1};
    int canvasMediaEdits_{0};
    int savedCanvasMediaEdits_{0};
    std::shared_ptr<std::atomic_bool> relinkCancel_;
    std::shared_ptr<std::atomic_bool> copyCancel_;
    void runPackage(const QString& id,const QString& destination,qint64 rev);
    bool canvasJob_{false}, recoveryBusy_{false};
    qint64 lastRecoveryRevision_=-1, lastRecoveryEdits_=-1;
    QString appliedContentFingerprint_;
    QString appliedGraphFingerprint_;
    int syncImportCalls_{0};
    int syncSourceHashes_{0};
    int syncCacheHashes_{0};
    int syncMediaCopyFiles_{0};
    qint64 syncMediaCopyBytes_{0};
    int syncRebuildCalls_{0};
    int syncHotHits_{0};
    int syncColdHits_{0};
    int syncFullSyncs_{0};
    quint64 syncJobSerial_{0};
    quint64 syncJobExpected_{0};
    PendingSwitch pendingSwitch_;
    quint64 switchSerial_{0};
    QVariantList recentProjects_;
    QString settingsFileOverride_;
    mutable std::optional<bool> rippleTrimMode_;
    bool rememberRecentEnabled_{true};
    QString status_{"未打开"};
    bool playing_{false};
    int playhead_{0};
    int sourcePlayhead_{0};
    QString indexedSource_;
    quint64 indexRequest_ = 0;
    std::vector<int64_t> pts_;
    manduo::Rational sourceTimeBase_{1,24};
    bool variable_ = false, largeCfr_ = false;
    int displayIndex(int frame) const;
    int frameSlot(int index) const;
    manduo::SourceTime sourceBoundary(int frame, bool exclusive) const;
    bool marked_ = false;
    int programIn_{}, programOut_{};
    int markIn_{0};
    int markOut_{0};
    int shuttleRate_{0};
    QString activeMonitor_{"program"};
    bool selectionEdit(const QString& action,int begin=0,const QString& track={},const QString& grabbed={});
    QStringList selectedClips_;
    struct SequenceView { QString id; int frame,inPoint,outPoint,loop; };
    QList<SequenceView> sequenceParents_;
    void focusSequence(const manduo::Id& id);
    bool clipsCopiedLast_{false};
    std::vector<manduo::Clip> clipboard_;
    std::vector<manduo::Cue> clipboardCues_;
    std::vector<manduo::Marker> clipboardMarks_;
    QString selectedClipId_;
    struct SourceDrag {
        std::weak_ptr<manduo::application::Session> owner;
        QString token, asset, sequence;
        int64_t revision{};
        int length{};
        bool audio{}, linked{};
        manduo::SourceTime start,end;
    } sourceDrag_;
    QString selectedAssetId_;
    mutable QHash<QString,manduo::AudioParams> sourceRoutes_;
    manduo::AudioParams sourceRoute(const std::string& asset) const;
    void addSourceRoute(std::vector<manduo::Command>& ops,const manduo::Sequence& seq) const;
    QString lastSelectionSource_;
    bool framesReady_{false};
    bool programBlank_{false};
    QImage trimImages_[2];
    QString trimStatus_;
    int trimRequest_=0;
    int transformToken_{}, transformPixels_{};
    bool transformWanted_{}, transformRunning_{};
    void startTransformPreview();
    QImage transformBelow_, transformSubject_, transformAbove_;
    QImage programFrame_;
    QImage sourceFrame_;
    QString programUrl_;
    QString sourceUrl_;
    quint64 monitorFrameRevision_{0};
    QTimer playTimer_, auditionTimer_;
    bool auditionPending_=false;
    QElapsedTimer clock_, levelClock_;
    QMetaObject::Connection monitorSync_, monitorLatch_, monitorPresented_;
    qint64 videoSamples_=0, sampleAt_=0, lastSync_=0;
    QString outputDevice_;
    double busPeak_=0,busLufs_=-200;
    QVariantMap mixLevels_;
    QElapsedTimer meterClock_;
    std::shared_ptr<std::atomic_bool> duckCancel_;
    std::vector<manduo::Command> duckOps_;
    QString duckClip_,duckProject_,duckSequence_;
    int duckRevision_{-1};
    double peaks_[2]{};
    qint64 playedSamples_ = 0;
    struct MonitorOptions {
        int loop = 0;
        int volume = 75;
        bool muted = false;
        double level() const { return muted ? 0. : volume / 100.; }
    } monitor_[2];
    int clockStart_ = 0, clockBegin_ = 0, clockEnd_ = 0;
    std::shared_ptr<std::atomic_bool> processing_;
    void clearProxySelection();
    ProxyQueue proxyQueue_;
    ProxyQueue::Request proxyRequest(const QString& id) const;
    void proxyFinished(const ProxyQueue::Request& request,const ProxyQueue::Result& result);
    QString proxyFile_,proxyKey_,proxyCache_;
    QSet<QString> lightProxyIds_;
    bool proxyRefresh_=false;
    void enqueueProxyBatch(const QStringList&,bool);
    std::shared_ptr<PreviewCache> previewTask_;
    QMap<QString,QPair<qint64,qint64>> previewSources_;
    bool previewValid() const;
    QString previewPath_,playingPreview_;
    int previewRevision_=-1;
    qint64 previewBytes_=0,previewModified_=0;
    void resetPreviewCache();
    void selectMonitorBuffer(bool program);
#ifdef MANDUO_HAS_MEDIA
    std::unordered_map<manduo::Id,manduo::media::ProgramProxy> programProxies_;
#endif
    int sourceLength_ = 0, programLength_ = 0;
    manduo::Rational sourceRate_{24,1};
    double clockFps_ = 24.;
    void tickPlayback();
    void updateSourceLength();
#ifdef MANDUO_HAS_MEDIA
    struct AudioPreparation;
    AudioPreparation* audioPreparation_=nullptr;
    QThreadPool listeningPool_;
    bool outputDriverPrepared_=false;
    QTimer prepareTimer_;
    void discardAudioPreparation(bool replacing=false);
    void prepareMonitorAudio(bool play);
    void pollMonitorAudio(AudioPreparation* job);
    manduo::Sequence listeningSequence(bool program,int end) const;
    void queueMonitorAudio();
    std::unique_ptr<manduo::media::Engine> listener_;
    // Committed gains since the immutable scrub/preview graph was built.
    std::unordered_map<manduo::Id, double> programGainEdits_;
    std::unordered_map<manduo::Id, manduo::Transform> programGainCurves_;
    std::vector<manduo::Id> marqueeListening_;
#endif
    QString renderTargetIssue(const QString& path, const QJsonObject& expected = {});
    struct RenderJob {
        int id;
        QString path;
        QByteArray snapshot;
        qint64 revision;
        QString status;
        QJsonObject target;
        bool canceled{};
        int percent{};
        QString error;
    };
    QList<RenderJob> renders_;
    int nextRender_{},runningRender_{};
    QProcess* agentHttp_{};
    QVariantMap agentHttpSettings_;
    QString agentEndpoint_, agentToken_, agentHttpError_, agentHttpSessionPath_;
    bool agentStopping_{};
    QProcess* exportWorker_{};
    void startRender();
    void endRender(bool success);
    bool exportInProgress_{false};
#ifdef MANDUO_HAS_MEDIA
    struct ScrubGraph;
    void renderPendingScrub();
    void buildPendingProgram();
    void ensureProgramGraph();
    bool programBuildPending_{false};
    bool programBuildRunning_{false};
    std::shared_ptr<ScrubGraph> scrubGraph_;
    quint64 scrubContext_{0};
    quint64 programScrubSerial_{0};
    bool asyncMonitor(bool program) const;
    void prepareSourceWindow();
    void primeMonitor(bool program,int frame,bool forward);
    void requestPicture(bool program,bool draft);
    bool draftPicture_[2]{};
    bool sourceDragging_{false};
    int sourceDirection_{0};
    int programScrubDirection_{0};
    bool programDragging_{false};
    quint64 sourceScrubSerial_{0};
    bool scrubInFlight_{false};
    bool pendingProgramScrub_{false};
    bool pendingSourceScrub_{false};
    bool programGraphReady_{false};
    std::unique_ptr<manduo::media::Engine> media_;
    std::filesystem::path sourceMedia_;
#endif
    QString actionsJson_;
    QString skinJson_;
    QString skinId_;
    QJsonObject skinTokens_;
    QVariantMap displaySkin_;
    void updateDisplaySkin();
    QString lastAuditionJson_{"{}"};
    QString canvasName_{"未选画布"};
    void loadActionCatalog();
    void loadSkinFromStores();
    bool applySkinDocument(const QString& jsonText, bool writeCache);
    QString bundledSkinPath() const;
    QString skinCachePath() const;
    void refreshHostSkin(const QString& path);
    mutable std::unordered_map<std::string, double> sourceFpsCache_;
};

