#include "CreatorAudio.h"
#include "common/PathUtf8.h"
#include <QTemporaryFile>
#include "AudioChoice.h"
#include "CreatorProcess.h"
#include "project/Sha256.h"
#include <QByteArray>
#include <map>
#include <set>
#include <regex>

namespace manduo::application::audio {
using namespace project;

J readArtifact(Scope& s,const J& args,const J& ref,QTemporaryFile& file,const std::atomic<bool>& cancel) {
    const bool one=args.at("action")=="audition" && args.value("asResource",false);
    J req=ref;
    if(one && args.contains("cursor"))req["cursor"]=args.at("cursor");
    const auto method=ref.contains("planRef")?"speech.batch.read":ref.contains("outputId")?"music.audio.read":"speech.audio.read";
    const auto sha=ref.at("sha256").get<std::string>();
    if(!file.open())return fail("audio_cache_unavailable");
    int64_t size=-1;
    std::string mime,id;
    std::set<std::string> cursors;
    for(;;) {
        if(cancel || !s.live())return fail("managed_write_refused");
        auto raw=call(method,req,true,s.kind=="music");
        if(!raw.contains("structuredContent"))return fail(raw.value("code","invalid_audio_reply"));
        const auto& envelope=raw.at("structuredContent");
        if(!envelope.value("ok",false))return envelope;
        const auto& d=envelope.at("data");
        if(size<0) {
            size=d.at("bytes").get<int64_t>();
            mime=d.at("mime").get<std::string>();
            id=d.at("taskId").get<std::string>();
        }
        if(size<=0 || id.empty() || d.at("bytes")!=size || d.at("mime")!=mime || d.at("taskId")!=id ||
           d.at("sha256")!=sha || (ref.contains("taskId") && ref.at("taskId")!=id) ||
           (ref.contains("outputId") && d.at("outputId")!=ref.at("outputId"))) return fail("audio_identity_mismatch");
        J resource;
        for(auto& part:raw.at("content"))if(part.value("type","")=="resource") {
            if(resource.is_object())return fail("invalid_audio_chunk");
            resource=part.at("resource");
        }
        const auto blob=QByteArray::fromStdString(resource.at("blob").get<std::string>());
        const auto bytes=QByteArray::fromBase64(blob,QByteArray::AbortOnBase64DecodingErrors);
        const auto offset=d.at("byteRange").at("start").get<int64_t>();
        if(bytes.isEmpty() || offset<0 || offset>size-bytes.size() || (!one && offset!=file.pos()) ||
           d.at("byteRange").at("endExclusive")!=offset+bytes.size() ||
           d.at("chunkSha256")!=sha256Bytes(bytes.toStdString()))return fail("invalid_audio_chunk");
        if(one) return {{"ok",true},{"data",d},{"_resource",resource},{"timelineChanged",false}};
        if(file.write(bytes)!=bytes.size()) return fail("audio_cache_unavailable");
        if(!d.contains("nextCursor") || d.at("nextCursor").is_null() || d.at("nextCursor")=="")break;
        if(!d.at("nextCursor").is_string() || file.pos()>=size || !cursors.insert(d.at("nextCursor").get<std::string>()).second)
            return fail("invalid_cursor");
        req["cursor"]=d.at("nextCursor");
    }
    if(file.pos()!=size || !file.flush())return fail("audio_truncated");
    file.close();
    if(sha256File(pathFromUtf8(file.fileName().toStdString()))!=sha)return fail("audio_digest_mismatch");
    return {{"ok",true},{"mime",mime},{"bytes",size}};
}

J call(const std::string& method,const J& args,bool raw,bool music) {
    auto out=creatorProcess({"call",QString::fromStdString(method),"--file","-"},args.dump(),raw);
    if(out.contains("code") && out.at("code").is_string()) {
        const auto error=out.at("code").get<std::string>();
        if(error.starts_with("motion_")) {
            // A nonzero CLI exit may wrap a typed Creator rejection. Preserve
            // error.code and any contradictory task/receipt data for inspection.
            const auto code=(music?"music_":"speech_")+error.substr(7);
            if(raw || (method!="generation.submit" && method!="audio.change.prepare")) return fail(code);
            out["code"]=code;
            out["ok"]=false;
            out["timelineChanged"]=false;
        }
    }
    return out;
}

bool refusedBeforeDispatch(const J& r) {
    // Transport failures, generic generation failures and ambiguous outcomes
    // cannot release an intent. Only recognize the host's pre-dispatch errors.
    if(!r.contains("ok") || r.at("ok")!=false || r.contains("data") ||
       r.contains("taskId") || r.contains("aiTaskId") || r.contains("jobId") || r.contains("planRef") ||
       r.contains("changeSetId") || r.contains("receipt")) return false;
    const auto outer=r.value("code","");
    if(outer=="music_host_unbound" || outer=="speech_host_unbound") return !r.contains("error");
    if(!outer.empty() && outer!="music_host_call_failed" && outer!="speech_host_call_failed") return false;
    if(!r.contains("error") || !r.at("error").is_object()) return false;
    const auto& error=r.at("error");
    if(error.contains("detail") && !error.at("detail").is_null()) {
        const auto& detail=error.at("detail");
        if(!detail.is_object()) return false;
        // Older hosts omitted detail. Current hosts attach remediation metadata
        // even to pre-dispatch rejections. Never infer an outcome from retryable.
        if(!detail.empty()) {
            if(!detail.contains("writeOutcome") || detail.at("writeOutcome")!="nothingWritten") return false;
            // Only non-transactional hints may accompany the refusal. A task,
            // receipt, conflicting effect or unfamiliar nested evidence needs reconciliation.
            for(const auto& [field,value]:detail.items()) {
                if(field=="writeOutcome" || (field=="retryable" && value.is_boolean()) ||
                   (field=="nextToolId" && (value.is_null() || value.is_string())) ||
                   (field=="remedy" && value.is_string()) ||
                   (field=="writesPerformed" && value==false)) continue;
                return false;
            }
        }
    }
    static const std::set<std::string> refused={
        "INVALID_ACTION_FIELDS","INVALID_RESOURCE_REF","COST_GRANT_REQUIRED","COST_GRANT_NOT_HOST_ISSUED",
        "COST_GRANT_BINDING_MISMATCH","COST_GRANT_EXPIRED","TTS_FIELD_UNSUPPORTED",
        "TTS_REFERENCE_REQUIRED","TTS_REFERENCE_INVALID","TTS_REFERENCE_TRANSCRIPT_REQUIRED","TTS_INSTALLATION_MISSING",
        "TTS_INSTALLATION_REPAIR","TTS_OPTION_UNSUPPORTED","TTS_SPEECH_SELECTION_REJECTED","TTS_INPUT_CHANGED"};
    return refused.contains(error.value("code",""));
}

namespace {
const std::map<std::string,std::string> speech={
    {"models","speech.models.list"},{"describe","speech.model.describe"},{"voices","speech.voices.list"},
    {"voice","speech.voice.get"},{"preflight","speech.preflight"},{"quote","generation.quote"},
    {"generate","generation.submit"},{"status","task.get"},{"cancel","task.cancel"},
    {"segment","text.segment.plan"},{"planPrepare","speech.plan.prepare"},{"planGet","speech.plan.get"},
    {"planRevise","speech.plan.revise"},{"batchSubmit","speech.batch.submit"},{"batchRevise","speech.batch.revise"},
    {"batchExport","speech.batch.export"}
};
const std::map<std::string,std::string> musicActions={
    {"models","music.models.list"},{"describe","music.model.describe"},{"preflight","music.preflight"},
    {"generate","audio.change.prepare"},{"status","task.get"},{"cancel","task.cancel"}
};

bool artifact(const J& p) {
    return p.value("kind","")=="tts" && !p.contains("storyId") && !p.contains("canvasSource") &&
        p.contains("input") && p.at("input").is_object() && p.at("input").contains("target") &&
        p.at("input").at("target")==J{{"kind","artifact"}} && !p.at("input").contains("canvasSource");
}
bool artifactPlan(const J& p) {
    if(p.contains("target") && p.at("target")!=J{{"kind","artifact"}} && p.at("target")!="artifact") return false;
    return !p.contains("storyId") && !p.contains("canvasSource");
}
J fetchTask(Scope& s,const J& p,bool adopt) {
    const auto id=p.at("taskId").get<std::string>();
    if(s.managed() && !adopt) {
        auto row=s.link();
        if(!row.is_object() || row.value("taskId","")!=id || row.at("origin")=="legacy") return fail("audio_task_mismatch");
    }
    auto r=call("task.get",{{"taskId",id}},false,s.kind=="music");
    if(!r.value("ok",false)) return r;
    const auto& d=r.at("data");
    if(d.value("taskId","")!=id) return fail("audio_task_mismatch");
    if(!s.managed() || adopt) {
        auto type=d.contains("aiTask") && d.at("aiTask").is_object()?d.at("aiTask").value("kind",""):"";
        if(s.kind=="speech" && type!="tts_studio_synthesis" && !type.starts_with("tts_studio_synthesis_") && !d.contains("audioResult"))
            return fail("speech_task_required");
        if(s.kind=="music" && !d.contains("musicResult") && type!="adapter_audio_operation")
            return fail("music_task_required");
    }
    return r;
}
}
J schema(bool music) {
    J actions=J::array({"rules","mix","release","audition","inspect","review","select","adopt","candidates","preview","commit"});
    for(const auto& [name,tool]:music?musicActions:speech) actions.push_back(name);
    J props={{"action",{{"enum",actions}}},
        {"params",{{"type","object"},{"description",music?"Use input/sources. Omit selection in a bound run for automatic installed local music. In bound ACE-Step generation omit quality.plannerModel for automatic local planning (0.6B first). Only send planning=false or a specific plannerModel when requested.":"For narration use kind=tts, prompt and input.target.kind=artifact. In a bound run omit input.selectionRef and speechModelId for installed local voices. Design the voice with input.mode=voice_design and input.voiceDesign.controlPrompt."}}},
        {"reviews",{{"type","array"},{"description","Each candidate's original reference, reason and heardRangesMs [{startMs,endMs,evidenceRef}] from delivered review audio."},{"items",{{"type","object"}}}}},
        {"gainDb",{{"type","number"}}}};
    for(const char* k:{"runId","sequenceId","cueId","attemptId","requestKey","taskId","outputId","sha256","planRef","segmentId",
                       "trackId","requestId","previewRef","replaceClipId","cursor","workspaceId","projectId"})
        props[k]={{"type","string"},{"minLength",1}};
    for(const char* k:{"begin","end","sourceIn","version","expectedRevision","choiceRevision","fadeInFrames","fadeOutFrames","mixBegin","mixEnd"})
        props[k]={{"type","integer"},{"minimum",0}};
    for(const char* k:{"createTrack","asResource","allowTrim"}) props[k]={{"type","boolean"}};
    return {{"type","object"},{"properties",props},{"required",J::array({"action"})},{"additionalProperties",false},
        {"allOf",J::parse(R"([
           {"if":{"properties":{"action":{"enum":["preview","commit"]}}},"then":{"required":["sha256","requestId","expectedRevision","trackId","begin"]}},
           {"if":{"properties":{"action":{"const":"commit"}}},"then":{"required":["previewRef"]}},
           {"if":{"properties":{"action":{"const":"select"}}},"then":{"required":["choiceRevision","reviews","sha256"]}}
        ])")}};
}
J refOf(const J& a,bool music) {
    if(!a.contains("sha256") || !std::regex_match(a.at("sha256").get<std::string>(),std::regex("[a-f0-9]{64}"))) return nullptr;
    J r={{"sha256",a.at("sha256")}};
    if(a.contains("planRef")) {
        if(music || a.contains("taskId") || a.contains("outputId") || a.contains("segmentId")!=a.contains("version")) return nullptr;
        r["planRef"]=a.at("planRef");
        if(a.contains("segmentId")){r["segmentId"]=a.at("segmentId");r["version"]=a.at("version");}
    } else {
        if(a.contains("segmentId") || a.contains("version") || music!=a.contains("outputId") || a.value("taskId","").empty())return nullptr;
        r["taskId"]=a.at("taskId");
        if(music) r["outputId"]=a.at("outputId");
    }
    return r;
}
J bridge(Session& session,const J& a,const std::atomic<bool>& cancel,bool music) try {
    const auto action=a.at("action").get<std::string>();
    auto allowed=schema(music).at("properties");
    for(auto& [key,v]:a.items()) if(!allowed.contains(key)) return fail("invalid_arguments");
    auto p=a.value("params",J::object());
    if(!p.is_object() || p.contains("hostTaskId") || p.contains("hostPath") || p.contains("manduoProjectPath")) return fail("invalid_arguments");
    Scope s(session,a,music);
    if(cancel) return fail("cancelled");
    if(a.value("projectId",session.projectId())!=session.projectId() ||
       a.value("workspaceId",s.runs.workspaceId(s.run))!=s.runs.workspaceId(s.run)) return fail("audio_target_mismatch");
    const auto& methods=music?musicActions:speech;
    const auto item=methods.find(action);
    if(action=="rules") {
        if(!p.empty() && (p.size()!=1 || !p.contains("cursor")))return fail("invalid_arguments");
        auto search=call("capabilities.search",{{"query","audio.candidate.review"}},false,music);
        if(!search.value("ok",false))return search;
        p["catalogRevision"]=search.at("data").at("catalogRevision");
        p["ruleIds"]=J::array({"audioCandidates"});
        return call("capabilities.rules.get",p,false,music);
    }
    if(action=="models" || action=="describe" || action=="voice" || action=="voices" || action=="segment") {
        if(item==methods.end()) return fail("invalid_audio_action");
        return call(item->second,p,false,music);
    }
    if(!s.managed()) {
        try {s.seq=s.store.resolveSequence(s.seq);}
        catch(const std::runtime_error&) {return fail("sequence_required");}
    }
    if(!s.live()) return fail("managed_write_refused");
    // Validate the local music contract before reserving any request key.
    if(music && (action=="preflight" || action=="generate") &&
       ((p.contains("selection") ? p.size()!=3 || !p.at("selection").is_object() : !s.managed() || p.size()!=2) ||
        !p.contains("input") || !p.at("input").is_object() ||
        !p.contains("sources") || !p.at("sources").is_array())) return fail("invalid_music_parameter");
    if(action=="preflight" && music) return submitMusic(s,p,a.value("requestKey",""),true,cancel);
    if((action=="preflight" || action=="quote" || action=="generate") && !music && !artifact(p)) return fail("artifact_only");
    const bool autoVoice=!music && (action=="preflight" || action=="quote" || action=="generate") && automaticSpeech(s,p);
    if(autoVoice && action!="generate")return selectSpeech(s,p,action,cancel);
    if(action=="generate" && !music && !autoVoice && p.value("billingClass","")!="localFree" && p.value("grantId","").empty())
        return fail("speech_grant_required");
    if(action=="preflight" || (action=="quote" && !music)) return call(item->second,p);
    if(action=="candidates") {
        if(!s.managed() || s.cue.empty()) return fail("audio_cue_required");
        return {{"ok",true},{"choiceRevision",s.revision()},{"items",s.candidates()}};
    }
    if(s.managed() && (s.attempt.empty() || s.cue.empty())) return fail("audio_cue_required");
    if(action=="mix" || action=="release" || action=="inspect" || action=="review" || action=="audition" || action=="select" || action=="preview" || action=="commit") {
        auto ref=refOf(a,music);
        if(!ref.is_object()) return fail("invalid_audio_ref");
        return choice(s,a,ref,cancel);
    }
    if(action=="status" || action=="cancel") {
        if(action=="status" && s.managed() && !p.contains("taskId")) {
            auto previous=s.link();
            if(!previous.is_object())return fail("audio_intent_missing");
            if(!music && previous.contains("planRef"))return call("speech.plan.get",{{"planRef",previous.at("planRef")}});
            if(previous.contains("taskId")) p["taskId"]=previous.at("taskId");
            else if(music && previous.contains("changeSetId")) return recoverMusic(s,previous.at("changeSetId").get<std::string>());
            else if(previous.at("state")=="failed") return {{"ok",true},{"data",{{"status","failed"},
                {"submitted",false},{"requestKey",previous.at("requestKey")}}}};
            else return fail("audio_submission_unknown");
        }
        auto current=fetchTask(s,p,false);
        if(!current.value("ok",false))return current;
        if(action=="status") return s.capture(current);
        if(s.managed() && s.link().at("origin")!="creator")return fail("audio_task_mismatch");
        return call("task.cancel",{{"taskId",p.at("taskId")}},false,music);
    }
    if(action=="adopt" || action=="generate" || (action=="batchSubmit" && !music)) {
        const bool adopt=action=="adopt";
        const auto key=a.value("requestKey",p.value("callContext",J::object()).value("hostIdempotencyKey",""));
        if(key.empty()) return fail("request_required");
        J imported;
        if(adopt) {
            if(!s.managed()) return fail("audio_selection_requires_run");
            if(!music && p.contains("planRef")) {
                auto ref=refOf(p,false);
                if(!ref.is_object() || ref!=p)return fail("invalid_audio_ref");
                auto plan=call("speech.plan.get",{{"planRef",ref.at("planRef")}});
                if(!plan.value("ok",false))return plan;
                if(plan.at("data").at("resolved").at("target")!="artifact")return fail("artifact_only");
                auto checked=call("audio.candidate.inspect",{{"source",ref},{"endMs",1000}});
                if(!checked.value("ok",false))return checked;
                if(checked.at("data").at("source")!=ref || checked.at("data").at("sha256")!=ref.at("sha256"))
                    return fail("audio_task_mismatch");
                return s.adoptPlan(key,ref);
            }
            imported=fetchTask(s,p,true);
            if(!imported.value("ok",false)) return imported;
            if(imported.at("data").value("status","")!="succeeded" ||
               !imported.at("data").contains(music?"musicResult":"audioResult")) return fail("audio_task_mismatch");
        }
        if(!music && !adopt) {
            if(!p.contains("callContext")) p["callContext"]={{"schemaVersion",4},{"mode","execute"}};
            if(p.at("callContext").value("hostIdempotencyKey",key)!=key)return fail("request_key_conflict");
            p["callContext"]["hostIdempotencyKey"]=key;
        }
        if(action=="batchSubmit") {
            auto plan=call("speech.plan.get",{{"planRef",p.at("planRef")}});
            if(!plan.value("ok",false))return plan;
            if(plan.at("data").at("resolved").at("target")!="artifact")return fail("artifact_only");
        }
        if(s.managed()) {
            auto existing=s.begin(key,sha256Bytes(J::array({action,p}).dump()),adopt?"adopted":"creator");
            if(existing.is_object()) {
                if(music && existing.contains("recover"))return recoverMusic(s,existing.at("recover").get<std::string>());
                return existing;
            }
        }
        if(!s.live() || cancel)return s.refuse(fail("managed_write_refused"));
        if(adopt) {
            if(!s.record("accepted",p.at("taskId").get<std::string>()))return fail("audio_submission_unknown");
            return s.capture(imported);
        }
        if(music) return submitMusic(s,p,key,false,cancel);
        if(autoVoice) {
            auto checked=selectSpeech(s,p,action,cancel);
            if(!checked.value("ok",false))return s.refuse(checked);
            if(cancel || !s.live())return s.refuse(fail("managed_write_refused"));
        }
        auto response=call(item->second,p);
        if(!response.value("ok",false))
            return action=="generate" && refusedBeforeDispatch(response)?s.refuse(response):response;
        auto& data=response.at("data");
        const auto plan=p.value("planRef","");
        if(!data.contains("taskId") && data.contains("aiTaskId"))data["taskId"]=data.at("aiTaskId");
        auto task=data.value("taskId","");
        if((task.empty() && plan.empty()) || !s.record(plan.empty()?"accepted":"batch",task,"",plan))
            return fail("audio_submission_unknown");
        if(autoVoice)data["selectionRef"]=p.at("input").at("selectionRef");
        return response;
    }
    if(!music && item!=methods.end()) {
        if(!artifactPlan(p) || (p.contains("patch") && !artifactPlan(p.at("patch")))) return fail("artifact_only");
        if(action=="batchRevise" || action=="batchExport" || action=="planRevise") {
            auto plan=call("speech.plan.get",{{"planRef",p.at("planRef")}});
            if(!plan.value("ok",false))return plan;
            const auto& d=plan.at("data");
            if(!d.contains("resolved") || d.at("resolved").value("target","")!="artifact") return fail("artifact_only");
        }
        return call(item->second,p);
    }
    return fail(music?"invalid_music_action":"invalid_speech_action");
} catch(const J::exception&) {return fail("invalid_audio_request_or_reply");}
  catch(const std::exception&) {return fail("audio_unavailable");}

J cancelRun(ProjectStore& store,const std::string& run) {
    auto q=prepare(store.raw(),"SELECT host_task_id FROM roughcut_audio_link WHERE run_id=? AND state='accepted' AND origin='creator' AND host_task_id IS NOT NULL");
    bindText(q.get(),1,run);
    std::vector<std::string> ids;
    while(sqlite3_step(q.get())==SQLITE_ROW)ids.push_back(columnText(q.get(),0));
    q.reset();
    J out=J::array();
    for(const auto& id:ids) {
        const auto response=call("task.cancel",{{"taskId",id}});
        out.push_back({{"taskId",id},{"requested",response.value("ok",false)}});
    }
    return out;
}
}
