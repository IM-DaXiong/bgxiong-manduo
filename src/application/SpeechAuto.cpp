#include "CreatorAudio.h"
#include <algorithm>
#include <set>
#include <vector>

namespace manduo::application::audio {
namespace {
bool localFree(const J& quote) {
    return quote.is_object() && quote.value("billingClass",J())=="localFree" &&
        quote.value("priceKnown",J())==true && quote.value("estimatedTotal",J())==0;
}

bool supports(const J& row,const J& input,const std::string& mode) {
    if(row.value("billingClass",J())!="localFree" || !row.contains("capabilities"))return false;
    const auto& caps=row.at("capabilities");
    const char* feature=mode=="voice_design"?"supportsVoiceDesign":
        mode=="reference_clone"?"supportsReferenceClone":"supportsPlain";
    return caps.value(feature,J())==true &&
        (!input.contains("seed") || caps.value("supportsSeed",J())==true) &&
        (!input.contains("inference") || caps.value("supportsInference",J())==true);
}

// A configured native engine may have no files. Recheck its environment in
// describe, then require a positive resource check on the actual utterance.
J listLocal(const J& input,const std::string& mode,std::vector<J>& rows,const std::atomic<bool>& cancel) {
    J args={{"localOnly",true},{"mode",mode}};
    std::set<std::string> cursors;
    for(;;) {
        if(cancel)return fail("cancelled");
        auto list=call("speech.models.list",args);
        if(!list.value("ok",false))return list;
        const auto& data=list.at("data");
        if(!data.at("items").is_array())return fail("speech_host_invalid_reply");
        for(const auto& row:data.at("items")) {
            const auto state=row.value("readiness","");
            if((state=="installed" || state=="environmentPresent" || state=="configured") &&
                supports(row,input,mode) && !row.value("selectionRef","").empty())rows.push_back(row);
        }
        if(!data.contains("nextCursor") || data.at("nextCursor").is_null()) {
            if(data.value("hasMore",false))return fail("speech_host_invalid_reply");
            break;
        }
        const auto cursor=data.at("nextCursor").get<std::string>();
        if(cursor.empty() || !cursors.insert(cursor).second)return fail("speech_host_invalid_reply");
        args["cursor"]=cursor;
    }
    auto rank=[](const J& r) {
        return std::pair(r.value("readiness","")=="configured",!r.value("default",false));
    };
    std::stable_sort(rows.begin(),rows.end(),[&](const J& a,const J& b){return rank(a)<rank(b);});
    return nullptr;
}

bool sameProjection(const J& first,const J& second) {
    for(const char* key:{"selectionRef","inputDigest","textDigest","operationDigest","referenceDigest"})
        if(first.value(key,J())!=second.value(key,J()))return false;
    return true;
}
}

bool automaticSpeech(const Scope& s,const J& p) {
    if(!s.managed() || !p.contains("input"))return false;
    const auto& input=p.at("input");
    return !input.contains("selectionRef") && !input.contains("speechModelId") &&
        (p.contains("prompt") || input.contains("mode") || input.contains("voiceDesign"));
}

// This function only reads. On generate the caller has already reserved the
// original (unresolved) intent. Replays never reselect or resubmit a task.
J selectSpeech(Scope& scope,J& p,const std::string& action,const std::atomic<bool>& cancel) try {
    if(p.value("billingClass",J("localFree"))!="localFree" || p.contains("grantId"))
        return fail("speech_local_only");
    auto& input=p.at("input");
    const auto mode=input.value("mode",input.contains("voiceDesign")?"voice_design":"plain");
    if(mode!="voice_design" && mode!="plain" && mode!="reference_clone")return fail("invalid_speech_mode");
    if(!input.contains("mode") && input.contains("voiceDesign"))input["mode"]=mode;
    std::vector<J> choices;
    auto error=listLocal(input,mode,choices,cancel);
    if(!error.is_null())return error;
    J unavailable=fail("speech_local_model_unavailable");
    for(const auto& row:choices) {
        if(cancel || !scope.live())return fail("managed_write_refused");
        const auto& ref=row.at("selectionRef");
        auto description=call("speech.model.describe",{{"selectionRef",ref}});
        if(!description.value("ok",false))return description;
        const auto& detail=description.at("data");
        if(detail.at("selectionRef")!=ref)return fail("speech_selection_changed");
        const auto state=detail.value("readiness","");
        if((state!="installed" && state!="environmentPresent") || !supports(detail,input,mode))continue;

        // Preserve the requested controls and let the host validate the entire
        // model-specific input. Never drop an option to make a model eligible.
        input["selectionRef"]=ref;
        J request={{"kind","tts"},{"prompt",p.at("prompt")},{"input",input}};
        auto checked=call("speech.preflight",request);
        if(!checked.value("ok",false))return checked;
        const auto& pre=checked.at("data");
        if(!pre.at("ready").is_boolean() || !pre.at("blockers").is_array())return fail("speech_host_invalid_reply");
        const auto installation=pre.value("installationState",J());
        if(pre.at("ready")==false || !pre.at("blockers").empty() ||
           (installation!="resources_present" && installation!="ready")) {
            unavailable["blockers"]=pre.at("blockers");
            unavailable["installationState"]=installation;
            continue;
        }
        if(pre.at("projection").at("selectionRef")!=ref || !localFree(pre.at("quote")))
            return fail("speech_quote_mismatch");
        if(action=="preflight")return checked;
        if(cancel || !scope.live())return fail("managed_write_refused");
        for(const char* k:{"durationSeconds","count"})if(p.contains(k))request[k]=p.at(k);
        auto reply=call("generation.quote",request);
        if(!reply.value("ok",false))return reply;
        const auto& quote=reply.at("data");
        if(!localFree(quote) || !sameProjection(pre.at("projection"),quote.at("projection")))
            return fail("speech_quote_mismatch");
        if(action=="generate") {
            const auto& digest=quote.at("projection").at("inputDigest");
            if(!digest.is_string() || digest=="")return fail("speech_host_invalid_reply");
            if(input.contains("expectedInputDigest") && input.at("expectedInputDigest")!=digest)
                return fail("speech_quote_mismatch");
            input["expectedInputDigest"]=digest;
            p["billingClass"]="localFree";
        }
        return reply;
    }
    return unavailable;
} catch(const std::exception&) {return fail("speech_host_invalid_reply");}
}
