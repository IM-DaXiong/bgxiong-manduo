#pragma once
#include "application/WorkspaceEndpoint.h"
#include "application/Session.h"
#include <QDeadlineTimer>
#include <QLockFile>
#include <nlohmann/json.hpp>

namespace manduo::workspace {
using Json = nlohmann::json;

inline QStringList windows() {
    QStringList ids;
    for (const auto& file : directory().entryList({"*.live"}, QDir::Files | QDir::NoSymLinks)) {
        const auto id = file.chopped(5);
        if (endpoint(id).isEmpty()) continue;
        QLockFile marker(directory().filePath(file));
        marker.setStaleLockTime(0);
        if (!marker.tryLock(0)) ids << id;
    }
    return ids;
}

inline bool send(QLocalSocket& peer, const Json& message) {
    const auto line = QByteArray::fromStdString(message.dump()) + '\n';
    if (line.size() > maxLine || peer.write(line) != line.size()) return false;
    return !peer.bytesToWrite() || peer.waitForBytesWritten(1000);
}

inline Json call(const QString& id, const Json& request, int timeoutMs, QLocalSocket* lease=nullptr) {
    const auto address = endpoint(id);
    if (address.isEmpty()) return {{"ok",false},{"code","invalid_workspace_id"}};
    QLocalSocket local;
    auto& socket=lease ? *lease : local;
    socket.setReadBufferSize(maxLine);
    socket.connectToServer(address);
    if (!socket.waitForConnected(500) || !send(socket, request))
        return {{"ok",false},{"code","workspace_unavailable"}};
    QDeadlineTimer limit(timeoutMs);
    while (!socket.canReadLine() && !limit.hasExpired() && socket.waitForReadyRead(int(limit.remainingTime()))) {}
    if (socket.canReadLine()) {
        auto reply = Json::parse(socket.readLine().toStdString(), nullptr, false);
        if (reply.is_object()) return reply;
    }
    return {{"ok",false},{"code","workspace_reply_missing"},
            {"nextAction","Check the workspace and managed projects before retrying. Do not repeat a pending import."}};
}

inline Json list() {
    auto rows = Json::array();
    for (const auto& id : windows()) {
        auto row = call(id, {{"action","status"}}, 750);
        if (row.value("ok",false)) rows.push_back(std::move(row));
    }
    return {{"ok",true},{"workspaces",std::move(rows)}};
}

// A connection is a single activity lease. A tool error or killed MCP process
// ends it too. Application work never depends on a display accepting a lease.
class Activity {
    std::vector<std::unique_ptr<QLocalSocket>> peers_;
    static bool timelineTool(const std::string& name, const Json& args) {
        // Preview/commit use their resolved batch below, including previewRef and planRef.
        if (name=="manduo_multicam" || name=="manduo_music" || name=="manduo_speech" ||
            name=="manduo_motion_project" || name=="manduo_sequence") {
            const auto action=args.value("action","");
            if (name=="manduo_motion_project") return action=="local.place" || action=="local.autoPlace";
            if (name=="manduo_sequence") return !action.empty() && action!="list";
            return action=="commit" || action=="preview" || (name=="manduo_multicam" && action=="switch");
        }
        return name=="manduo_undo" || name=="manduo_redo" || name=="manduo_revert_edit" ||
            name=="manduo_apply_cuts" || name=="manduo_patch_captions" || name=="manduo_set_speed_curve" ||
            name=="manduo_precision_edit" || name=="manduo_process_clip" || name=="manduo_add_transition" ||
            name=="manduo_duck_audio" || name=="manduo_attach_sfx" || name=="manduo_attach_music" ||
            name=="manduo_import_motion_card";
    }
    void begin(const application::Session& session, const std::string& target, void (*startQt)(), Json request) {
        request["path"]=pathToUtf8(session.root());
        request["projectId"]=session.projectId();
        const auto targets=target.empty()?windows():QStringList{QString::fromStdString(target)};
        if (!targets.isEmpty()) startQt();
        for (const auto& id : targets) {
            auto peer = std::make_unique<QLocalSocket>();
            peer->connectToServer(endpoint(id));
            if (peer->waitForConnected(150) && send(*peer,request))
                peers_.push_back(std::move(peer));
        }
    }
public:
    Activity(const application::Session* session, const std::string& name, const Json& args, void (*startQt)(), const std::string& target={}) {
        if (!session) return;
        std::string action;
        if (name == "manduo_shot_analysis_start" || name == "manduo_detect_cuts" ||
            name == "manduo_analyze_source_audio" || name == "manduo_transcribe_source")
            action = "analysis";
        else if (name == "manduo_import_asset" || name == "manduo_import_assets" ||
                 name == "manduo_import_canvas") action = "assets";
        else if (timelineTool(name,args)) {
            const auto sequence=args.value("sequenceId",session->boundSequenceId().value_or(""));
            begin(*session,target,startQt,{{"action","timeline"},{"sequenceId",sequence}});
            return;
        } else return;
        const auto total = args.contains("items") ? args.at("items").size() : 1u;
        begin(*session,target,startQt,{{"action",action},{"total",total}});
    }
    void timeline(const application::Session& session,const Json& batch,void (*startQt)()) {
        if (batch.value("projectId","")!=session.projectId()) return;
        begin(session,{},startQt,{{"action","timeline"},{"sequenceId",batch.at("sequenceId")}});
    }
    void report(const Json& message) {
        for (auto& peer : peers_)
            if (peer->state() == QLocalSocket::ConnectedState) send(*peer, message);
    }
    void imported(const std::string& id) {
        if (!peers_.empty()) report({{"asset",id}});
    }
    void canvas(const Json& snapshot) {
        if (peers_.empty() || !snapshot.contains("versions")) return;
        for (const auto& v : snapshot.at("versions")) {
            if (v.is_object()) imported(v.value("assetVersionId",v.value("id","")));
        }
    }
};
}
