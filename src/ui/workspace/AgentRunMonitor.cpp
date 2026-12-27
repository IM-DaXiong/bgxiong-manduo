#include "AgentRunMonitor.h"
#include "application/RoughCutRun.h"
#include "application/Session.h"
#include <QJsonDocument>
#include <QSettings>
#include <QDir>
#include <QUuid>
#include <algorithm>

using manduo::application::RoughCutRun;

static QSettings monitorSettings() {
    const auto root=qEnvironmentVariable("MANDUO_TEST_ROOT");
    if (!root.isEmpty()) return QSettings(QDir(root).filePath("test.ini"),QSettings::IniFormat);
    return QSettings("BGXiong","Manduo");
}


AgentRunMonitor::AgentRunMonitor(QObject* parent) : QObject(parent), windowId_(QUuid::createUuid().toString(QUuid::WithoutBraces)) {
    followLive_=monitorSettings().value("agent/followLive",true).toBool();
    beat_.setSingleShot(true);
    connect(&beat_,&QTimer::timeout,this,[this] {
        if (waiting_) { fail(); return; }
        const auto event=step_.value("eventSeq").toLongLong();
        if (phase_=="preview" || phase_=="observe" || phase_=="committed" || step_.value("locateOnly").toBool()) {
            step_.clear();
            emit presentationChanged();
        }
        presented_=std::max(presented_,event);
        if (!queue_.isEmpty()) next();
    });
}

AgentRunMonitor::~AgentRunMonitor() { detach(); }

void AgentRunMonitor::detach() {
    if (!session_ || runId_.isEmpty()) return;
    try { RoughCutRun(session_->store()).clearSubscription(windowId_.toStdString()); }
    catch (const std::exception&) { qWarning("[agent] subscription close failed"); }
}

void AgentRunMonitor::clearPresentation() {
    beat_.stop();
    waiting_=false;
    queue_.clear();
    step_.clear();
    emit presentationChanged();
}

void AgentRunMonitor::reset() {
    runId_.clear();
    sequenceId_.clear();
    status_.clear();
    phase_.clear();
    stepSummary_.clear();
    revision_=eventCursor_=presented_=0;
    retries_=0;
    automaticBatch_=active_=visual_=paused_=blocked_=false;
    latest_.clear();
    records_.clear();
    clearPresentation();
    emit recordsChanged();
}

void AgentRunMonitor::setSession(const std::shared_ptr<manduo::application::Session>& session) {
    detach();
    session_=session;
    displayedRevision_=session_ ? session_->store().currentRevision() : -1;
    reset();
    emit changed();
    poll();
}

QString AgentRunMonitor::sequenceId() const {
    if (!sequenceId_.isEmpty() || !session_) return sequenceId_;
    const auto ids=session_->store().sequenceIds();
    return ids.empty()?QString():QString::fromStdString(ids.front());
}

bool AgentRunMonitor::confirm(const QString& id,const QString& sequence) {
    if (!session_ || id.isEmpty() || sequence.isEmpty()) return false;
    auto& store=session_->store();
    RoughCutRun runs(store);
    const auto key=id.toStdString();
    const auto snap=runs.load(key);
    if (!snap || snap->projectId!=session_->projectId() || snap->sequenceId!=sequence.toStdString() ||
        runs.workspaceId(key)!=windowId_.toStdString() || !runs.isWritable(key)) return false;
    if (id!=runId_) {
        if (active_) poll();
        if (active_ || waiting_) return false;
        const auto ids=store.sequenceIds();
        if (std::find(ids.begin(),ids.end(),snap->sequenceId)==ids.end()) return false;
        reset();
        runId_=id;
        sequenceId_=sequence;
        visual_=active_=true;
        automaticBatch_=snap->skill.skillId=="manduo.directory.batch";
        store.preferSequence(snap->sequenceId);
        emit changed();
        if (ids.front()!=snap->sequenceId) emit committedRevision(store.currentRevision());
    }
    poll();
    return visual_ && active_ && !blocked_ && !retries_ && runId_==id && sequenceId_==sequence;
}

void AgentRunMonitor::setFollowLive(bool on) {
    if (followLive_==on) return;
    followLive_=on;
    monitorSettings().setValue("agent/followLive",on);
    paused_=false;
    emit followLiveChanged();
    skip();
}

void AgentRunMonitor::pauseFollow(bool paused) {
    if (!followLive_ || paused_==paused || (!active_ && !waiting_ && queue_.isEmpty() && step_.isEmpty())) return;
    paused_=paused;
    skip();
}

void AgentRunMonitor::skip() {
    clearPresentation();
    if (!blocked_) presented_=eventCursor_;
    emit changed();
    if (watching() && !latest_.isEmpty() && active_) {
        step_=latest_;
        step_["locateOnly"]=true;
        emit presentationChanged();
        beat_.start(1000);
    }
}

bool AgentRunMonitor::progress(const QString& id,qint64 seq,int count,int total,int order) {
    if (!waiting_ || runId_!=id || step_.value("eventSeq").toLongLong()!=seq) return false;
    step_["shown"]=count;
    step_["total"]=total;
    step_["changeIndex"]=order;
    emit changed();
    return true;
}

