#include "ProgramRunner.h"
#include "PythonSession.h"
#include "ProgramJournal.h"
#include "OperationCatalog.h"
#include <memory>

namespace manduo::program {
Json execute(Catalog& catalog,const std::string& entry,const Json& program) {
    if(entry=="manduo_find" || entry=="manduo_describe") return catalog.describe(program,entry=="manduo_find");
    require(entry=="manduo_read" || entry=="manduo_run" || entry=="manduo_check","UNKNOWN_TOOL");
    if(program.contains("scriptVersion"))return python::executeScript(catalog,entry,program);
    require(matches(schema(),program),"INVALID_PROGRAM");
    require(program.at("catalogRev")==catalog.revision,"STALE_CATALOG");
    require(program.value("rulesRev",catalog.rulesRevision)==catalog.rulesRevision,"STALE_RULES");
    require(!program.contains("callContext") && !program.contains("continuation"),"UNSUPPORTED_CONTEXT");
    const auto& steps=program.at("steps");
    Json result={{"programId",program.at("programId")},{"catalogRev",catalog.revision},{"state","checked"},
                 {"steps",Json::array()},{"output",nullptr}};
    auto& summary=result.at("steps");
    Expressions expr;
    bool writes=false,opens=false,host=false;
    struct Step {const Operation* op; const Json* constant;};
    std::vector<Step> plan;
    plan.reserve(steps.size());
    std::string id;
    bool uncertain=false,pending=false,hadFailure=false,prepared=false;
    const bool independent=program.value("onError","stop")=="continueIndependent";
    std::unique_ptr<Journal> journal;
    try {
        for(const auto& step:steps) {
            id=step.at("id").get<std::string>();
            require(!expr.defined.contains(id),"DUPLICATE_STEP");
            expr.dependencies.clear();
            if(step.contains("when")) {
                expr.validate(step.at("when")).expect(Json::value_t::boolean);
            }
            const Operation* op=nullptr;
            const Json* constant=nullptr;
            Json status={{"id",id},{"state","checked"}};
            if(step.contains("op")) {
                op=&catalog.resolve(step.at("op").get<std::string>());
                const auto& raw=step.at("args");
                constant=expr.validateArguments(raw);
                const auto& args=constant?*constant:raw;
                op->check(args,!constant);
                if(args.contains("skillId") && (op->name=="manduo_attach_music" ||
                   op->name=="manduo_patch_captions" || op->name=="manduo_read_source_frames"))
                    require(program.contains("rulesRev"),"RULES_REV_REQUIRED");
                if(op->effect==Effect::Job && args.contains("async") && args.at("async")!=false) {
                    require(!catalog.shortLived,"ASYNC_OWNER_REQUIRED");
                    require(&step==&steps.back(),"ASYNC_MUST_BE_LAST");
                }
                require(catalog.authorized(args),"DIRECTORY_NOT_AUTHORIZED");
                const auto effect=op->effective(args);
                writes|=effect!=Effect::Read;
                opens|=effect==Effect::Open;
                host|=effect==Effect::Host;
                require(entry!="manduo_read" || !writes,"READ_ONLY");
                status["op"]=step.at("op");
                status["effect"]=effectName(effect);
            } else expr.validate(step.at("let"));
            if(independent) require(expr.dependencies.empty() && (!op || status.at("effect")==effectName(Effect::Read)),
                                    "INDEPENDENCE_NOT_PROVEN");
            status["dependencies"]=expr.dependencies;
            summary.push_back(std::move(status));
            plan.push_back({op,constant});
            expr.defined.insert(id);
        }
        id.clear();
        expr.validate(program.at("return"));
        require(!catalog.prepareSession || !opens,"AMBIGUOUS_PROJECT");
        require((!opens && !host) || steps.size()==1,"OPEN_MUST_BE_INDEPENDENT");
        if(entry=="manduo_check") return result;
        for(size_t i=0;i<steps.size();++i) {
            auto& info=summary.at(i);
            const auto& step=steps.at(i);
            id=step.at("id").get<std::string>();
            if(catalog.cancelled && catalog.cancelled()) throw Error("CANCELLED");
            if(step.contains("when") && !boolean(expr.eval(step.at("when")))) {
                info["state"]="skipped";
                continue;
            }
            Json value;
            if(const auto* op=plan[i].op) {
                // Only borrow schema-checked values from this immutable program.
                // A computed value must still pass the real operation schema.
                Json evaluated;
                const auto* input=plan[i].constant;
                if(!input) {
                    evaluated=expr.eval(step.at("args"));
                    op->check(evaluated,false);
                    input=&evaluated;
                }
                const auto& args=*input;
                require(catalog.authorized(args),"DIRECTORY_NOT_AUTHORIZED");
                const auto effect=op->effective(args);
                require(entry!="manduo_read" || effect==Effect::Read,"READ_ONLY");
                if(catalog.prepareSession && !prepared) {
                    catalog.prepareSession();
                    prepared=true;
                }
                if(effect!=Effect::Read) {
                    if(!journal) journal=catalog.admit(program,opens || host);
                    journal->executing(id,args,catalog.requestId(*op,args));
                    uncertain=true;
                }
                value=op->execute(args);
                require(value.is_object(),"INVALID_NATIVE_RESULT");
                if(!value.value("ok",true)) {
                    auto native=value.value("error",Json::object());
                    if(!native.is_object()) native=Json::object();
                    result["error"]={{"nativeCode",value.value("conflictCode",native.value("code",value.value("code","UNKNOWN")))},
                                     {"message",native.value("message",value.value("message","Operation failed"))}};
                    result["error"]["native"]=value;
                    info["error"]=result["error"]["nativeCode"];
                    if(uncertain) journal->complete(id,"failed",value);
                    uncertain=false;
                    if(independent && effect==Effect::Read) {
                        info["state"]="failed";
                        result["error"]["code"]="NATIVE_ERROR";
                        result["error"]["stepId"]=id;
                        hadFailure=true;
                        continue;
                    }
                    throw Error("NATIVE_ERROR");
                }
                for(const auto* key:{"receiptId","receiptRef","revision","taskId","jobId","runId"})
                    if(value.contains(key)) info[key]=value.at(key);
                pending=effect==Effect::Job && value.value("async",false) && !value.value("done",false);
                if(uncertain) journal->complete(id,pending?"pending":"succeeded",value);
                uncertain=false;
            } else value=expr.eval(step.at("let"));
            info["state"]=pending?"pending":"succeeded";
            expr.store(id,std::move(value));
        }
        id.clear();
        result["output"]=expr.finish(program.at("return"));
        result["state"]=hadFailure?"failed":pending?"pending":"succeeded";
    } catch(const std::exception& e) {
        const auto* typed=dynamic_cast<const Error*>(&e);
        const auto code=typed ? std::string(typed->what()) : "OPERATION_EXCEPTION";
        result["state"]=uncertain || code=="PROGRAM_UNKNOWN" ? "unknown" : code=="CANCELLED" ? "cancelled" : "failed";
        result["error"]["code"]=code;
        result["error"]["stepId"]=id;
        const bool kept=result["error"].contains("message") && result["error"]["message"].is_string()
            && !result["error"]["message"].get_ref<const std::string&>().empty();
        if(const auto* bad=dynamic_cast<const ArgumentError*>(&e); bad && !bad->pointer.empty()) {
            result["error"]["argumentPath"]=bad->pointer;
            if(!kept) result["error"]["message"]="Invalid argument at "+bad->pointer;
        } else if(!kept) {
            const auto detail=typed ? typed->detail : clipUtf8(e.what(),500);
            result["error"]["message"]=explain(code,detail).at("message");
        }
        result["error"]["nextAction"]=explain(code).at("nextAction");
        for(auto& step:summary) if(step.at("state")=="checked") step["state"]=step.at("id")==id ? result.at("state") : Json("notStarted");
    }
    if(journal && !uncertain) {
        try { journal->settle(); }
        catch(const std::exception&) {
            result["state"]="unknown";
            auto explained=explain("PROGRAM_UNKNOWN");
            result["error"]={{"code","PROGRAM_UNKNOWN"},{"stepId",id},
                             {"message",explained.at("message")},{"nextAction",explained.at("nextAction")}};
        }
    }
    return result;
}
}
