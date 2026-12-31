#include "ProgramRunner.h"
#include "ProgramJournal.h"
#include <memory>

namespace manduo::program {
Json execute(Catalog& catalog,const std::string& entry,const Json& program) {
    if(entry=="manduo_find" || entry=="manduo_describe") return catalog.describe(program,entry=="manduo_find");
    require(entry=="manduo_read" || entry=="manduo_run" || entry=="manduo_check","UNKNOWN_TOOL");
    require(matches(schema(),program),"INVALID_PROGRAM");
    require(program.at("catalogRev")==catalog.revision,"STALE_CATALOG");
    require(program.value("rulesRev","none")=="none","STALE_RULES");
    require(!program.contains("callContext") && !program.contains("continuation"),"UNSUPPORTED_CONTEXT");
    const auto& steps=program.at("steps");
    Json result={{"programId",program.at("programId")},{"catalogRev",catalog.revision},{"state","checked"},
                 {"steps",Json::array()},{"output",nullptr}};
    auto& summary=result.at("steps");
    Expressions expr;
    bool writes=false,opens=false;
    std::vector<const Operation*> plan;
    std::string id;
    bool uncertain=false;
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
            Json status={{"id",id},{"state","checked"}};
            if(step.contains("op")) {
                op=&catalog.resolve(step.at("op").get<std::string>());
                const auto& args=step.at("args");
                expr.validate(args).expect(Json::value_t::object);
                op->check(args,true);
                require(catalog.authorized(args),"DIRECTORY_NOT_AUTHORIZED");
                writes|=op->effect!=Effect::Read;
                opens|=op->effect==Effect::Open;
                require(entry!="manduo_read" || !writes,"READ_ONLY");
                status["op"]=step.at("op");
                status["effect"]=op->effectName();
            } else expr.validate(step.at("let"));
            status["dependencies"]=expr.dependencies;
            summary.push_back(std::move(status));
            plan.push_back(op);
            expr.defined.insert(id);
        }
        id.clear();
        expr.validate(program.at("return"));
        require(!opens || steps.size()==1,"OPEN_MUST_BE_INDEPENDENT");
        require(program.value("onError","stop")=="stop","INDEPENDENCE_NOT_PROVEN");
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
            if(const auto* op=plan[i]) {
                auto args=expr.eval(step.at("args"));
                op->check(args,false);
                require(catalog.authorized(args),"DIRECTORY_NOT_AUTHORIZED");
                if(op->effect!=Effect::Read) {
                    if(!journal) journal=catalog.admit(program,opens);
                    journal->executing(id,args);
                    uncertain=true;
                }
                value=op->execute(args);
                if(!value.value("ok",false)) {
                    const auto native=value.value("error",Json::object());
                    result["error"]={{"nativeCode",value.value("conflictCode",native.value("code",value.value("code","UNKNOWN")))},
                                     {"message",native.value("message",value.value("message","Operation failed"))}};
                    if(uncertain) journal->complete(id,"failed",value);
                    uncertain=false;
                    throw Error("NATIVE_ERROR");
                }
                for(const auto* key:{"receiptId","receiptRef","revision","taskId"})
                    if(value.contains(key)) info[key]=value.at(key);
                if(uncertain) journal->complete(id,"succeeded",value);
                uncertain=false;
            } else value=expr.eval(step.at("let"));
            info["state"]="succeeded";
            expr.account(value);
            expr.values.emplace(id,std::move(value));
        }
        id.clear();
        auto output=expr.eval(program.at("return"));
        expr.account(output);
        result["output"]=std::move(output);
        result["state"]="succeeded";
    } catch(const std::exception& e) {
        const auto code=dynamic_cast<const Error*>(&e) ? std::string(e.what()) : "OPERATION_EXCEPTION";
        result["state"]=uncertain || code=="PROGRAM_UNKNOWN" ? "unknown" : code=="CANCELLED" ? "cancelled" : "failed";
        result["error"]["code"]=code;
        result["error"]["stepId"]=id;
        for(auto& step:summary) if(step.at("state")=="checked") step["state"]=step.at("id")==id ? result.at("state") : Json("notStarted");
    }
    if(journal && !uncertain) {
        try { journal->settle(); }
        catch(const std::exception&) {
            result["state"]="unknown";
            result["error"]={{"code","PROGRAM_UNKNOWN"},{"stepId",id}};
        }
    }
    return result;
}
}
