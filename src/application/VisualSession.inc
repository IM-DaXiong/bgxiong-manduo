// Included in ToolCatalog's private namespace. No IPC while a write transaction is held.
using Runs = manduo::application::RoughCutRun;
using SkillRef = manduo::application::RoughCutSkillRef;

SkillRef directoryIdentity(bool automatic) {
    return {automatic ? "manduo.directory.batch" : "manduo.directory", guideVersion,
            "sha256:" + manduo::project::sha256Bytes(connectionGuide)};
}

Json confirmRun(ServerState& state, const std::string& id, bool waitForCommit,bool includePreview=false) {
    auto& session=*state.session;
    Runs runs(session.store());
    auto window=runs.workspaceId(id);
    if (window.empty()) {
        if (!state.workspaceId.empty()) throw std::runtime_error("workspace_binding_required");
        return nullptr;
    }
#ifdef MANDUO_CAPTIONS
    if (!state.workspaceId.empty() && state.workspaceId!=window) throw std::runtime_error("workspace_conflict");
    auto snap=runs.load(id);
    if (!snap || !runs.isWritable(id)) throw std::runtime_error("run_not_writable");
    ensureGui();
    int64_t after=0;
    if (includePreview) after=snap->eventCursor;
    else if (waitForCommit) {
        const auto last=runs.status(id,snap->eventCursor).at("lastCommit");
        if (last.is_object()) after=last.at("eventSeq").get<int64_t>();
    }
    const Json request={{"action","confirmRun"},{"path",manduo::pathToUtf8(session.root())},
        {"projectId",session.projectId()},{"sequenceId",snap->sequenceId},{"runId",id},
        {"importId",state.importId},{"automatic",state.automaticRun==id}};
    QDeadlineTimer deadline(60000);
    int64_t shown=-1;
    int pooled=-1;
    do {
        auto reply=manduo::workspace::call(QString::fromStdString(window),request,2500);
        if (!reply.value("ok",false)) throw std::runtime_error(reply.value("code","workspace_unavailable"));
        if (reply.value("runId","")!=id || reply.value("workspaceId","")!=window ||
            reply.value("sequenceId","")!=snap->sequenceId || reply.value("projectId","")!=session.projectId())
            throw std::runtime_error("workspace_binding_refused");
        const auto cursor=reply.value("presentedCursor",int64_t{});
        const auto count=reply.value("poolCompleted",0);
        if (cursor>=after) return reply;
        if (cursor>shown || count>pooled) {
            deadline.setRemainingTime(60000);
            shown=cursor;
            pooled=count;
        }
        if (state.cancelled.load() || !runs.isWritable(id)) throw std::runtime_error("run_not_writable");
        // Back off between checks. Only the editor's explicit cursor releases the next write.
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
    } while (!deadline.hasExpired());
    throw std::runtime_error("presentation_timeout");
#else
    throw std::runtime_error("workspace_unavailable");
#endif
}

Json startSessionRun(ServerState& state,const Json& args,const SkillRef& skill,
                     const std::optional<std::string>& host,bool automatic) {
    auto& session=*state.session;
    Runs runs(session.store());
    const auto seq=args.at("sequenceId").get<std::string>();
    const auto window=args.value("workspaceId",state.workspaceId);
    const auto key=args.value("importId",state.importId);
    if ((!state.workspaceId.empty() && window!=state.workspaceId) ||
        (!state.importId.empty() && key!=state.importId) || (window.empty() && (!key.empty() || args.contains("workspaceId"))))
        throw std::runtime_error("workspace_conflict");
    if (session.boundRunId() && runs.isWritable(*session.boundRunId()))
        return {{"ok",false},{"code","run_conflict"}};
    auto started=runs.start(seq,skill,host,window);
    if (!started.value("ok",false)) return started;
    const auto id=started.at("run").at("runId").get<std::string>();
    if (!window.empty()) {
        auto previous=state.importId;
        state.importId=key;
        if (automatic) state.automaticRun=id;
        try {
            auto confirmed=confirmRun(state,id,false);
            started["workspaceId"]=window;
            started["presentedCursor"]=confirmed.at("presentedCursor");
            started["nextAction"]="Observe actual source ranges. Preview and commit each independent edit, using the returned revision.";
            state.workspaceId=window;
        } catch (...) {
            state.importId=previous;
            state.automaticRun.clear();
            runs.stop(id);
            throw;
        }
    }
    session.bindRun(seq,id);
    return started;
}

// A lost commit reply must reach ProjectStore's payload comparison even after run_finish.
bool replayRequest(Session& session, Json& batch) {
    using namespace manduo::project;
    auto stmt=prepare(session.store().raw(),"SELECT payload FROM edit_batch WHERE request_id=? AND status='committed'");
    bindText(stmt.get(),1,batch.at("requestId").get<std::string>());
    if (sqlite3_step(stmt.get())!=SQLITE_ROW) return false;
    auto saved=Json::parse(columnText(stmt.get(),0));
    if (!batch.contains("runId") && saved.contains("runId")) {
        auto run=Runs(session.store()).load(saved.at("runId").get<std::string>());
        if (run && run->skill.skillId=="manduo.directory.batch") batch["runId"]=run->runId;
    }
    return true;
}

void prepareVisualEdit(ServerState& state,Json& batch,bool commit) {
    auto& session=*state.session;
    const auto seq=batch.at("sequenceId").get<std::string>();
    if (commit && replayRequest(session,batch)) return;
    Runs runs(session.store());
    auto id=batch.value("runId","");
    if (id.empty() && !state.automaticRun.empty()) id=state.automaticRun;
    if (id.empty() && !state.workspaceId.empty() && !session.boundRunId()) {
        auto started=startSessionRun(state,{{"sequenceId",seq}},directoryIdentity(true),std::nullopt,true);
        if (!started.value("ok",false)) throw std::runtime_error(started.value("code","run_conflict"));
        id=state.automaticRun;
    }
    if (id.empty()) {
        auto active=runs.activeForSequence(seq);
        if (active && !runs.workspaceId(active->runId).empty()) throw std::runtime_error("managed_write_refused");
        return;
    }
    if (session.boundRunId() && *session.boundRunId()!=id) throw std::runtime_error("managed_write_refused");
    if (!runs.workspaceId(id).empty()) {
        auto snap=runs.load(id);
        if (!snap || seq!=snap->sequenceId || batch.at("projectId")!=session.projectId())
            throw std::runtime_error("workspace_conflict");
        confirmRun(state,id,true,commit);
        session.bindRun(seq,id);
    } else if (!state.workspaceId.empty()) throw std::runtime_error("workspace_binding_required");
    batch["runId"]=id;
}
