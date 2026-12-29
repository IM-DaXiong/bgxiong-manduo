#pragma once
#include "application/Session.h"
#include "application/RoughCutRun.h"
#include "project/Sqlite.h"
#include <atomic>
#include <nlohmann/json.hpp>

class QTemporaryFile;
namespace manduo::application::audio {
using J=nlohmann::json;
inline J fail(const std::string& code) {return {{"ok",false},{"code",code},{"timelineChanged",false}};}
struct Scope {
    Session& session;
    project::ProjectStore& store;
    sqlite3* db;
    RoughCutRun runs;
    std::string kind,run,seq,cue,attempt;
    Scope(Session&,const J&,bool music);
    bool live() const;
    bool managed() const {return !run.empty();}
    void bind(sqlite3_stmt*) const;
    J link() const;
    J candidates() const;
    int64_t revision() const;
    J begin(const std::string& key,const std::string& digest,const std::string& origin);
    bool record(const std::string& state,const std::string& task={},const std::string& change={},const std::string& plan={});
    J refuse(J response);
    J capture(const J& response);
    J adoptPlan(const std::string& key,const J& ref);
    bool selected(const J& ref,int64_t revision) const;
};
J readArtifact(Scope&,const J& args,const J& ref,QTemporaryFile&,const std::atomic<bool>&);
J call(const std::string& method,const J& params,bool raw=false,bool music=false);
bool refusedBeforeDispatch(const J& result);
J schema(bool music);
J bridge(Session&,const J&,const std::atomic<bool>& cancel,bool music);
J refOf(const J& args,bool music);
J place(Scope&,const J& args,const J& ref,const std::atomic<bool>&);
bool automaticSpeech(const Scope&,const J& params);
J selectSpeech(Scope&,J& params,const std::string& action,const std::atomic<bool>& cancel);
J submitMusic(Scope&,J params,const std::string& key,bool preflight,const std::atomic<bool>& cancel);
J recoverMusic(Scope&,const std::string& change);
J cancelRun(project::ProjectStore&,const std::string& run);
}
