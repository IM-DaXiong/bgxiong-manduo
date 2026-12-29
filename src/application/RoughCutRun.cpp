#include "application/RoughCutRun.h"
#include "project/Sqlite.h"
#include "project/Schema.h"
#include "common/PathUtf8.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <thread>
#include <random>
#include <stdexcept>

namespace manduo::application {
namespace {

void waitBarrier(const char* envName) {
    const char* path = std::getenv(envName);
    if (!path || !*path) return;
    for (int i = 0; i < 2000; ++i) {
        if (std::ifstream(path).good()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

using project::bindInt64;
using project::bindText;
using project::check;
using project::columnText;
using project::prepare;
using project::Transaction;

std::string nowIso() {
    using clock = std::chrono::system_clock;
    const auto t = clock::to_time_t(clock::now());
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

std::string newId(const char* prefix) {
    static thread_local std::mt19937_64 rng{std::random_device{}()};
    std::uniform_int_distribution<uint64_t> dist;
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(dist(rng)));
    return std::string(prefix) + hex;
}

nlohmann::json err(const std::string& code, const std::string& message) {
    return {{"ok", false}, {"error", {{"code", code}, {"message", message}}}};
}

}  // namespace

void ensureRoughCutSchema(sqlite3* db) {
    check(sqlite3_exec(db, project::kRoughCutSchemaSql, nullptr, nullptr, nullptr), db, "roughcut schema");
}

RoughCutRun::RoughCutRun(project::ProjectStore& store) : store_(store) {
    ensureRoughCutSchema(store_.raw());
}

bool RoughCutRun::isTerminal(const std::string& status) {
    return status == "stopped" || status == "completed" || status == "failed";
}

nlohmann::json RoughCutRun::toJson(const RoughCutRunSnapshot& snap) {
    nlohmann::json j = {{"runId", snap.runId},
                        {"projectId", snap.projectId},
                        {"sequenceId", snap.sequenceId},
                        {"status", snap.status},
                        {"revision", snap.revision},
                        {"eventCursor", snap.eventCursor},
                        {"skill",
                         {{"skillId", snap.skill.skillId},
                          {"version", snap.skill.version},
                          {"digest", snap.skill.digest}}}};
    if (snap.lastStepId) j["lastStepId"] = *snap.lastStepId;
    else j["lastStepId"] = nullptr;
    if (snap.hostTaskId) j["hostTaskId"] = *snap.hostTaskId;
    else j["hostTaskId"] = nullptr;
    if (snap.error) j["error"] = *snap.error;
    else j["error"] = nullptr;
    return j;
}

nlohmann::json RoughCutRun::toJson(const RoughCutEvent& ev) {
    nlohmann::json j = {{"runId", ev.runId},
                        {"projectId", ev.projectId},
                        {"sequenceId", ev.sequenceId},
                        {"eventSeq", ev.eventSeq},
                        {"phase", ev.phase},
                        {"target", ev.target.is_null() ? nullptr : ev.target}};
    if (ev.stepId) j["stepId"] = *ev.stepId;
    else j["stepId"] = nullptr;
    if (ev.revision) j["revision"] = *ev.revision;
    else j["revision"] = nullptr;
    if (ev.receiptId) j["receiptId"] = *ev.receiptId;
    else j["receiptId"] = nullptr;
    return j;
}

RoughCutRunSnapshot RoughCutRun::readRow(sqlite3_stmt* stmt) const {
    RoughCutRunSnapshot snap;
    snap.runId = columnText(stmt, 0);
    snap.projectId = columnText(stmt, 1);
    snap.sequenceId = columnText(stmt, 2);
    snap.status = columnText(stmt, 3);
    snap.revision = sqlite3_column_int64(stmt, 4);
    if (sqlite3_column_type(stmt, 5) != SQLITE_NULL) snap.lastStepId = columnText(stmt, 5);
    snap.eventCursor = sqlite3_column_int64(stmt, 6);
    snap.skill.skillId = columnText(stmt, 7);
    snap.skill.version = columnText(stmt, 8);
    snap.skill.digest = columnText(stmt, 9);
    if (sqlite3_column_type(stmt, 10) != SQLITE_NULL) snap.hostTaskId = columnText(stmt, 10);
    if (sqlite3_column_type(stmt, 11) != SQLITE_NULL) snap.error = columnText(stmt, 11);
    return snap;
}

std::optional<RoughCutRunSnapshot> RoughCutRun::load(const std::string& runId) const {
    auto stmt = prepare(store_.raw(),
                        "SELECT run_id,project_id,sequence_id,status,revision,last_step_id,event_cursor,"
                        "skill_id,skill_version,skill_digest,host_task_id,error FROM roughcut_run WHERE run_id=?");
    bindText(stmt.get(), 1, runId);
    const auto rc = sqlite3_step(stmt.get());
    if (rc == SQLITE_DONE) return std::nullopt;
    check(rc, store_.raw(), "load run");
    return readRow(stmt.get());
}

std::optional<RoughCutRunSnapshot> RoughCutRun::activeForSequence(const std::string& sequenceId) const {
    auto stmt = prepare(store_.raw(),
                        "SELECT run_id,project_id,sequence_id,status,revision,last_step_id,event_cursor,"
                        "skill_id,skill_version,skill_digest,host_task_id,error FROM roughcut_run "
                        "WHERE sequence_id=? AND status IN ('running','waiting','stopping') LIMIT 1");
    bindText(stmt.get(), 1, sequenceId);
    const auto rc = sqlite3_step(stmt.get());
    if (rc == SQLITE_DONE) return std::nullopt;
    check(rc, store_.raw(), "active run");
    return readRow(stmt.get());
}

std::string RoughCutRun::workspaceId(const std::string& runId) const {
    auto stmt=prepare(store_.raw(),"SELECT window_id FROM roughcut_workspace WHERE run_id=?");
    bindText(stmt.get(),1,runId);
    const auto rc=sqlite3_step(stmt.get());
    check(rc,store_.raw(),"read bound workspace");
    return rc==SQLITE_ROW ? columnText(stmt.get(),0) : std::string{};
}

bool RoughCutRun::confirmed(const std::string& runId) const {
    // Checking the subscription in the caller's transaction serializes close/switch against edits.
    auto stmt=prepare(store_.raw(),
        "SELECT w.project_path FROM roughcut_workspace w JOIN roughcut_run r ON r.run_id=w.run_id "
        "JOIN roughcut_subscription s ON s.run_id=w.run_id AND s.window_id=w.window_id "
        "AND s.sequence_id=r.sequence_id AND s.project_id=r.project_id "
        "WHERE w.run_id=? AND r.project_id=? AND julianday(s.updated_at) BETWEEN "
        "julianday('now','-3 seconds') AND julianday('now')");
    bindText(stmt.get(),1,runId);
    bindText(stmt.get(),2,store_.projectId());
    const auto rc=sqlite3_step(stmt.get());
    check(rc,store_.raw(),"confirm workspace");
    return rc==SQLITE_ROW && std::filesystem::canonical(store_.root())==pathFromUtf8(columnText(stmt.get(),0));
}

bool RoughCutRun::isWritable(const std::string& runId) const {
    auto snap = load(runId);
    return snap && (snap->status == "running" || snap->status == "waiting");
}

void RoughCutRun::requireWritable(const std::string& runId) const {
    if (!isWritable(runId)) throw std::runtime_error("roughcut_run_not_writable");
}

int64_t RoughCutRun::appendEvent(sqlite3* db, const RoughCutEvent& ev) {
    auto seq = prepare(db, "SELECT COALESCE(MAX(event_seq),0)+1 FROM roughcut_event WHERE run_id=?");
    bindText(seq.get(), 1, ev.runId);
    check(sqlite3_step(seq.get()), db, "next event");
    const auto eventSeq = sqlite3_column_int64(seq.get(), 0);
    auto ins = prepare(db,
                       "INSERT INTO roughcut_event(run_id,event_seq,step_id,phase,target,revision,receipt_id,created_at) "
                       "VALUES(?,?,?,?,?,?,?,?)");
    bindText(ins.get(), 1, ev.runId);
    bindInt64(ins.get(), 2, eventSeq);
    if (ev.stepId) bindText(ins.get(), 3, *ev.stepId);
    else sqlite3_bind_null(ins.get(), 3);
    bindText(ins.get(), 4, ev.phase);
    const auto target = ev.target.is_null() ? std::string{} : ev.target.dump();
    if (ev.target.is_null()) sqlite3_bind_null(ins.get(), 5);
    else bindText(ins.get(), 5, target);
    if (ev.revision) bindInt64(ins.get(), 6, *ev.revision);
    else sqlite3_bind_null(ins.get(), 6);
    if (ev.receiptId) bindText(ins.get(), 7, *ev.receiptId);
    else sqlite3_bind_null(ins.get(), 7);
    bindText(ins.get(), 8, nowIso());
    check(sqlite3_step(ins.get()), db, "insert event");
    auto upd = prepare(db, "UPDATE roughcut_run SET event_cursor=?, updated_at=? WHERE run_id=?");
    bindInt64(upd.get(), 1, eventSeq);
    bindText(upd.get(), 2, nowIso());
    bindText(upd.get(), 3, ev.runId);
    check(sqlite3_step(upd.get()), db, "update cursor");
    return eventSeq;
}

nlohmann::json RoughCutRun::start(const std::string& sequenceId, const RoughCutSkillRef& skill,
                                  const std::optional<std::string>& hostTaskId, const std::string& workspace) {
    if (skill.skillId.empty() || skill.version.empty() || skill.digest.empty()) {
        return err("invalid_skill", "skillId/version/digest are required");
    }
    if (sequenceId.empty()) return err("invalid_sequence", "sequenceId is required");
    // Ensure sequence exists.
    try {
        store_.loadSequence(sequenceId);
    } catch (const std::exception& ex) {
        return err("unknown_sequence", ex.what());
    }
    if (auto existing = activeForSequence(sequenceId)) {
        return err("run_conflict", "sequence already has writable run " + existing->runId);
    }
    Transaction tx(store_.raw());
    ensureRoughCutSchema(store_.raw());
    RoughCutRunSnapshot snap;
    snap.runId = newId("run-");
    snap.projectId = store_.projectId();
    snap.sequenceId = sequenceId;
    snap.status = "running";
    snap.revision = store_.currentRevision();
    snap.eventCursor = 0;
    snap.skill = skill;
    snap.hostTaskId = hostTaskId;
    auto ins = prepare(store_.raw(),
                       "INSERT INTO roughcut_run(run_id,project_id,sequence_id,status,revision,last_step_id,event_cursor,"
                       "skill_id,skill_version,skill_digest,host_task_id,error,created_at,updated_at) "
                       "VALUES(?,?,?,?,?,NULL,0,?,?,?,?,NULL,?,?)");
    bindText(ins.get(), 1, snap.runId);
    bindText(ins.get(), 2, snap.projectId);
    bindText(ins.get(), 3, snap.sequenceId);
    bindText(ins.get(), 4, snap.status);
    bindInt64(ins.get(), 5, snap.revision);
    bindText(ins.get(), 6, skill.skillId);
    bindText(ins.get(), 7, skill.version);
    bindText(ins.get(), 8, skill.digest);
    if (hostTaskId) bindText(ins.get(), 9, *hostTaskId);
    else sqlite3_bind_null(ins.get(), 9);
    const auto now = nowIso();
    bindText(ins.get(), 10, now);
    bindText(ins.get(), 11, now);
    const auto rc = sqlite3_step(ins.get());
    if (rc == SQLITE_CONSTRAINT) {
        return err("run_conflict", "sequence already has a writable roughcut run");
    }
    check(rc, store_.raw(), "insert run");
    if (!workspace.empty()) {
        auto bind = prepare(store_.raw(),"INSERT INTO roughcut_workspace(run_id,window_id,project_path) VALUES(?,?,?)");
        bindText(bind.get(),1,snap.runId);
        bindText(bind.get(),2,workspace);
        bindText(bind.get(),3,pathToUtf8(std::filesystem::canonical(store_.root())));
        check(sqlite3_step(bind.get()),store_.raw(),"bind workspace");
    }
    RoughCutEvent ev;
    ev.runId = snap.runId;
    ev.projectId = snap.projectId;
    ev.sequenceId = snap.sequenceId;
    ev.phase = "ready";
    ev.revision = snap.revision;
    snap.eventCursor = appendEvent(store_.raw(), ev);
    tx.commit();
    auto result=toJson(snap);
    if (!workspace.empty()) result["workspaceId"]=workspace;
    return {{"ok", true}, {"run", result}};
}

nlohmann::json RoughCutRun::status(const std::string& runId, int64_t afterEventSeq,
                                    int changeOffset, int changeLimit) const {
    if (afterEventSeq<0 || changeOffset<0 || changeLimit<0) return err("invalid_cursor","negative cursor");
    auto snap = load(runId);
    if (!snap) return err("unknown_run", "run not found");
    const auto workspace=workspaceId(runId);
    const bool attached=workspace.empty() || confirmed(runId);
    auto run=toJson(*snap);
    if (!workspace.empty()) run["workspaceId"]=workspace;
    auto cursor=afterEventSeq;
    nlohmann::json events = nlohmann::json::array();
    auto stmt = prepare(store_.raw(),
                        "SELECT event_seq,step_id,phase,target,revision,receipt_id FROM roughcut_event "
                        "WHERE run_id=? AND event_seq>? AND event_seq<=? ORDER BY event_seq LIMIT 64");
    bindText(stmt.get(), 1, runId);
    bindInt64(stmt.get(), 2, afterEventSeq);
    bindInt64(stmt.get(),3,snap->eventCursor);
    while (true) {
        const auto rc = sqlite3_step(stmt.get());
        if (rc == SQLITE_DONE) break;
        check(rc, store_.raw(), "list events");
        RoughCutEvent ev;
        ev.runId = snap->runId;
        ev.projectId = snap->projectId;
        ev.sequenceId = snap->sequenceId;
        ev.eventSeq = sqlite3_column_int64(stmt.get(), 0);
        if (sqlite3_column_type(stmt.get(), 1) != SQLITE_NULL) ev.stepId = columnText(stmt.get(), 1);
        ev.phase = columnText(stmt.get(), 2);
        if (sqlite3_column_type(stmt.get(), 3) != SQLITE_NULL) {
            ev.target = nlohmann::json::parse(columnText(stmt.get(), 3));
        }
        if (sqlite3_column_type(stmt.get(), 4) != SQLITE_NULL) ev.revision = sqlite3_column_int64(stmt.get(), 4);
        if (sqlite3_column_type(stmt.get(), 5) != SQLITE_NULL) ev.receiptId = columnText(stmt.get(), 5);
        // A committed event refers to the immutable receipt. Historical null targets
        // deliberately stay summaries; no changes are inferred from later snapshots.
        if (ev.phase=="committed" && ev.receiptId && ev.target.is_object()) {
            auto body=prepare(store_.raw(),"SELECT body FROM receipt WHERE receipt_id=? AND request_id=?");
            bindText(body.get(),1,*ev.receiptId);
            bindText(body.get(),2,ev.stepId.value_or(""));
            if (sqlite3_step(body.get())==SQLITE_ROW) {
                auto parsed=nlohmann::json::parse(columnText(body.get(),0));
                ev.target["changes"]=std::move(parsed.at("changes"));
            } else return err("missing_receipt","committed receipt unavailable");
        }
        if (ev.target.contains("changes") && ev.target.at("changes").is_array()) {
            auto& rows=ev.target.at("changes");
            const size_t count=rows.size(), start=std::min<size_t>(changeOffset,count);
            ev.target["changeCount"]=count;
            if (changeLimit>0 || start>0) {
                const size_t end=changeLimit>0 ? std::min(count,start+changeLimit) : count;
                ev.target["changeOffset"]=start;
                ev.target["hasMoreChanges"]=end<count;
                rows=nlohmann::json(rows.begin()+start,rows.begin()+end);
            }
        }
        cursor=ev.eventSeq;
        events.push_back(toJson(ev));
    }
    nlohmann::json lastObservation = nullptr;
    auto obs = prepare(store_.raw(),
                       "SELECT step_id,event_seq FROM roughcut_event WHERE run_id=? AND phase='observe' "
                       "ORDER BY event_seq DESC LIMIT 1");
    bindText(obs.get(), 1, runId);
    if (sqlite3_step(obs.get()) == SQLITE_ROW) {
        lastObservation = {{"stepId", columnText(obs.get(), 0)}, {"eventSeq", sqlite3_column_int64(obs.get(), 1)}};
    }
    nlohmann::json lastCommit = nullptr;
    auto committed = prepare(store_.raw(),
                             "SELECT step_id,revision,receipt_id,event_seq FROM roughcut_event WHERE run_id=? AND phase='committed' "
                             "ORDER BY event_seq DESC LIMIT 1");
    bindText(committed.get(), 1, runId);
    if (sqlite3_step(committed.get()) == SQLITE_ROW) {
        lastCommit = {{"requestId", columnText(committed.get(), 0)},
                      {"eventSeq",sqlite3_column_int64(committed.get(),3)},
                      {"revision", sqlite3_column_int64(committed.get(), 1)}};
        if (sqlite3_column_type(committed.get(), 2) != SQLITE_NULL) {
            const auto receiptId = columnText(committed.get(), 2);
            lastCommit["receiptId"] = receiptId;
            auto body = prepare(store_.raw(), "SELECT body FROM receipt WHERE receipt_id=?");
            bindText(body.get(), 1, receiptId);
            if (sqlite3_step(body.get()) == SQLITE_ROW) {
                const auto parsed = nlohmann::json::parse(columnText(body.get(), 0), nullptr, false);
                if (!parsed.is_discarded() && parsed.contains("undoToken")) lastCommit["undoToken"] = parsed["undoToken"];
            }
        }
    }
    const bool humanEdit = (snap->status == "running" || snap->status == "waiting") &&
                           store_.currentRevision() != snap->revision;
    const bool canContinue = attached && (snap->status == "running" || snap->status == "waiting") && !humanEdit;
    nlohmann::json subscriptions = nlohmann::json::array();
    auto sub = prepare(store_.raw(),
                       "SELECT window_id,sequence_id,run_id,updated_at FROM roughcut_subscription WHERE project_id=?");
    bindText(sub.get(), 1, snap->projectId);
    while (sqlite3_step(sub.get()) == SQLITE_ROW) {
        subscriptions.push_back({{"windowId", columnText(sub.get(), 0)},
                                 {"sequenceId", columnText(sub.get(), 1)},
                                 {"runId", columnText(sub.get(), 2)},
                                 {"updatedAt", columnText(sub.get(), 3)}});
    }
    nlohmann::json live = nlohmann::json::array();
    const auto cutoff = std::chrono::system_clock::now() - std::chrono::seconds(30);
    const auto cutoffTime = std::chrono::system_clock::to_time_t(cutoff);
    std::tm cutoffTm{};
#if defined(_WIN32)
    gmtime_s(&cutoffTm, &cutoffTime);
#else
    gmtime_r(&cutoffTime, &cutoffTm);
#endif
    char cutoffBuf[32];
    std::strftime(cutoffBuf, sizeof(cutoffBuf), "%Y-%m-%dT%H:%M:%SZ", &cutoffTm);
    for (const auto& row : subscriptions) {
        if (row.at("runId")==runId && row.at("sequenceId")==snap->sequenceId && attached &&
            (workspace.empty() || row.at("windowId")==workspace) &&
            row.value("updatedAt", "") >= std::string(cutoffBuf)) live.push_back(row);
    }
    const auto visibility = live.empty() ? "unknown" : "live";
    return {{"ok", true},
            {"run", run},
            {"events", std::move(events)},
            {"nextEventSeq",cursor},
            {"hasMore",cursor<snap->eventCursor},
            {"lastObservation", lastObservation},
            {"lastCommit", lastCommit},
            {"canContinue", canContinue},
            {"humanEditSuperseded", humanEdit},
            {"resume", snap->status == "stopped" ? nlohmann::json("start_new_run") : nlohmann::json(nullptr)},
            {"subscriptions", live},
            {"visibility", visibility},
            {"headlessOk", workspace.empty()},
            {"recovery", !attached ? nlohmann::json("Confirm the original editor and project before continuing.") : live.empty() ? nlohmann::json("Open the project window to follow this run. Stdio without a window stays available.")
                                      : nlohmann::json(nullptr)}};
}

nlohmann::json RoughCutRun::preview(const std::string& runId, const std::string& requestId,
                                    int64_t revision, const nlohmann::json& changes, bool ok) {
    Transaction tx(store_.raw());
    auto snap=load(runId);
    if (!snap || isTerminal(snap->status) || snap->status=="stopping")
        return err("run_not_writable","preview requires a writable run");
    if (!workspaceId(runId).empty() && !confirmed(runId))
        return err("workspace_changed","confirm the original workspace");
    const bool conflict=ok && (revision!=store_.currentRevision() || revision!=snap->revision);
    RoughCutEvent ev;
    ev.runId=runId;
    ev.stepId=requestId;
    ev.phase="preview";
    ev.revision=revision;
    ev.target={{"requestId",requestId},{"ok",ok && !conflict},
               {"changes",ok && !conflict ? changes : nlohmann::json::array()}};
    const auto seq=appendEvent(store_.raw(),ev);
    tx.commit();
    if (conflict) return err("revision_conflict","read the latest revision before previewing");
    return {{"ok",true},{"eventSeq",seq}};
}

namespace {
bool validObservation(const nlohmann::json& obs, project::ProjectStore& store) {
    if (!obs.is_object() || obs.dump().size()>4096 ||
        obs.size()!=obs.count("note")+obs.count("target") || obs.empty()) return false;
    if (obs.contains("note") && (!obs.at("note").is_string() ||
        obs.at("note").get_ref<const std::string&>().size()>1024)) return false;
    if (!obs.contains("target")) return true;
    const auto& t=obs.at("target");
    if (!t.is_object() || t.size()!=4 || !t.contains("assetVersionId") || !t.at("assetVersionId").is_string() ||
        !t.contains("action") || (t.at("action")!="select" && t.at("action")!="inspect" && t.at("action")!="analyze"))
        return false;
    auto asset=store.getAsset(t.at("assetVersionId").get<Id>());
    if (!asset || asset->timeBase.num<=0 || asset->timeBase.den<=0 || asset->durationTicks<=0) return false;
    // Compare in the receiving time base, rounding DOWN. A 1/25 s selection on a
    // 1/12800 s stream is valid; rounding to the nearest project frame could
    // instead admit a selection extending one tick beyond the stream.
    auto floorTicks=[](int64_t ticks,Rational from,Rational to) {
        const auto a=std::gcd(from.num,to.num), b=std::gcd(from.den,to.den);
        const auto num=mulDivChecked(from.num/a,to.den/b,1,false);
        const auto den=mulDivChecked(from.den/b,to.num/a,1,false);
        return mulDivChecked(ticks,num,den,false);
    };
    std::optional<SourceTime> previous;
    for (const auto* field : {"sourceStart","sourceEnd"}) {
        if (!t.contains(field)) return false;
        const auto& point=t.at(field);
        if (!point.is_object() || point.size()!=2 || !point.contains("pts") ||
            !point.at("pts").is_number_integer() || !point.contains("timeBase")) return false;
        const auto pts=point.at("pts").get<int64_t>();
        const auto& base=point.at("timeBase");
        if (pts<0 || !base.is_object() || base.size()!=2) return false;
        for (const auto* unit : {"num","den"})
            if (!base.contains(unit) || !base.at(unit).is_number_integer() || base.at(unit).get<int64_t>()<=0)
                return false;
        const auto tb=rationalFromJson(base);
        try {
            if (pts>floorTicks(asset->durationTicks,asset->timeBase,tb)) return false;
            if (previous && pts<=floorTicks(previous->pts,previous->timeBase,tb)) return false;
        } catch (const std::overflow_error&) {
            return false;
        }
        previous=SourceTime{pts,tb};
    }
    return true;
}
}

nlohmann::json RoughCutRun::observe(const std::string& runId, const nlohmann::json& observation) {
    if (!load(runId)) return err("unknown_run", "run not found");
    Transaction tx(store_.raw());
    auto snap = load(runId);
    if (!snap) return err("unknown_run", "run not found");
    if (isTerminal(snap->status)) return err("run_terminal", "run is " + snap->status);
    if (snap->status == "stopping") return err("run_stopping", "run is stopping");
    if (!workspaceId(runId).empty()) {
        if (!confirmed(runId)) return err("workspace_changed","confirm the original workspace");
        if (!validObservation(observation,store_)) return err("invalid_observation","pass a short note or a verified source range");
    }
    const auto stepId = newId("step-");
    auto ins = prepare(store_.raw(),
                       "INSERT INTO roughcut_step(step_id,run_id,kind,request_id,body,created_at) VALUES(?,?,?,?,?,?)");
    bindText(ins.get(), 1, stepId);
    bindText(ins.get(), 2, runId);
    bindText(ins.get(), 3, "observe");
    sqlite3_bind_null(ins.get(), 4);
    bindText(ins.get(), 5, observation.dump());
    bindText(ins.get(), 6, nowIso());
    check(sqlite3_step(ins.get()), store_.raw(), "insert step");
    auto upd = prepare(store_.raw(), "UPDATE roughcut_run SET last_step_id=?, updated_at=? WHERE run_id=?");
    bindText(upd.get(), 1, stepId);
    bindText(upd.get(), 2, nowIso());
    bindText(upd.get(), 3, runId);
    check(sqlite3_step(upd.get()), store_.raw(), "update step");
    RoughCutEvent ev;
    ev.runId = runId;
    ev.projectId = snap->projectId;
    ev.sequenceId = snap->sequenceId;
    ev.stepId = stepId;
    ev.phase = "observe";
    ev.target = observation;
    ev.revision = snap->revision;  // observation does not bump revision
    const auto seq = appendEvent(store_.raw(), ev);
    tx.commit();
    snap = load(runId);
    return {{"ok", true},
            {"stepId", stepId},
            {"eventSeq", seq},
            {"revision", snap->revision},
            {"run", toJson(*snap)}};
}

nlohmann::json RoughCutRun::stop(const std::string& runId) {
    auto snap = load(runId);
    if (!snap) return err("unknown_run", "run not found");
    if (isTerminal(snap->status)) {
        // Idempotent: same terminal snapshot.
        return {{"ok", true}, {"run", toJson(*snap)}, {"idempotent", true}};
    }
    waitBarrier("MANDUO_ROUGHCUT_STOP_BARRIER");
    Transaction tx(store_.raw());
    snap=load(runId);
    if (snap && isTerminal(snap->status)) return {{"ok",true},{"run",toJson(*snap)},{"idempotent",true}};
    auto mark = prepare(store_.raw(), "UPDATE roughcut_run SET status='stopping', updated_at=? WHERE run_id=? AND status IN ('running','waiting')");
    bindText(mark.get(), 1, nowIso());
    bindText(mark.get(), 2, runId);
    check(sqlite3_step(mark.get()), store_.raw(), "mark stopping");
    RoughCutEvent stopping;
    stopping.runId = runId;
    stopping.projectId = snap->projectId;
    stopping.sequenceId = snap->sequenceId;
    stopping.phase = "stopping";
    stopping.revision = store_.currentRevision();
    appendEvent(store_.raw(), stopping);
    auto done = prepare(store_.raw(), "UPDATE roughcut_run SET status='stopped', revision=?, updated_at=? WHERE run_id=?");
    bindInt64(done.get(), 1, store_.currentRevision());
    bindText(done.get(), 2, nowIso());
    bindText(done.get(), 3, runId);
    check(sqlite3_step(done.get()), store_.raw(), "mark stopped");
    RoughCutEvent stopped = stopping;
    stopped.phase = "stopped";
    appendEvent(store_.raw(), stopped);
    tx.commit();
    snap = load(runId);
    return {{"ok", true}, {"run", toJson(*snap)}};
}

nlohmann::json RoughCutRun::finish(const std::string& runId, bool failed, const std::string& error) {
    auto snap = load(runId);
    if (!snap) return err("unknown_run", "run not found");
    if (isTerminal(snap->status)) {
        return {{"ok", true}, {"run", toJson(*snap)}, {"idempotent", true}};
    }
    const auto status = failed ? "failed" : "completed";
    const auto phase = status;
    Transaction tx(store_.raw());
    snap=load(runId);
    if (!snap) return err("unknown_run","run not found");
    if (isTerminal(snap->status)) return {{"ok",true},{"run",toJson(*snap)},{"idempotent",true}};
    if (!failed && !workspaceId(runId).empty() && snap->revision!=store_.currentRevision())
        return err("revision_conflict","project changed before completion");
    if(!failed) {
        auto pending=prepare(store_.raw(),"SELECT cue_id FROM roughcut_audio_link WHERE run_id=? AND origin!='legacy' "
            "AND state!='batch' GROUP BY cue_id,kind HAVING max(state IN ('intent','prepared','accepted')) "
            "OR max(selection IS NOT NULL AND placement IS NOT NULL AND state='committed')=0 LIMIT 1");
        bindText(pending.get(),1,runId);
        if(sqlite3_step(pending.get())==SQLITE_ROW)return err("audio_incomplete","Review and place every pending audio cue first");
        auto placed=prepare(store_.raw(),"SELECT placement FROM roughcut_audio_link WHERE run_id=? AND origin!='legacy' "
            "AND selection IS NOT NULL AND state='committed'");
        bindText(placed.get(),1,runId);
        const auto sequence=store_.loadSequence(snap->sequenceId);
        while(sqlite3_step(placed.get())==SQLITE_ROW) {
            const auto receipt=nlohmann::json::parse(columnText(placed.get(),0));
            const auto* clip=findClip(sequence,receipt.at("clipId").get<std::string>());
            const auto* track=findTrack(sequence,receipt.at("trackId").get<std::string>());
            if(!track || track->muted || !clip || !clip->enabled || clip->audio.muted || clip->trackId!=track->trackId ||
               clip->assetVersionId!=receipt.at("assetVersionId").get<std::string>() ||
               clip->timeline.begin!=receipt.at("begin").get<int64_t>() || clip->timeline.end!=receipt.at("end").get<int64_t>())return err("audio_placement_changed","Verify audio placements before finishing");
        }
    }
    auto upd = prepare(store_.raw(),
                       "UPDATE roughcut_run SET status=?, revision=?, error=?, updated_at=? WHERE run_id=? "
                       "AND status IN ('running','waiting','stopping')");
    bindText(upd.get(), 1, status);
    bindInt64(upd.get(), 2, store_.currentRevision());
    if (failed && !error.empty()) bindText(upd.get(), 3, error);
    else sqlite3_bind_null(upd.get(), 3);
    bindText(upd.get(), 4, nowIso());
    bindText(upd.get(), 5, runId);
    check(sqlite3_step(upd.get()), store_.raw(), "finish run");
    RoughCutEvent ev;
    ev.runId = runId;
    ev.projectId = snap->projectId;
    ev.sequenceId = snap->sequenceId;
    ev.phase = phase;
    ev.revision = store_.currentRevision();
    appendEvent(store_.raw(), ev);
    tx.commit();
    snap = load(runId);
    return {{"ok", true}, {"run", toJson(*snap)}};
}

void RoughCutRun::touchSubscription(const std::string& windowId, const std::string& runId) {
    auto snap = load(runId);
    if (!snap || windowId.empty()) return;
    const auto workspace=workspaceId(runId);
    if (!workspace.empty() && workspace!=windowId) return;
    auto stmt = prepare(store_.raw(),
                        "INSERT INTO roughcut_subscription(window_id,project_id,sequence_id,run_id,updated_at) "
                        "VALUES(?,?,?,?,?) ON CONFLICT(window_id) DO UPDATE SET "
                        "project_id=excluded.project_id, sequence_id=excluded.sequence_id, "
                        "run_id=excluded.run_id, updated_at=excluded.updated_at");
    bindText(stmt.get(), 1, windowId);
    bindText(stmt.get(), 2, snap->projectId);
    bindText(stmt.get(), 3, snap->sequenceId);
    bindText(stmt.get(), 4, snap->runId);
    bindText(stmt.get(), 5, nowIso());
    check(sqlite3_step(stmt.get()), store_.raw(), "touch subscription");
}

void RoughCutRun::clearSubscription(const std::string& windowId) {
    if (windowId.empty()) return;
    auto stmt = prepare(store_.raw(), "DELETE FROM roughcut_subscription WHERE window_id=?");
    bindText(stmt.get(), 1, windowId);
    check(sqlite3_step(stmt.get()), store_.raw(), "clear subscription");
}

nlohmann::json RoughCutRun::audioPage(const std::string& runId,int offset,int limit) const {
    using J=nlohmann::json;
    auto db=store_.raw();
    auto q=prepare(db,"SELECT cue_id,kind,attempt_id,request_key,host_task_id,change_set_id,plan_ref,state,"
        "outputs,choice_revision,selection,placement,origin,updated_at FROM roughcut_audio_link WHERE run_id=? "
        "ORDER BY rowid LIMIT ? OFFSET ?");
    bindText(q.get(),1,runId);
    bindInt64(q.get(),2,limit+1);
    bindInt64(q.get(),3,offset);
    J result={{"items",J::array()},{"nextOffset",nullptr}};
    while(true) {
        const auto rc=sqlite3_step(q.get());
        check(rc,db,"read audio links");
        if(rc==SQLITE_DONE) break;
        if(result["items"].size()>=static_cast<size_t>(limit)) {result["nextOffset"]=offset+limit;break;}
        J item;
        int i=0;
        for(const char* key:{"cueId","kind","attemptId","requestKey","taskId","changeSetId","planRef","state",
                            "outputs","choiceRevision","selection","placement","origin","updatedAt"}) {
            if(sqlite3_column_type(q.get(),i)!=SQLITE_NULL) {
                if(i==9) item[key]=sqlite3_column_int64(q.get(),i);
                else if(i==8 || i==10 || i==11) item[key]=J::parse(columnText(q.get(),i));
                else item[key]=columnText(q.get(),i);
            }
            ++i;
        }
        result["items"].push_back(item);
    }
    return result;
}

}  // namespace manduo::application
