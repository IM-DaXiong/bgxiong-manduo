#include "OperationCatalog.h"
#include "project/Sha256.h"
#include "contracts.h"
#include <regex>

namespace manduo::program {
const Json& schema() {
    static const auto spec=Json::parse(programSchemaText);
    return spec;
}
static bool typeMatches(const Json& type,const Json& v) {
    if(type.is_array())
        return std::any_of(type.begin(),type.end(),[&](const auto& t){return typeMatches(t,v);});
    if(type=="integer") return v.is_number_integer() && (!v.is_number_unsigned() || v.get<uint64_t>()<=INT64_MAX);
    if(type=="number") return v.is_number();
    return type==v.type_name();
}
// Only the keywords used by the pinned program and native edit contracts.
// Dynamic expressions defer their value checks, never their enclosing shape.
bool matches(const Json& s,const Json& v,bool allowExpr) {
    if(allowExpr && expression(v)) {
        if(v.contains("$literal")) return matches(s,v.at("$literal"),false);
        return true;
    }
    if(s.contains("$ref")) {
        static const auto edits=Json::parse(editBatchSchemaText);
        const auto ref=s.at("$ref").get<std::string>();
        return ref.starts_with("#/") && matches(edits.at(Json::json_pointer(ref.substr(1))),v,allowExpr);
    }
    if(s.contains("type") && !typeMatches(s.at("type"),v)) return false;
    if(s.contains("const") && (v!=s.at("const") || v.is_number_float()!=s.at("const").is_number_float())) return false;
    if(s.contains("enum") && std::find(s.at("enum").begin(),s.at("enum").end(),v)==s.at("enum").end()) return false;
    if(s.contains("not") && matches(s.at("not"),v,allowExpr)) return false;
    for(auto key:{"oneOf","anyOf"}) if(s.contains(key)) {
        size_t count=0;
        for(const auto& part:s.at(key)) if(matches(part,v,allowExpr)) ++count;
        if(!count || (key==std::string_view("oneOf") && count!=1)) return false;
    }
    if(v.is_object()) {
        if(s.contains("required")) for(const auto& field:s.at("required"))
            if(!v.contains(field.get<std::string>())) return false;
        if(s.contains("properties")) for(auto& [key,value]:v.items()) {
            const auto& props=s.at("properties");
            if(props.contains(key)) {
                if(!matches(props.at(key),value,allowExpr)) return false;
            } else if(!s.value("additionalProperties",true)) return false;
        }
    } else if(v.is_array()) {
        if(v.size()<s.value("minItems",size_t(0)) || v.size()>s.value("maxItems",SIZE_MAX)) return false;
        if(s.contains("items")) for(const auto& item:v)
            if(!matches(s.at("items"),item,allowExpr)) return false;
    } else if(v.is_number()) {
        if(s.contains("minimum") && v<s.at("minimum")) return false;
        if(s.contains("maximum") && v>s.at("maximum")) return false;
    } else if(v.is_string()) {
        const auto& text=v.get_ref<const std::string&>();
        if(text.size()<s.value("minLength",size_t(0))) return false;
        if(s.contains("pattern")) {
            if(s.at("pattern")=="^[A-Za-z_][A-Za-z0-9_-]*$") {
                if(text.empty() || text.front()=='-' || std::isdigit(static_cast<unsigned char>(text.front())) ||
                   text.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")!=std::string::npos) return false;
            } else if(!std::regex_match(text,std::regex(s.at("pattern").get<std::string>()))) return false;
        }
    }
    return true;
}
const char* Operation::effectName() const {
    switch(effect) {
        case Effect::Read: return "read";
        case Effect::Open: return "open";
        case Effect::Preview: return "preview";
        case Effect::Commit: return "commit";
    }
    throw Error("UNKNOWN_EFFECT");
}
void Operation::check(const Json& args,bool isStatic) const {
    require(args.is_object() && !expression(args) && matches(schema,args,isStatic),"INVALID_ARGUMENTS");
    if(effect==Effect::Open) require(args.at("path").is_string() && !args.at("path").get_ref<const std::string&>().empty(),"INVALID_PATH");
    if(args.contains("runId")) require(args.at("runId").is_string(),"INVALID_ARGUMENTS");
    if(args.contains("workspace")) {
        auto& workspace=args.at("workspace");
        require(workspace.is_object() && !expression(workspace),"INVALID_ARGUMENTS");
        for(auto& field:workspace) require(field.is_string(),"INVALID_ARGUMENTS");
    }
    if(args.contains("batch")) {
        const auto& batch=args.at("batch");
        require(batch.is_object() && !expression(batch),"INVALID_BATCH");
        for(auto key:{"projectId","sequenceId","requestId"})
            require(batch.at(key).is_string() && !batch.at(key).get_ref<const std::string&>().empty(),"INVALID_BATCH");
        require(batch.at("expectedRevision").is_number_integer(),"INVALID_BATCH");
        if(batch.contains("runId")) require(batch.at("runId").is_string(),"INVALID_BATCH");
    }
}
const Operation& Catalog::resolve(const std::string& name) const {
    auto it=operations.find(name);
    require(it!=operations.end() && it->second.execute,"OPERATION_UNAVAILABLE");
    return it->second;
}
void Catalog::seal(const std::string& scope) {
    Json signature=Json::array({scope,schema()});
    for(auto& [name,entry]:operations)
        signature.push_back(Json::array({name,entry.effectName(),entry.description,entry.schema}));
    revision=project::sha256Bytes(signature.dump());
}
static const Json& findInput() {
    static const auto input=Json::parse(R"({"type":"object","properties":{"query":{"type":"string"}},"additionalProperties":false})");
    return input;
}
static const Json& describeInput() {
    static const auto input=Json::parse(R"({"type":"object","properties":{"view":{"enum":["version","schema","rules"]},"ids":{"type":"array","items":{"type":"string","minLength":1}}},"required":["view"],"additionalProperties":false})");
    return input;
}
Json Catalog::describe(const Json& args,bool find) const {
    require(matches(find?findInput():describeInput(),args),"INVALID_ARGUMENTS");
    auto ids=args.value("ids",std::vector<std::string>{});
    for(auto& id:ids) resolve(id);
    Json out={{"catalogRev",revision},{"programVersion",1},{"rulesRev","none"},{"limits",schema().at("x-limits")}};
    if(!find && args.at("view")=="version") return out;
    if(!find && args.at("view")=="rules") { out["rules"]=Json::array(); return out; }
    const std::string q=args.value("query","");
    auto& records=out["operations"]=Json::array();
    for(const auto& [name,entry]:operations) {
        if(!ids.empty() && std::find(ids.begin(),ids.end(),name)==ids.end()) continue;
        if(name.find(q)==std::string::npos && entry.description.find(q)==std::string::npos) continue;
        Json row={{"operationId",name},{"description",entry.description},{"effect",entry.effectName()}};
        if(!find) row["inputSchema"]=entry.schema;
        records.push_back(std::move(row));
    }
    return out;
}
Json tools() {
    Json result=Json::array();
    auto add=[&](const char* name,const char* desc,const Json& input,bool ro=true) {
        result.push_back({{"name",name},{"description",desc},{"inputSchema",input},{"annotations",{{"readOnlyHint",ro}}}});
    };
    add("manduo_find","List visible operations by optional query.",findInput());
    add("manduo_describe","Read current revisions, schemas or rules.",describeInput());
    add("manduo_check","Statically check all steps without execution.",schema());
    add("manduo_read","Evaluate a read-only program.",schema());
    add("manduo_run","Run an ordered program against the authorized session.",schema(),false);
    return {{"tools",std::move(result)}};
}
}
