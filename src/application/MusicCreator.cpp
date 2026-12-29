#include "MusicCreator.h"
#include "common/PathUtf8.h"

namespace manduo::application::audio {
namespace {
J accept(Scope& scope,J result,const std::string& change) {
    const auto path=J::json_pointer("/data/receipt/resultByActionId/music/jobId");
    if(!result.contains(path) || !result.at(path).is_string()) {
        result["changeSetId"]=change;
        if(result.value("ok",false)) {
            result["ok"]=false;
            result["code"]="audio_submission_unknown";
        }
        return result;
    }
    const auto id=result.at(path).get<std::string>();
    if(!scope.record("accepted",id,change)) return fail("audio_submission_unknown");
    return {{"ok",true},{"data",{{"taskId",id},{"jobId",id},{"changeSetId",change}}}};
}
}
J recoverMusic(Scope& scope,const std::string& change) {
    return accept(scope,call("change.status",{{"changeSetId",change}},false,true),change);
}
J submitMusic(Scope& scope,J p,const std::string& key,bool preflight) {
    for(auto& [name,v]:p.items())
        if(name!="selection" && name!="input" && name!="sources") return fail("invalid_music_parameter");
    p["admission"]="queue";
    if(!key.empty()) p["requestKey"]=key;
    if(scope.managed()) {
        p["manduoProjectPath"]=pathToUtf8(std::filesystem::canonical(scope.store.root()));
        p["manduoProjectId"]=scope.store.projectId();
        p["manduoSequenceId"]=scope.seq;
        p["manduoRunId"]=scope.run;
    }
    if(preflight) return call("music.preflight",p,false,true);
    p["type"]="music.generate";
    p["actionId"]="music";
    const J context={{"schemaVersion",4},{"mode","execute"},{"hostIdempotencyKey",key}};
    auto prepared=call("audio.change.prepare",{{"actions",J::array({p})},{"callContext",context}},false,true);
    if(!prepared.value("ok",false)) return prepared;
    if(!prepared.at("data").value("readyToApply",true))return fail("music_prepare_blocked");
    auto change=prepared.at("data").at("changeSetId").get<std::string>();
    if(change.empty() || !scope.record("prepared","",change)) return fail("audio_submission_unknown");
    if(!scope.live()) return fail("managed_write_refused");
    J applyContext=context;
    applyContext["hostIdempotencyKey"]="apply:"+key;
    return accept(scope,call("change.apply",{{"changeSetId",change},{"callContext",applyContext}},false,true),change);
}
}
