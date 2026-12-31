#pragma once

#include "Backend.h"
#include "application/Session.h"
#include "application/RoughCutRun.h"
#include "application/WorkspaceEndpoint.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLockFile>
#include <QMap>
#include <QPointer>
#include <QTimer>
#include <algorithm>

// One user-only local pipe per editor. A socket represents one request.
// No remote filesystem API: directory import always goes through Backend.
class AgentWorkspace final : public QObject {
    Backend& editor_;
    QLocalServer server_;
    const QString id_ = editor_.agentMonitor_.windowId();
    QHash<QString,QJsonObject> imports_;
    QHash<QString,QString> directories_;
    QLockFile marker_{manduo::workspace::directory().filePath(id_ + ".live")};
    QPointer<QLocalSocket> analysis_, assets_;
    bool directoryPending_ = false;

    QString preparationId_;
    QTimer expiry_;
    void endPreparation() {
        if (preparationId_.isEmpty()) return;
        expiry_.stop();
        preparationId_.clear();
        emit editor_.agentPreparing(false);
    }
    void prepare(QLocalSocket* socket,const QJsonObject& request) {
        if (request.value("cancel").toBool()) {
            if (preparationId_.isEmpty() || request.value("importId").toString()!=preparationId_)
                return reply(socket,{{"ok",false},{"code","unknown_preparation"}});
            endPreparation();
            return reply(socket,{{"ok",true}});
        }
        if (!preparationId_.isEmpty() || directoryPending_ || editor_.importing() || editor_.canvasBusy() ||
            editor_.agentRunActive() || assets_ || analysis_ || editor_.playing())
            return reply(socket,{{"ok",false},{"code","workspace_busy"}});
        const auto key=QUuid::createUuid().toString(QUuid::WithoutBraces);
        preparationId_=key;
        expiry_.start(120000);
        emit editor_.agentPreparing(true);
        const QJsonObject result{{"ok",true},{"workspaceId",id_},{"importId",key}};
        if (request.value("detached").toBool()) return reply(socket,result);
        connect(socket,&QLocalSocket::disconnected,this,[this,key]{
            if (key==preparationId_) endPreparation();
        });
        socket->write(QJsonDocument(result).toJson(QJsonDocument::Compact) + '\n');
        socket->flush();
    }