void AgentRunMonitor::landed(const QString& id,qint64 seq) {
    if (!waiting_ || runId_!=id || step_.value("eventSeq").toLongLong()!=seq) return;
    presented_=seq;
    waiting_=false;
    beat_.start(int(std::max<qint64>(1,410-shown_.elapsed())));
    emit changed();
}

void AgentRunMonitor::poolBusy(bool busy) {
    poolBusy_=busy;
    if (busy) poolCompleted_=0;
    // Wait for the pool's clear() to finish before starting the next flight.
    if (!busy) QTimer::singleShot(0,this,[this] {
        if (!beat_.isActive()) next();
    });
}

void AgentRunMonitor::next() {
    if (queue_.isEmpty() || waiting_ || !watching()) return;
    if (poolBusy_ && visual_ && queue_.head().value("phase")!="ready") {
        emit changed();
        return;
    }
    step_=queue_.dequeue();
    phase_=step_.value("phase").toString();
    stepSummary_=step_.value("note").toString();
    const auto seq=step_.value("eventSeq").toLongLong();
    waiting_=phase_=="committed" && visual_;
    if (phase_=="ready" || !visual_) presented_=seq;
    shown_.restart();
    const int dwell=phase_=="observe" && queue_.size()>6 ? 160 : 410;
    beat_.start(waiting_ ? 60000 : phase_=="ready" ? 1 : dwell);
    emit changed();
    emit presentationChanged();
}

void AgentRunMonitor::fail() {
    if (blocked_) return;
    blocked_=true;
    detach();
    clearPresentation();
    phase_="unavailable";
    emit changed();
}

void AgentRunMonitor::poll() {
    if (!session_) return;
    try {
        auto& store=session_->store();
        RoughCutRun runs(store);
        if (!active_ && queue_.isEmpty() && !waiting_) {
            // Headless work remains observable. A visual run needs an explicit pipe confirmation.
            const auto seq=sequenceId();
            const auto found=seq.isEmpty()?std::nullopt:runs.activeForSequence(seq.toStdString());
            if (found && runs.workspaceId(found->runId).empty() && found->runId!=runId_.toStdString()) {
                reset();
                runId_=QString::fromStdString(found->runId);
                sequenceId_=seq;
                active_=true;
                emit changed();
            }
        }
        const auto current=store.currentRevision();
        if (current!=displayedRevision_) {
            emit committedRevision(current);
            displayedRevision_=current;
        }
        if (!active_) { retries_=0; return; }
        const auto key=runId_.toStdString();
        const auto snap=runs.load(key);
        if (!snap || snap->projectId!=session_->projectId() || snap->sequenceId!=sequenceId_.toStdString() ||
            (visual_ && runs.workspaceId(key)!=windowId_.toStdString())) return fail();
        const bool terminal=RoughCutRun::isTerminal(snap->status);
        if (blocked_ && !terminal) return;
        if (!terminal) runs.touchSubscription(windowId_.toStdString(),key);
        if (snap->eventCursor==eventCursor_ && !terminal && !status_.isEmpty()) { retries_=0; return; }
        const auto page=runs.status(key,eventCursor_);
        if (!page.value("ok",false)) throw std::runtime_error("missing run");
        const auto prior=eventCursor_;
        for (const auto& event:page.at("events")) {
            const auto seq=event.value("eventSeq",qint64(0));
            if (seq<=eventCursor_) continue;
            if (seq!=eventCursor_+1 || event.value("runId","")!=key || event.value("sequenceId","")!=snap->sequenceId)
                throw std::runtime_error("event gap");
            auto entry=QJsonDocument::fromJson(QByteArray::fromStdString(event.dump())).toVariant().toMap();
            const auto target=entry.take("target").toMap();
            for (const auto& field:{"changes","ok","requestId","note","code","target"})
                if (target.contains(field)) entry[field]=target.value(field);
            entry["index"]=0;
            const auto phase=entry.value("phase").toString();
            eventCursor_=seq;
            records_.prepend(entry);
            if (phase=="committed" || phase=="observe") latest_=entry;
            if (watching()) queue_.enqueue(entry);
            else { presented_=seq; phase_=phase; }
        }
        if (prior==eventCursor_ && eventCursor_<snap->eventCursor) throw std::runtime_error("missing events");
        revision_=snap->revision;
        status_=QString::fromStdString(snap->status);
        if (terminal && eventCursor_>=snap->eventCursor) {
            active_=false;
            detach();
            if (status_!="completed") {
                latest_.clear();
                clearPresentation();
                phase_=status_;
                presented_=eventCursor_;
            }
        }
        retries_=0;
        if (eventCursor_!=prior) emit recordsChanged();
        if (!queue_.isEmpty() && !waiting_ && !beat_.isActive()) next();
        else emit changed();
    } catch (const std::exception&) {
        if (++retries_>=4) fail();
    }
}

bool AgentRunMonitor::stopRun() {
    if (!session_ || !active_) return false;
    try {
        auto out=RoughCutRun(session_->store()).stop(runId_.toStdString());
        poll();
        return out.value("ok",false);
    } catch (const std::exception&) {
        fail();
        return false;
    }
}
