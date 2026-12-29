#include "MusicCreator.h"
#include <algorithm>
#include <set>
#include <stdexcept>
#include <vector>
#include "common/PathUtf8.h"

namespace manduo::application::audio {
namespace {
// Standard generation does not expose quality controls. Resolve a verified
// sibling from the same installed model, never fabricate an operation or digest.
bool nativeGenerator(const J& s) {
    return s.contains("operationId") && s.at("operationId").is_string() &&
        s.at("operationId").get_ref<const std::string&>().starts_with("local.music.acestep/music.generate.");
}

bool managedGeneration(const Scope& scope,const J& s) {
    return scope.managed() && s.value("pluginId",J())=="local.music.acestep" &&
        s.value("capabilityKey",J())=="music.generate" &&
        (nativeGenerator(s) || s.value("operationId",J())=="std/music.generate");
}

bool automaticPlanner(const J& p) {
    const auto& input=p.at("input");
    if(!input.contains("quality"))return true;
    const auto& q=input.at("quality");
    return q.is_object() && !q.contains("plannerModel") && (!q.contains("planning") || q.at("planning")==true);
}

bool nextPage(J& args,const J& data,std::set<std::string>& seen) {
    if(!data.contains("nextCursor") || data.at("nextCursor").is_null())return false;
    const auto token=data.at("nextCursor").get<std::string>();
    if(token.empty() || !seen.insert(token).second)throw std::runtime_error("invalid music cursor");
    args["cursor"]=token;
    return true;
}

J resolveOperation(J& selection,std::vector<J>& local,const std::atomic<bool>& cancel) try {
    if(nativeGenerator(selection))return nullptr;
    const bool choose=selection.is_null();
    J args={{"limit",100},{"localOnly",true}},candidate;
    bool matched=false;
    std::set<std::string> seen;
    do {
        if(cancel)return fail("cancelled");
        auto reply=call("music.models.list",args,false,true);
        if(!reply.value("ok",false))return reply;
        const auto& data=reply.at("data");
        for(const auto& row:data.at("items")) {
            const auto& s=row.at("selection");
            if(choose) {
                if(nativeGenerator(s) && s.at("pluginId")=="local.music.acestep" &&
                   s.at("capabilityKey")=="music.generate" && row.value("billingClass",J())=="localFree" &&
                   row.value("ready",J())==true && row.value("authorized",J())==true &&
                   row.value("resourcesVerified",J())==true && row.value("packageInstalled",J())==true)
                    local.push_back(s);
                continue;
            }
            if(s==selection)matched=true;
            if(!nativeGenerator(s) || s.at("pluginId")!=selection.at("pluginId") ||
               s.at("version")!=selection.at("version") || s.at("modelId")!=selection.at("modelId") ||
               s.at("capabilityKey")!=selection.at("capabilityKey"))continue;
            if(!candidate.is_null() && s!=candidate)return fail("music_operation_ambiguous");
            candidate=s;
        }
        if(!nextPage(args,data,seen)) {
            if(data.value("hasMore",false))return fail("music_host_invalid_reply");
            break;
        }
    } while(true);
    if(choose)return local.empty()?fail("music_local_model_unavailable"):J(nullptr);
    if(!matched || candidate.is_null())return fail("music_operation_unavailable");
    selection=std::move(candidate);
    return nullptr;
} catch(const std::exception&) {return fail("music_host_invalid_reply");}

J plannerChoices(const J& selection,J& choices,const std::atomic<bool>& cancel) {
    J args={{"selection",selection}};
    std::set<std::string> seen;
    std::string body;
    J spec;
    for(;;) {
        if(cancel)return fail("cancelled");
        auto reply=call("music.model.describe",args,false,true);
        if(!reply.value("ok",false))return reply;
        auto& data=reply.at("data");
        if(data.at("selection")!=selection)return fail("music_selection_changed");
        if(data.contains("inputSchema")) {
            if(!body.empty() || nextPage(args,data,seen))return fail("music_host_invalid_reply");
            spec=std::move(data);
            break;
        }
        body+=data.at("schemaJsonPart").get<std::string>();
        if(!nextPage(args,data,seen)) {
            spec=J::parse(body);
            break;
        }
    }
    const auto& fields=spec.at(J::json_pointer("/inputSchema/properties/quality/properties"));
    if(!fields.contains("planning"))return fail("music_planner_unsupported");
    choices=fields.at("plannerModel").at("enum");
    if(!choices.is_array() || choices.empty())return fail("music_planner_unavailable");
    const auto preferred=std::find(choices.begin(),choices.end(),"acestep-5Hz-lm-0.6B");
    if(preferred!=choices.end())std::rotate(choices.begin(),preferred,preferred+1);
    return nullptr;
}

// Read-only. The host checks the installed receipt and runtime for this exact
// request. Only a missing planner permits probing another declared model.
J planMusic(Scope& scope,J& p,const std::atomic<bool>& cancel) try {
    J choices;
    auto error=plannerChoices(p.at("selection"),choices,cancel);
    if(!error.is_null())return error;
    auto& quality=p.at("input")["quality"];
    quality["planning"]=true;
    J reply;
    for(const auto& planner:choices) {
        if(!planner.is_string() || planner=="")return fail("music_planner_invalid");
        if(cancel || !scope.live())return fail("managed_write_refused");
        quality["plannerModel"]=planner;
        reply=call("music.preflight",p,false,true);
        if(!reply.value("ok",false))return reply;
        auto& data=reply.at("data");
        const auto& blockers=data.at("blockers");
        if(data.at("selection")!=p.at("selection") || data.at("plannerModel")!=planner ||
           data.at("authorized")!=true || data.at("billingClass")!="localFree" ||
           !blockers.is_array() || !data.at("ready").is_boolean())return fail("music_host_invalid_reply");
        if(data.at("ready")==true) {
            if(!blockers.empty() || data.at("resourcesVerified")!=true || data.at("requestChecked")!=true)return fail("music_host_invalid_reply");
            return reply;
        }
        if(blockers.empty() || !std::all_of(blockers.begin(),blockers.end(),[](const J& b) {
            return b.value("code","")=="MUSIC_RUNTIME_UNAVAILABLE" &&
                   b.value("field","")=="input.quality.plannerModel";
        }))return reply;
    }
    reply["data"]["plannerUnavailable"]=true;
    return reply;
} catch(const std::exception&) {return fail("music_host_invalid_reply");}

// An installed adaptation can belong to just one of the installed models.
// Only an explicit adaptation mismatch permits trying another operation.
// Probe from the original input each time, before preparing any write.
J chooseMusic(Scope& scope,J& p,const std::vector<J>& local,bool automatic,const std::atomic<bool>& cancel) try {
    J checked;
    for(const auto& selection:local) {
        if(cancel || !scope.live())return fail("managed_write_refused");
        auto trial=p;
        trial["selection"]=selection;
        checked=automatic?planMusic(scope,trial,cancel):call("music.preflight",trial,false,true);
        if(!checked.value("ok",false))return checked;
        const auto& data=checked.at("data");
        const auto& blockers=data.at("blockers");
        if(data.at("selection")!=selection || data.at("authorized")!=true ||
           data.at("billingClass")!="localFree" || !data.at("ready").is_boolean() ||
           !blockers.is_array())return fail("music_host_invalid_reply");
        if(data.at("ready")==true) {
            if(!blockers.empty() || data.at("resourcesVerified")!=true || data.at("requestChecked")!=true)
                return fail("music_host_invalid_reply");
            p=std::move(trial);
            return checked;
        }
        if(blockers.empty() || !std::all_of(blockers.begin(),blockers.end(),[](const J& b) {
            return b.value("code","")=="MUSIC_ADAPTATION_UNAVAILABLE" &&
                b.value("field","")=="input.quality.adaptationId";
        }))break;
    }
    return checked;
} catch(const std::exception&) {return fail("music_host_invalid_reply");}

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
J submitMusic(Scope& scope,J p,const std::string& key,bool preflight,const std::atomic<bool>& cancel) {
    p["admission"]="queue";
    if(!key.empty()) p["requestKey"]=key;
    if(scope.managed()) {
        p["manduoProjectPath"]=pathToUtf8(std::filesystem::canonical(scope.store.root()));
        p["manduoProjectId"]=scope.store.projectId();
        p["manduoSequenceId"]=scope.seq;
        p["manduoRunId"]=scope.run;
    }
    const bool choose=scope.managed() && !p.contains("selection");
    const bool managed=choose || managedGeneration(scope,p.at("selection"));
    std::vector<J> local;
    if(managed) {
        auto error=resolveOperation(p["selection"],local,cancel);
        if(!error.is_null())return preflight?error:scope.refuse(error);
    }
    const bool automatic=managed && automaticPlanner(p);
    if(automatic || choose) {
        // The raw intent was already checked by Scope::begin on generate.
        // No write has reached the host until audio.change.prepare below.
        auto checked=choose?chooseMusic(scope,p,local,automatic,cancel):planMusic(scope,p,cancel);
        if(preflight)return checked;
        if(!checked.value("ok",false))return scope.refuse(checked);
        const auto& details=checked.at("data");
        if(details.at("ready")!=true) {
            auto error=fail(details.value("plannerUnavailable",false)?"music_planner_unavailable":"music_preflight_blocked");
            error["blockers"]=details.at("blockers");
            return scope.refuse(error);
        }
    }
    if(preflight)return call("music.preflight",p,false,true);
    if(cancel || !scope.live())return scope.refuse(fail("managed_write_refused"));
    p["type"]="music.generate";
    p["actionId"]="music";
    const J context={{"schemaVersion",4},{"mode","execute"},{"hostIdempotencyKey",key}};
    auto prepared=call("audio.change.prepare",{{"actions",J::array({p})},{"callContext",context}},false,true);
    if(!prepared.value("ok",false)) return refusedBeforeDispatch(prepared)?scope.refuse(prepared):prepared;
    if(!prepared.at("data").value("readyToApply",true))return scope.refuse(fail("music_prepare_blocked"));
    auto change=prepared.at("data").at("changeSetId").get<std::string>();
    if(change.empty() || !scope.record("prepared","",change)) return fail("audio_submission_unknown");
    if(cancel || !scope.live()) return fail("managed_write_refused");
    J applyContext=context;
    applyContext["hostIdempotencyKey"]="apply:"+key;
    auto result=accept(scope,call("change.apply",{{"changeSetId",change},{"callContext",applyContext}},false,true),change);
    if((choose || automatic) && result.value("ok",false)) {
        if(automatic)result["data"]["plannerModel"]=p.at("input").at("quality").at("plannerModel");
        result["data"]["selection"]=p.at("selection");
    }
    return result;
}
}
