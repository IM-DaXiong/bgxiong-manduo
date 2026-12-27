#pragma once
#include <QObject>
#include <QString>
#include <QVariantMap>
#include <memory>
#include <QElapsedTimer>
#include <QTimer>
#include <QQueue>

namespace manduo::application { class Session; }

class AgentRunMonitor : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(QString runId READ runId NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString phase READ phase NOTIFY changed)
    Q_PROPERTY(QString stepSummary READ stepSummary NOTIFY changed)
    Q_PROPERTY(bool followLive READ followLive WRITE setFollowLive NOTIFY followLiveChanged)
    Q_PROPERTY(qint64 revision READ revision NOTIFY changed)
public:
    explicit AgentRunMonitor(QObject* parent = nullptr);
    void setSession(const std::shared_ptr<manduo::application::Session>& session);
    ~AgentRunMonitor() override;
    void poll();
    bool confirm(const QString& runId, const QString& sequenceId);
    qint64 presentedCursor() const { return presented_; }
    QString sequenceId() const;
    bool visual() const { return visual_ && (active_ || waiting_ || !queue_.isEmpty()); }
    bool automaticBatch() const { return automaticBatch_; }
    bool watching() const { return followLive_ && !paused_ && !blocked_; }
    QVariantMap step() const { return step_; }
    QVariantList records() const { return records_; }
    int backlog() const { return queue_.size(); }
    void pauseFollow(bool paused);
    void skip();
    void poolBusy(bool busy);
    int poolCompleted() const { return poolCompleted_; }
    void setPoolCompleted(int count) { poolCompleted_=count; }
    bool progress(const QString& runId,qint64 eventSeq,int count,int total,int order);
    void landed(const QString& runId,qint64 eventSeq);
    void markDisplayed(qint64 revision) { displayedRevision_=revision; }
    qint64 displayedRevision() const { return displayedRevision_; }

    QString windowId() const { return windowId_; }
    bool active() const { return active_; }
    QString runId() const { return runId_; }
    QString status() const { return status_; }
    QString phase() const { return phase_; }
    QString stepSummary() const { return stepSummary_; }
    bool followLive() const { return followLive_; }
    void setFollowLive(bool on);
    qint64 revision() const { return revision_; }

    Q_INVOKABLE bool stopRun();

signals:
    void changed();
    void presentationChanged();
    void recordsChanged();
    void followLiveChanged();
    void committedRevision(qint64 revision);

private:
    std::shared_ptr<manduo::application::Session> session_;
    bool active_{false};
    bool followLive_{true};
    QString runId_;
    QString status_;
    QString phase_;
    QString stepSummary_;
    qint64 revision_{0};
    qint64 eventCursor_{0};
    qint64 displayedRevision_{-1};
    QString windowId_, sequenceId_;
    bool automaticBatch_=false, visual_=false, paused_=false, blocked_=false, waiting_=false, poolBusy_=false;
    int retries_=0, poolCompleted_=0;
    qint64 presented_=0;
    QTimer beat_;
    QElapsedTimer shown_;
    QQueue<QVariantMap> queue_;
    QVariantMap step_, latest_;
    QVariantList records_;
    void clearPresentation();
    void next();
    void detach();
    void reset();
    void fail();
};
