#include "PythonRunStore.h"
#include "ProgramRunner.h"
#include "project/Sha256.h"
#include <algorithm>
#include <iostream>

namespace manduo::program::python {
using project::sha256Bytes;
namespace {
void logEvent(const char* name,const Json& row,std::chrono::steady_clock::time_point start) {
    std::clog<<name<<" host=manduo trace="<<row.at("runRef").get_ref<const std::string&>().substr(0,12)
             <<" ordinal="<<row.at("ordinal")<<" state="<<row.at("state")
             <<" elapsedMs="<<std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now()-start).count()<<'\n';
}
Json base(const Catalog& c,const Json& p) {
    return {{"scriptVersion",1},{"apiRev",apiRev},{"catalogRev",c.revision},{"programId",p.at("programId")},
            {"steps",Json::array()},{"output",nullptr}};
}
Json publicResult(const Json& row) {
    Json body=Json::object();
    for(auto key:{"scriptVersion","apiRev","catalogRev","state","programId","runRef","sourceDigest","steps","applied",
                  "pendingTaskRefs","continuation","output","error","attachments"})
        if(row.contains(key))body[key]=row.at(key);
    body["requestDigest"]=row.at("digest");
    body["revision"]=row.at("rev");
    return body;
}
bool prohibited(const std::string& key) {
    static const std::set<std::string> forbidden={"apiKey","api_key","token","password","secret","authorization",
        "credentials","apiSecret","accessToken","refreshToken","sessionToken","providerKey","command","environment",
        "callbackUrl","scriptVersion","callContext","hostIdempotencyKey"};
    return forbidden.contains(key);
}
void checkArgs(const Json& v,const Json& target) {
    if(v.is_array())for(auto& child:v)checkArgs(child,target);
    if(!v.is_object())return;
    for(const auto& [key,child]:v.items()) {
        require(!prohibited(key),"ACCESS_CHANGED");
        if(key=="projectId" && target.contains("id"))require(child==target.at("id"),"TARGET_MISMATCH");
        checkArgs(child,target);
    }
}
void redact(Json& v) {
    if(v.is_array())for(auto& child:v)redact(child);
    if(!v.is_object())return;
    for(auto it=v.begin();it!=v.end();) {
        auto& name=it.key();
        if(prohibited(name) || name=="path" || name=="paths" || name=="directory" || name=="root" ||
           name.ends_with("Path") || name.ends_with("Dir") || name.ends_with("Directory") ||
           name=="base64" || name=="bytesBase64" || name=="dataBase64")it=v.erase(it);
        else {redact(it.value());++it;}
    }
}
void nativeError(Json& row,const std::string& code,const std::string& phase) {
    const bool unknown=row.at("state")=="unknown"||code=="PROGRAM_UNKNOWN";
    row["state"]=unknown?"unknown":code=="CANCELLED"?"cancelled":"failed";
    row["error"]={{"code",code},{"phase",phase},{"retryable",false},
        {"writeState",unknown?"unknown":row.at("applied").empty()?"none":"committed"},
        {"nextAction",unknown?"status":"review"}};
}
void workerError(Json& row,const Json& terminal) {
    auto code=terminal.value("code","SCRIPT_EXCEPTION");
    if(code.size()>64 || code.empty() || code.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789")!=std::string::npos)
        code="SCRIPT_EXCEPTION";
    nativeError(row,code,"python");
    if(terminal.contains("line") && terminal.at("line").is_number_integer())row["error"]["line"]=terminal.at("line");
}
void checkTarget(Catalog& c,const Json& input,bool open) {
    require(input.at("catalogRev")==c.revision,"STALE_CATALOG");
    require(input.at("rulesRev")==c.rulesRevision,"STALE_RULES");
    require(c.scopeCurrent(),"ACCESS_CHANGED");
    if(input.at("target").at("kind")=="workspace")
        require(c.workspaceAvailable(input.at("target").at("id")),"TARGET_MISMATCH");
    if(input.at("target").at("kind")=="project"){
        if(open && c.prepareSession)c.prepareSession();
        const auto b=c.projectBinding();
        require(b.contains("id") && b.at("id")==input.at("target").at("id"),"TARGET_MISMATCH");
    }
}
struct EndRun {};
Json business(Catalog& c,RunStore& store,Json& row,const Json& frame,bool review=false) {
    const auto start=std::chrono::steady_clock::now();
    const bool batch=frame.at("type")=="batch";
    const auto& input=row.at("input");
    auto items=batch?frame.at("steps"):Json::array({Json{{"id","s"},{"op",frame.at("op")},{"args",frame.at("args")}}});
    require(items.is_array() && !items.empty() && items.size()<=maxSteps,"BATCH_INVALID");
    const auto effect=frame.value("effectId","");
    require(effect.size()<=256,"LIMIT_EXCEEDED");
    const auto& target=input.at("target");
    static const std::set<std::string> hostReads={"manduo_capabilities","manduo_connection_status","manduo_list_skills",
        "manduo_get_skill","manduo_list_workspaces","manduo_update_status","manduo_asr_models"};
    Json steps=Json::array(),ret=Json::object();
    bool writes=false;
    for(const auto& item:items){
        require(item.is_object() && item.size()==3 && item.contains("id") && item.at("id").is_string() &&
            item.contains("op") && item.at("op").is_string() && item.contains("args") && item.at("args").is_object(),"BATCH_INVALID");
        const auto id=item.at("id").get<std::string>();
        require(id.size()<=128 && !ret.contains(id),"BATCH_INVALID");
        const auto& op=c.resolve(item.at("op").get<std::string>());
        const auto& args=item.at("args");
        op.check(args,false);
        const auto cls=op.effective(args);
        checkArgs(args,target);
        require(c.pythonAuthorized(args),"DIRECTORY_NOT_AUTHORIZED");
        const bool workspace=op.name=="manduo_begin_editing" || op.name=="manduo_import_status" || op.name=="manduo_import_directory";
        if(target.at("kind")=="workspace")
            require(workspace && args.contains("workspaceId") && args.at("workspaceId")==target.at("id"),"TARGET_MISMATCH");
        else if(target.at("kind")=="host")
            require(hostReads.contains(op.name) || (cls==Effect::Open && !workspace),"TARGET_REQUIRED");
        else {
            require(cls!=Effect::Open && !workspace,"TARGET_MISMATCH");
            if(args.contains("workspaceId"))require(args.at("workspaceId")==c.projectBinding().at("workspaceId"),"TARGET_MISMATCH");
            if(args.contains("projectPath"))require(args.at("projectPath")==c.projectBinding().at("path"),"TARGET_MISMATCH");
        }
        if(cls!=Effect::Read)writes=true;
        if(!review && args.value("returnInline",false))require(c.media->size()<8,"LIMIT_EXCEEDED");
        if(row.at("entry")=="manduo_read")require(cls==Effect::Read,"READ_ONLY");
        // Paid and outbound operations may only rely on a pre-existing native grant.
        if((op.name=="manduo_speech" || op.name=="manduo_music") && cls==Effect::Job)
            require(args.contains("planId")||args.contains("planRef"),"CONFIRMATION_REQUIRED");
        if(op.name=="manduo_music_budget" && args.value("action","")=="reconcile")require(row.at("entry")=="manduo_run","READ_ONLY");
        steps.push_back({{"id",id},{"op",op.name},{"args",{{"$literal",args}}}});
        ret[id]={{"$ref",id+"#"}};
    }
    require(!writes || !effect.empty(),"EFFECT_ID_REQUIRED");
    require(row.at("steps").size()+steps.size()<=maxSteps,"LIMIT_EXCEEDED");
    if(writes)require(c.rulesCurrent(),"STALE_RULES");
    const auto seq=row.at("ordinal").get<unsigned>()+1;require(seq<=maxSteps,"LIMIT_EXCEEDED");
    const auto child="py-"+sha256Bytes(Json::array({scopeOf(c),row.at("programId"),target,writes?effect:std::to_string(seq),writes}).dump());
    Json prog={{"programVersion",1},{"programId",child},{"catalogRev",c.revision},{"rulesRev",c.rulesRevision},
               {"steps",steps},{"return",ret}};
    auto ready=execute(c,"manduo_check",prog);
    if(ready.at("state")!="checked")throw Error(ready.at("error").at("code").get<std::string>());
    row["ordinal"]=seq;
    store.begin(row,child,effect,steps,writes);
    const auto dispatched=std::chrono::steady_clock::now();
    bool pending=writes;
    try {
        auto result=execute(c,writes?"manduo_run":"manduo_read",prog);
        const auto returned=std::chrono::steady_clock::now();
        for(auto& step:result.at("steps")) {
            step["batch"]=seq;
            step["childProgramId"]=child;
            if(step.value("effect","read")!="read" && (step.at("state")=="succeeded" || step.at("state")=="pending"))
                row["applied"].push_back({{"batch",seq},{"id",step.at("id")},{"childProgramId",child}});
            if(step.at("state")=="pending")
                for(auto key:{"jobId","taskId","runId"})if(step.contains(key))row["pendingTaskRefs"].push_back(step.at(key));
            row["steps"].push_back(step);
        }
        store.finishBatch(row,child,{{"state",result.at("state")},{"steps",result.at("steps")}},writes);
        pending=false;
        std::clog<<"PY_TIMING host=manduo trace="<<row.at("runRef").get_ref<const std::string&>().substr(0,12)
                 <<" ordinal="<<seq<<" admissionUs="<<std::chrono::duration_cast<std::chrono::microseconds>(dispatched-start).count()
                 <<" nativeUs="<<std::chrono::duration_cast<std::chrono::microseconds>(returned-dispatched).count()
                 <<" receiptUs="<<std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-returned).count()<<'\n';
        logEvent("PY_BATCH",row,start);
        if(review && !writes && result.at("state")=="failed")throw Error("FRAME_UNAVAILABLE");
        if(result.at("state")!="succeeded"){
            row["state"]=result.at("state");
            if(result.contains("error")){
                auto code=result.at("error").value("code","NATIVE_ERROR");
                nativeError(row,code,"native");
                for(auto key:{"nativeCode","argumentPath","stepId"})if(result.at("error").contains(key))
                    row["error"][key]=result.at("error").at(key);
            }
            throw EndRun{};
        }
        Json out=batch?std::move(result.at("output")):std::move(result.at("output").at("s"));
        redact(out);
        return out;
    } catch(...) {if(pending)row["state"]="unknown";throw;}
}
Json control(Catalog& c,RunStore& store,const Json& p) {
    auto row=store.find(p);
    auto action=p.at("action");
    auto result=base(c,p);
    if(action=="page")return page(row,p.at("cursor").get<std::string>());
    if(action=="cancel"){
        if(row.at("state")=="running") {
            store.cancel(row);result["state"]="pending";
        } else if(row.at("state")=="paused") {
            row["state"]="cancelled";row.erase("continuation");store.update(row,true);
            result["state"]="succeeded";
        } else result["state"]="succeeded";
    } else result["state"]="succeeded";
    result["runRef"]=row.at("runRef");
    result["output"]={{"runState",row.at("state")},{"revision",row.at("rev")},{"result",responseFor(row)}};
    return result;
}
}
Json page(const Json& row,const std::string& cursor) {
    auto data=publicResult(row).dump();
    size_t offset=0;
    constexpr size_t bytes=24*1024;
    auto token=[&](size_t i){return sha256Bytes(row.at("runRef").get<std::string>()+":"+row.at("rev").dump()+":"+std::to_string(i));};
    auto next=[&](size_t pos){
        size_t i=std::min(pos+bytes,data.size());
        while(i<data.size() && (data[i]&0xc0)==0x80)--i;
        return i;
    };
    if(!cursor.empty()){
        while(offset<data.size() && token(offset)!=cursor)offset=next(offset);
        require(offset>0 && offset<data.size(),"INVALID_CURSOR");
    }
    const auto end=next(offset);
    Json out={{"scriptVersion",1},{"programId",row.at("programId")},{"runRef",row.at("runRef")},
        {"state",cursor.empty()?row.at("state"):Json("succeeded")},{"steps",Json::array()},
        {"catalogRev",row.at("catalogRev")},{"apiRev",apiRev},
        {"output",{{"format","json-utf8"},{"offset",offset},{"totalBytes",data.size()},{"data",data.substr(offset,end-offset)}}}};
    if(end<data.size())out["nextCursor"]=token(end);
    return out;
}
Json responseFor(const Json& row) {
    auto out=publicResult(row);
    return out.dump().size()>pageSize?page(row):out;
}
Json executeScript(Catalog& c,const std::string& entry,const Json& p) {
    const auto start=std::chrono::steady_clock::now();
    std::unique_ptr<RunStore> store;
    Json row;
    bool owned=false;
    try {
        validate(entry,p);
        const std::string action=p.at("action");
        if(action=="workflow.save" || action=="workflow.retire"){
            if(c.prepareSession)c.prepareSession();
            auto result=base(c,p);RunStore existing(c,false);
            result.update(manageWorkflow(c,p,existing));return result;
        }
        if(action!="execute" && action!="resume") {
            RunStore existing(c,false);
            return control(c,existing,p);
        }
        const bool resume=action=="resume";
        Json input=p;
        if(resume) {
            store=std::make_unique<RunStore>(c,false);row=store->find(p);
            require(row.at("state")=="paused" && p.at("expectedRevision")==row.at("rev") &&
                row.at("continuation")==p.at("continuation"),"STALE_CONTINUATION");
            input=row.at("input");
        }
        checkTarget(c,input,entry!="manduo_check");
        Json source;
        if(input.contains("workflowRef")){
            RunStore existing(c,false);
            auto info=existing.workflow(input.at("workflowRef"));
            require(info.at("apiRev")==apiRev && matches(info.at("inputSchema"),input.value("inputs",Json::object())),"WORKFLOW_INPUTS");
            source=info.at("source");
        } else source=input.at("source");
        prepareRuntime(c,entry!="manduo_check");
        auto launch=input;
        launch["host"]="manduo";launch["source"]=source;
        launch["mode"]=entry=="manduo_read"?"read":entry=="manduo_check"?"check":"run";
        if(entry=="manduo_check") {
            auto r=base(c,p);
            auto terminal=runIsolated(launch,{},c.pythonInterrupted,c.shortLived,[&] {
                checkTarget(c,input,false);
                if(input.contains("workflowRef"))RunStore(c,false).workflow(input.at("workflowRef"));
            });
            if(terminal.at("type")=="error"){r["applied"]=Json::array();workerError(r,terminal);return r;}
            r["state"]="checked";r["dynamicCallsUnchecked"]=true;return r;
        }
        if(resume) {
            require(row.at("binding")==requestDigest(c.projectBinding()) && row.at("source")==source,"ACCESS_CHANGED");
            require(row.at("checkpointRevision")==c.projectRevision(),"STALE_CONTINUATION");
            launch["checkpoint"]=row.at("checkpoint");
            launch["mode"]=row.at("entry")=="manduo_read"?"read":"run";
            row.erase("continuation");row.erase("checkpoint");row["state"]="running";
            store->update(row);
        } else {
            store=std::make_unique<RunStore>(c,true);row=base(c,input);
            row.update(Json{{"input",input},{"entry",entry},{"source",source},{"sourceDigest",sha256Bytes(source.get<std::string>())},
                {"digest",requestDigest(input)},{"state","running"},{"runRef",randomId()},{"ordinal",0},{"rev",1},
                {"binding",requestDigest(c.projectBinding())},{"applied",Json::array()},{"pendingTaskRefs",Json::array()}});
            if(!store->claim(row)) {
                auto existing=store->find(input);
                require(existing.at("entry")==entry && existing.at("binding")==row.at("binding"),"SCRIPT_CONFLICT");
                if(existing.at("state")=="running")existing["state"]="pending";
                return responseFor(existing);
            }
        }
        owned=true;
        logEvent("PY_ADMIT",row,start);
        launch["runRef"]=row.at("runRef");
        auto cancelled=[&]{return c.pythonInterrupted() || store->cancelled(row);};
        Json sheets=Json::object();
        auto handle=[&](const Json& frame) -> Json {
            checkTarget(c,input,false);
            require(row.at("binding")==requestDigest(c.projectBinding()),"ACCESS_CHANGED");
            if(input.contains("workflowRef"))store->workflow(input.at("workflowRef"));
            if(frame.at("type")=="checkpoint"){
                require(frame.size()==2 && frame.at("data").is_object(),"INVALID_CHECKPOINT");
                row["checkpointRevision"]=c.projectRevision();
                row["checkpoint"]=frame.at("data");row["continuation"]=randomId();row["state"]="paused";
                throw EndRun{};
            }
            if(frame.at("type")=="call"){
                require(frame.size()==(frame.contains("effectId")?4:3) && frame.at("args").is_object(),"FRAME_INVALID");
                const auto op=frame.at("op").get<std::string>();
                if(op=="python.find" || op=="python.describe"){
                    require(frame.at("args").value("view","")!="workflows","INVALID_ACTION");
                    return c.describe(frame.at("args"),op=="python.find");
                }
                if(op=="python.review.sheet" || op=="python.review.frame") {
                    require(c.media->size()<8,"LIMIT_EXCEEDED");
                    return reviewSheet(c,sheets,op,frame.at("args"),[&](const Json& call){return business(c,*store,row,call,true);});
                }
            } else require(frame.at("type")=="batch" && frame.size()==(frame.contains("effectId")?3:2),"FRAME_INVALID");
            return business(c,*store,row,frame);
        };
        logEvent("PY_RUNTIME",row,start);
        auto terminal=runIsolated(launch,handle,cancelled,c.shortLived,[&] {
            checkTarget(c,input,false);
            require(row.at("binding")==requestDigest(c.projectBinding()),"ACCESS_CHANGED");
            if(input.contains("workflowRef"))store->workflow(input.at("workflowRef"));
            if(resume)require(launch.contains("checkpoint") && row.at("checkpointRevision")==c.projectRevision(),"STALE_CONTINUATION");
        });
        if(terminal.at("type")=="error")workerError(row,terminal);
        else {row["state"]="succeeded";row["output"]=terminal.at("output");}
    } catch(const EndRun&) {
    } catch(const std::exception& e) {
        const auto code=dynamic_cast<const Error*>(&e)?std::string(e.what()):"SCRIPT_INVALID";
        if(!owned)return failed(c,p,code);
        nativeError(row,code,"dispatch");
        if(auto error=dynamic_cast<const ArgumentError*>(&e);error && !error->pointer.empty())
            row["error"]["argumentPath"]=error->pointer;
    }
    try {
        if(owned){
            store->update(row);
            logEvent(row.at("state")=="paused"?"PY_PAUSE":"PY_END",row,start);
            return responseFor(row);
        }
    }catch(const std::exception&){}
    auto result=failed(c,p,"PROGRAM_UNKNOWN","receipt");
    result["state"]="unknown";result["error"]["writeState"]="unknown";result["error"]["nextAction"]="status";
    return result;
}
}
