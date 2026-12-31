#include "PythonRunStore.h"
#include "project/Sha256.h"
#include <algorithm>

namespace manduo::program::python {
Json workflows(const Catalog& c,const Json& p) {
    auto args=p;args.erase("view");
    for(auto& [k,v]:args.items())require((k=="query" && v.is_string())||(k=="cursor" && v.is_string())||
        (k=="limit" && v.is_number_integer() && v>0),"INVALID_ARGUMENTS");
    auto rows=RunStore(c,false).list();
    args.erase("cursor");
    auto digest=requestDigest(Json::array({c.revision,args,rows}));
    Json out={{"programVersion",1},{"apiRev",apiRev},{"catalogRev",c.revision},{"rulesRev",c.rulesRevision},
              {"workflowRev",RunStore::version(c)},{"workflows",Json::array()}};
    size_t size=0;
    bool skipping=p.contains("cursor");
    for(auto& row:rows) {
        if(row.at("name").get_ref<const std::string&>().find(p.value("query",""))==std::string::npos)continue;
        auto cursor=project::sha256Bytes(digest+row.at("workflowRef").dump());
        if(skipping) {if(p.at("cursor")!=cursor)continue;skipping=false;}
        size+=row.dump().size();
        if(size>pageSize || out["workflows"].size()>=args.value("limit",size_t(50))){out["nextCursor"]=cursor;break;}
        out["workflows"].push_back(std::move(row));
    }
    require(!skipping,"INVALID_CURSOR");return out;
}
static void validateSource(std::string s,const Catalog& c) {
    auto b=c.projectBinding();
    if(b.contains("id"))require(s.find(b.at("id").get<std::string>())==std::string::npos,"WORKFLOW_PRIVATE");
    std::transform(s.begin(),s.end(),s.begin(),[](unsigned char ch){return std::tolower(ch);});
    for(auto token:{"api_key","apikey","authorization","secret","password","bearer ","private key","sk-",
                    ":/","\\","/home/","/users/","file://","accesstoken","credential","cookie"})
        require(s.find(token)==std::string::npos,"WORKFLOW_PRIVATE");
}
static void validateSchema(const Json& s,int depth=0) {
    require(s.is_object() && depth<=8,"WORKFLOW_SCHEMA");
    for(const auto&[k,v]:s.items()) {
        if(k=="properties") {
            require(v.is_object(),"WORKFLOW_SCHEMA");for(const auto& x:v)validateSchema(x,depth+1);
        } else if(k=="items")validateSchema(v,depth+1);
        else if(k=="type")require(v=="string"||v=="boolean"||v=="integer"||v=="number"||v=="array"||v=="object"||v=="null","WORKFLOW_SCHEMA");
        else if(k=="additionalProperties")require(v.is_boolean(),"WORKFLOW_SCHEMA");
        else if(k=="required")require(v.is_array() && std::all_of(v.begin(),v.end(),[](auto& f){return f.is_string();}),"WORKFLOW_SCHEMA");
        else if(k=="enum")require(v.is_array()&&!v.empty(),"WORKFLOW_SCHEMA");
        else if(k=="minimum"||k=="maximum")require(v.is_number(),"WORKFLOW_SCHEMA");
        else throw Error("WORKFLOW_SCHEMA");
    }
}
Json manageWorkflow(const Catalog& c,const Json& p,RunStore& store) {
    auto prior=store.priorManagement(p);
    if(!prior.is_null())return {{"state","succeeded"},{"output",prior}};
    const bool save=p.at("action")=="workflow.save";
    Json info,base;
    if(save) {
        auto run=store.find(p);
        require(run.at("binding")==requestDigest(c.projectBinding()),"ACCESS_CHANGED");
        require(run.at("state")=="succeeded" && p.at("expectedSourceDigest")==run.at("sourceDigest"),"SOURCE_MISMATCH");
        require(p.at("inputSchema").dump().size()<16384 && p.at("name").get_ref<const std::string&>().size()<256,"LIMIT_EXCEEDED");
        validateSchema(p.at("inputSchema"));
        require(matches(p.at("inputSchema"),run.at("input").value("inputs",Json::object())),"WORKFLOW_INPUTS");
        validateSource(run.at("source").get<std::string>(),c);
        validateSource(p.at("inputSchema").dump()+p.at("name").dump(),c);
        if(p.contains("baseWorkflowRef"))base=store.workflow(p.at("baseWorkflowRef"));
        Json ref={{"id",base.is_null()?randomId():base.at("workflowRef").at("id").get<std::string>()},
            {"version",base.is_null()?1:base.at("workflowRef").at("version").get<int>()+1},
            {"digest",requestDigest(Json::array({run.at("source"),p.at("inputSchema"),p.at("name"),apiRev}))}};
        info={{"workflowRef",ref},{"name",p.at("name")},{"apiRev",apiRev},{"sourceDigest",run.at("sourceDigest")},
            {"inputSchema",p.at("inputSchema")},{"source",run.at("source")},{"origin",p.at("runRef")}};
    } else info=store.workflow(p.at("workflowRef"));
    auto ui=confirm(c,{{"kind",p.at("action")},{"name",info.at("name")},{"source",info.at("source")},
        {"previous",base.is_null()?Json(""):base.at("source")},{"schema",info.at("inputSchema").dump(2)},
        {"version",info.at("workflowRef").at("version")},{"digest",info.at("sourceDigest")}});
    if(!ui.value("ok",false)){
        if(ui.value("code","")=="CANCELLED")throw Error("CANCELLED");
        return {{"state","paused"},{"output",{{"requiresConfirmation",true},{"reason","CONFIRMATION_REQUIRED"}}}};
    }
    require(c.scopeCurrent() && c.rulesCurrent(),"ACCESS_CHANGED");
    return {{"state","succeeded"},{"output",store.manage(p,info)}};
}
}