    QJsonObject snapshot() const {
        const auto ids=editor_.session_ ? editor_.session_->store().sequenceIds() : std::vector<std::string>{};
        return {{"sequenceId",ids.empty()?QString():QString::fromStdString(ids.front())},
                {"runId",editor_.agentMonitor_.runId()},{"poolCompleted",editor_.agentMonitor_.poolCompleted()},{"presentedCursor",editor_.agentMonitor_.presentedCursor()},
                {"ok",true},{"workspaceId",id_},{"pid",QCoreApplication::applicationPid()},
                {"projectId",editor_.projectId()},{"name",editor_.projectName()},
                {"path",editor_.projectPath()},{"revision",editor_.revision()},
                {"displayedRevision",editor_.agentMonitor_.displayedRevision()},
                {"busy",directoryPending_ || editor_.importing() || editor_.canvasBusy()},
                {"preparing",!preparationId_.isEmpty()},{"analyzing",editor_.shotAnalysisBusy_}};
    }
    static void reply(QLocalSocket* socket,const QJsonObject& data) {
        socket->write(QJsonDocument(data).toJson(QJsonDocument::Compact) + '\n');
        socket->disconnectFromServer();
    }
    void startDirectory(QLocalSocket* socket,const QString& path,QString key) {
        if (!preparationId_.isEmpty()) {
            if (key.isEmpty()) key=preparationId_;
            if (key==preparationId_) endPreparation();
        }
        if (key.isEmpty()) key=QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (key.size()>128 || key.contains(QChar::Null)) return reply(socket,{{"ok",false},{"code","invalid_import_id"}});
        if (imports_.contains(key)) {
            if (directories_.value(key)!=path) return reply(socket,{{"ok",false},{"code","import_id_conflict"}});
            return reply(socket,imports_.value(key));
        }
        if (directoryPending_ || editor_.importing() || editor_.canvasBusy() || editor_.canvasDirty() ||
            editor_.agentRunActive() || assets_ || editor_.shotAnalysisBusy_)
            return reply(socket,{{"ok",false},{"code","workspace_busy"}});
        if (!QDir::isAbsolutePath(path) || !QFileInfo(path).isDir() || path.contains(QChar::Null))
            return reply(socket,{{"ok",false},{"code","invalid_directory"}});
        directoryPending_ = true;
        if (!editor_.importDirectory(path,true)) {
            directoryPending_ = false;
            return reply(socket,{{"ok",false},{"code","directory_rejected"},{"message",editor_.statusText()}});
        }
        directories_[key]=path;
        imports_[key]={{"ok",false},{"code","import_pending"},{"importId",key},{"workspaceId",id_}};
        connect(&editor_, &Backend::directoryImportFinished, this,
                [this,key,guard=QPointer<QLocalSocket>(socket)](bool success,const QString& error){
            directoryPending_ = false;
            auto finish=[&](QJsonObject result){
                result["workspaceId"]=id_;
                result["importId"]=key;
                result["importSummary"]=editor_.importSummary();
                imports_[key]=result;
                if (guard && guard->state()==QLocalSocket::ConnectedState) reply(guard,result);
            };
            if (!success) return finish({{"ok",false},{"code","directory_failed"},{"message",error}});
            try {
                auto result=snapshot();
                result["message"]=editor_.statusText();
                finish(result);
            }
            catch (const std::exception& ex) {
                finish({{"ok",false},{"code","workspace_error"},{"message",QString::fromUtf8(ex.what())}});
            }
        },Qt::SingleShotConnection);
    }
    QSet<QLocalSocket*> timeline_;
    std::weak_ptr<manduo::application::Session> timelineOwner_;
    bool showingSequence(const std::string& seq) const {
        const auto ids=editor_.session_->store().sequenceIds();
        return !ids.empty() && (seq.empty() || ids.front()==seq);
    }
    void timeline(QLocalSocket* socket,const QJsonObject& request) {
        auto session=editor_.session_;
        const auto seq=request.value("sequenceId").toString().toStdString();
        if (!session || request.value("projectId").toString()!=editor_.projectId() ||
            QDir(request.value("path").toString())!=QDir(editor_.projectPath()) ||
            !showingSequence(seq)) {
            socket->disconnectFromServer();
            return;
        }
        if (timelineOwner_.lock()!=session) {
            timeline_.clear();
            timelineOwner_=session;
        }
        timeline_.insert(socket);
        emit editor_.agentTimelineActivity(true);
        connect(socket,&QLocalSocket::disconnected,this,[this,socket,weak=std::weak_ptr(session),seq]{
            if (!timeline_.remove(socket)) return;
            const auto owner=weak.lock();
            if (owner && owner==editor_.session_ && socket->canReadLine()) {
                try {
                    const auto id=QJsonDocument::fromJson(socket->readLine()).object().value("requestId").toString();
                    const auto receipt=owner->store().loadReceipt(id.toStdString());
                    if (receipt.is_object() && receipt.value("sequenceId","")==seq &&
                        receipt.value("revision",qint64(-1))==owner->store().currentRevision() &&
                        showingSequence(seq)) {
                        editor_.agentMonitor_.poll();
                        const auto data=QByteArray::fromStdString(receipt.at("changes").dump());
                        emit editor_.agentTimelineCommitted(QJsonDocument::fromJson(data).toVariant().toList());
                    }
                } catch (const std::exception&) { qWarning()<<"[MANDUO_WORKSPACE] timeline receipt unavailable"; }
            }
            if (timeline_.isEmpty()) emit editor_.agentTimelineActivity(false);
        });
    }
    // Each external read owns its pipe. When a shorter, newer call finishes,
    // return to the outstanding read instead of clearing another tool's status.
    struct Read {
        QString source, label, target, outcome;
    };
    QMap<quint64,Read> reads_;
    quint64 nextRead_ = 0;
    std::weak_ptr<manduo::application::Session> readOwner_;
    QString readTarget(const QJsonObject& row) const {
        const auto id=row.value("assetVersionId").toString();
        QStringList parts;
        if (!id.isEmpty()) {
            try {
                const auto title=editor_.assetDisplayName(id);
                if (!title.isEmpty()) parts << QFileInfo(title).fileName().simplified().left(120);
            } catch (const std::exception&) {
                // An unavailable asset must not turn a progress message into a tool error.
            }
        }
        const auto detail=row.value("detail").toString().simplified().left(160);
        if (!detail.isEmpty()) parts << detail;
        return parts.join(QStringLiteral(" · "));
    }
    void showRead(const Read& row,bool started) {
        emit editor_.agentReadActivity(row.source,row.label,row.target,started,row.outcome);
    }
    void read(QLocalSocket* socket,const QJsonObject& request) {
        auto session=editor_.session_;
        const auto path=request.value("path").toString(), project=request.value("projectId").toString();
        const auto source=request.value("source").toString();
        const auto label=request.value("label").toString().simplified().left(48);
        const bool opening=request.value("opening").toBool() && project.isEmpty();
        if (!session || path.isEmpty() || QDir(path)!=QDir(editor_.projectPath()) ||
            (!opening && project!=editor_.projectId()) || label.isEmpty() ||
            (source!="CLI" && source!="MCP")) {
            return reply(socket,{{"ok",false},{"code","read_target_mismatch"}});
        }
        if (readOwner_.lock()!=session) {
            reads_.clear();
            readOwner_=session;
        }
        const auto key=++nextRead_;
        reads_.insert(key,{source,label,readTarget(request),{}});
        showRead(reads_.last(),true);
        auto receive=[this,socket,key]{
            auto it=reads_.find(key);
            if (it==reads_.end() || readOwner_.lock()!=editor_.session_) return;
            while (socket->canReadLine()) {
                const auto row=QJsonDocument::fromJson(socket->readLine()).object();
                if (!it->outcome.isEmpty()) continue;
                if (row.value("finished").toBool())
                    it->outcome=row.value("ok").toBool() ? "done" : "failed";
                else if (row.contains("assetVersionId") || row.contains("detail")) {
                    it->target=readTarget(row);
                    if (key==reads_.lastKey()) showRead(*it,false);
                }
            }
        };
        connect(socket,&QLocalSocket::readyRead,this,receive);
        connect(socket,&QLocalSocket::disconnected,this,[this,key,receive]{
            receive();
            if (!reads_.contains(key)) return;
            const bool displayed=key==reads_.lastKey();
            auto last=reads_.take(key);
            if (!displayed || readOwner_.lock()!=editor_.session_) return;
            if (last.outcome.isEmpty()) last.outcome="interrupted";
            showRead(reads_.isEmpty() ? last : reads_.last(),false);
        });
        receive();
        // Give even a very short query a visible first frame. The external tool
        // bounds this wait and can proceed if the window is hidden or stalled.
        const auto ack=[socket]{
            if (socket->state()!=QLocalSocket::ConnectedState) return;
            socket->write("{\"ok\":true}\n");
            socket->flush();
        };
        auto* window=editor_.workspaceWindow_.data();
        if (window && window->isExposed() && editor_.agentWatching() && !editor_.playing()) {
            connect(window,&QQuickWindow::frameSwapped,socket,ack,Qt::SingleShotConnection);
            window->update();
        } else ack();
    }
    void activity(QLocalSocket* socket,const QJsonObject& request,bool analysis) {
        const auto path=editor_.projectPath(), project=editor_.projectId();
        if (path.isEmpty() || project!=request.value("projectId").toString() ||
            QDir(path)!=QDir(request.value("path").toString()) || (analysis?editor_.shotAnalysisBusy_:!assets_.isNull())) {
            socket->disconnectFromServer();
            return;
        }
        auto current=[this,path,project]{return editor_.projectPath()==path && editor_.projectId()==project;};
        auto total=std::max(1,request.value("total").toInt());
        auto ids=std::make_shared<QStringList>();
        if (analysis) {
            analysis_=socket;
            editor_.shotAnalysisBusy_=true;
            emit editor_.agentAnalysisProgress(QStringLiteral("正在分析素材"),0,total,true);
        } else {
            assets_=socket;
            emit editor_.importFlowStarted(QStringLiteral("正在导入素材"),true);
        }
        auto receive=[this,socket,analysis,current,total,ids]{
            while (socket->canReadLine()) {
                const auto row=QJsonDocument::fromJson(socket->readLine()).object();
                if (!current()) continue;
                if (analysis && socket==analysis_ && row.contains("done"))
                    emit editor_.agentAnalysisProgress(QStringLiteral("正在分析素材"),std::clamp(row.value("done").toInt(),0,total),total,true);
                else if (!analysis && socket==assets_) {
                    const auto id=row.value("asset").toString();
                    if (!id.isEmpty()) ids->append(id);
                }
            }
        };
        connect(socket,&QLocalSocket::readyRead,this,receive);
        connect(socket,&QLocalSocket::disconnected,this,[this,socket,current,analysis,receive,ids]{
            receive();
            if (analysis && socket==analysis_) {
                analysis_.clear();
                editor_.shotAnalysisBusy_=false;
                if (current()) emit editor_.agentAnalysisProgress({},0,0,true);
            } else if (!analysis && socket==assets_) {
                assets_.clear();
                if (current()) {
                    editor_.invalidateNames();
                    emit editor_.projectChanged();
                    editor_.prepareImportThumbs(*ids);
                }
            }
        });
        receive();
    }
    void confirm(QLocalSocket* socket,const QJsonObject& request) {
        const auto run=request.value("runId").toString(), seq=request.value("sequenceId").toString();
        const auto key=request.value("importId").toString();
        auto session=editor_.session_;
        if (!session || directoryPending_ || editor_.importing() ||
            request.value("projectId").toString()!=editor_.projectId() ||
            QDir(request.value("path").toString())!=QDir(editor_.projectPath()) ||
            (!key.isEmpty() && (!imports_.value(key).value("ok").toBool() ||
             imports_.value(key).value("projectId")!=request.value("projectId") ||
             QDir(imports_.value(key).value("path").toString())!=QDir(editor_.projectPath()))) ||
            !editor_.agentMonitor_.confirm(run,seq))
            return reply(socket,{{"ok",false},{"code","workspace_binding_refused"}});
        endPreparation();
        if (request.value("automatic").toBool()) {
            if (auto timer=timeouts_.value(run)) {
                timer->start();
                return reply(socket,snapshot());
            }
            auto* timer=new QTimer(this);
            timer->setSingleShot(true);
            timeouts_.insert(run,timer);
            connect(timer,&QTimer::timeout,this,[this,run,timer,weak=std::weak_ptr(session)]{
                timer->deleteLater();
                timeouts_.remove(run);
                if (auto current=weak.lock()) {
                    try {
                        manduo::application::RoughCutRun runs(current->store());
                        auto id=run.toStdString();
                        auto snap=runs.load(id);
                        if (snap && runs.isWritable(id) && snap->skill.skillId=="manduo.directory.batch" &&
                            runs.workspaceId(id)==id_.toStdString()) runs.stop(id);
                    } catch (const std::exception&) { qWarning()<<"[MANDUO_WORKSPACE] cleanup failed"; }
                }
            });
            timer->start(120000);
        }
        reply(socket,snapshot());
    }
    QHash<QString,QTimer*> timeouts_;
    QPointer<QLocalSocket> pythonPeer_;
    void pythonConfirm(QLocalSocket* socket,const QJsonObject& request) {
        auto session=editor_.session_;
        const auto kind=request.value("kind").toString();
        if(!session || pythonPeer_ || editor_.projectId()!=request.value("projectId").toString() ||
           QDir(editor_.projectPath())!=QDir(request.value("path").toString()) ||
           (kind!="install" && kind!="workflow.save" && kind!="workflow.retire"))
            return reply(socket,{{"ok",false},{"code","ACCESS_CHANGED"}});
        pythonPeer_=socket;
        const auto rev=editor_.revision();
        connect(socket,&QLocalSocket::disconnected,this,[this,socket]{
            if(pythonPeer_==socket){pythonPeer_.clear();emit editor_.pythonDismiss();}
        });
        connect(&editor_,&Backend::pythonAnswered,socket,[this,socket,session,rev](bool ok){
            if(pythonPeer_!=socket)return;
            pythonPeer_.clear();
            ok=ok && editor_.session_==session && editor_.revision()==rev;
            reply(socket,{{"ok",ok},{"code",ok?"OK":"CANCELLED"}});
        });
        emit editor_.pythonRequested(request.toVariantMap());
    }
    void accept(QLocalSocket* socket) {
        socket->setReadBufferSize(manduo::workspace::maxLine);
        connect(socket,&QLocalSocket::disconnected,socket,&QObject::deleteLater);
        const auto parse=[this,socket]{
            if (!socket->canReadLine() || socket->property("accepted").toBool()) return;
            socket->setProperty("accepted",true);
            const auto request=QJsonDocument::fromJson(socket->readLine()).object();
            const auto op=request.value("action").toString();
            try {
                if (op=="status") reply(socket,snapshot());
                else if (op=="pythonConfirm") pythonConfirm(socket,request);
                else if (op=="openProject") {
                    const auto targetPath = request.value("path").toString();
                    const auto sequence = request.value("sequenceId").toString();
                    QString reason;
                    if (directoryPending_ || !preparationId_.isEmpty() || assets_ || analysis_ ||
                        editor_.playing() || editor_.switchBlockedByBusy(&reason))
                        return reply(socket,{{"ok",false},{"code","workspace_busy"}});
                    if (targetPath.isEmpty() || !QDir(targetPath).exists())
                        return reply(socket,{{"ok",false},{"code","project_not_found"}});
                    if (!editor_.projectPath().isEmpty()) {
                        if (QFileInfo(targetPath) != QFileInfo(editor_.projectPath()))
                            return reply(socket,{{"ok",false},{"code","workspace_changed"}});
                    } else if (!editor_.openProject(targetPath)) {
                        return reply(socket,{{"ok",false},{"code","open_failed"},{"message",editor_.statusText()}});
                    }
                    if (!sequence.isEmpty() && snapshot().value("sequenceId").toString() != sequence &&
                        !editor_.sequenceAction("switch", {{"childId",sequence}}))
                        return reply(socket,{{"ok",false},{"code","sequence_unavailable"}});
                    if (auto* window = editor_.workspaceWindow_.data()) {
                        if (window->visibility() == QWindow::Minimized) window->showNormal();
                        window->raise();
                        window->requestActivate();
                    }
                    reply(socket,snapshot());
                }
                else if (op=="prepareEditing") prepare(socket,request);
                else if (op=="confirmRun") confirm(socket,request);
                else if (op=="directory") startDirectory(socket,request.value("directory").toString(),request.value("importId").toString());
                else if (op=="importStatus") reply(socket,imports_.value(request.value("importId").toString(),
                        QJsonObject{{"ok",false},{"code","unknown_import"}}));
                else if (op=="timeline") timeline(socket,request);
                else if (op=="read") read(socket,request);
                else if (op=="analysis" || op=="assets") activity(socket,request,op=="analysis");
                else reply(socket,{{"ok",false},{"code","invalid_operation"}});
            } catch (const std::exception& ex) {
                if (op=="directory") directoryPending_=false;
                reply(socket,{{"ok",false},{"code","workspace_error"},{"message",QString::fromUtf8(ex.what())}});
            }
        };
        connect(socket,&QLocalSocket::readyRead,this,parse);
        QTimer::singleShot(5000,socket,[socket]{if (!socket->property("accepted").toBool()) socket->abort();});
        parse();
    }
public:
    ~AgentWorkspace() override {
        // The server owns accepted sockets. Its destructor can emit disconnected
        // after our request maps and even the owning Backend's state are gone.
        for (auto* socket : server_.findChildren<QLocalSocket*>())
            QObject::disconnect(socket,nullptr,this,nullptr);
        server_.close();
    }
    explicit AgentWorkspace(Backend& editor):QObject(&editor),editor_(editor){
        expiry_.setSingleShot(true);
        connect(&expiry_,&QTimer::timeout,this,&AgentWorkspace::endPreparation);
        connect(&editor_,&Backend::importFlowStarted,this,&AgentWorkspace::endPreparation);
        connect(&editor_,&Backend::projectChanged,this,&AgentWorkspace::endPreparation);
        server_.setSocketOptions(QLocalServer::UserAccessOption);
        connect(&server_,&QLocalServer::newConnection,this,[this]{
            while (auto* socket=server_.nextPendingConnection()) accept(socket);
        });
        if (!manduo::workspace::directory().mkpath(".") ||
            !server_.listen(manduo::workspace::endpoint(id_)) || !marker_.tryLock(0)) {
            qWarning()<<"[MANDUO_WORKSPACE] Local editor discovery unavailable"<<server_.errorString();
            server_.close();
        }
    }
};
