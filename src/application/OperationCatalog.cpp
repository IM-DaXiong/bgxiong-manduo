#include "OperationCatalog.h"
#include "PythonRunStore.h"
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
static bool matchesValue(const Json& s,const Json& v,bool allowExpr,std::string* pointer) {
    // Report only names from the public schema and array indices. Alternative
    // branches and unknown keys never echo arbitrary input in diagnostics.
    auto failAt=[&](const std::string& field) {
        if(pointer) pointer->insert(0,(Json::json_pointer{} / field).to_string());
        return false;
    };
    if(allowExpr && expression(v)) {
        if(v.contains("$literal")) return matchesValue(s,v.at("$literal"),false,pointer);
        return true;
    }
    if(s.contains("$ref")) {
        static const auto edits=Json::parse(editBatchSchemaText);
        const auto ref=s.at("$ref").get<std::string>();
        return ref.starts_with("#/") && matchesValue(edits.at(Json::json_pointer(ref.substr(1))),v,allowExpr,pointer);
    }
    if(s.contains("type") && !typeMatches(s.at("type"),v)) return false;
    if(s.contains("const") && (v!=s.at("const") || v.is_number_float()!=s.at("const").is_number_float())) return false;
    if(s.contains("enum") && std::find(s.at("enum").begin(),s.at("enum").end(),v)==s.at("enum").end()) return false;
    if(s.contains("not") && matches(s.at("not"),v,allowExpr)) return false;
    if(s.contains("allOf")) for(auto& part:s.at("allOf"))
        if(!matches(part,v,allowExpr)) return false;
    if(s.contains("if") && matches(s.at("if"),v,false) && s.contains("then") && !matches(s.at("then"),v,allowExpr)) return false;
    for(auto key:{"oneOf","anyOf"}) if(s.contains(key)) {
        size_t count=0;
        const auto op=v.find("op");
        for(const auto& part:s.at(key)) {
            // Edit batches have many alternatives with a literal op. Only
            // skip provably disjoint branches. Computed selectors, $refs and
            // overlapping alternatives still use the full matcher.
            if(op!=v.end() && op->is_string() && !part.contains("$ref")) {
                const auto props=part.find("properties");
                if(props!=part.end()) {
                    const auto tag=props->find("op");
                    if(tag!=props->end() && !tag->contains("$ref") && tag->contains("const")
                       && tag->at("const")!=*op) continue;
                }
            }
            if(matches(part,v,allowExpr)) ++count;
        }
        if(!count || (key==std::string_view("oneOf") && count!=1)) return false;
    }
    if(v.is_object()) {
        if(s.contains("required")) for(const auto& field:s.at("required"))
            if(!v.contains(field.get<std::string>())) return failAt(field.get_ref<const std::string&>());
        if(s.contains("properties")) for(auto& [key,value]:v.items()) {
            const auto& props=s.at("properties");
            if(props.contains(key)) {
                if(!matchesValue(props.at(key),value,allowExpr,pointer)) return failAt(key);
            } else if(!s.value("additionalProperties",true)) return false;
        }
    } else if(v.is_array()) {
        if(v.size()<s.value("minItems",size_t(0)) || v.size()>s.value("maxItems",SIZE_MAX)) return false;
        if(s.contains("items")) for(size_t i=0;i<v.size();++i)
            if(!matchesValue(s.at("items"),v.at(i),allowExpr,pointer)) return failAt(std::to_string(i));
    } else if(v.is_number()) {
        if(s.contains("minimum") && v<s.at("minimum")) return false;
        if(s.contains("maximum") && v>s.at("maximum")) return false;
    } else if(v.is_string()) {
        const auto& text=v.get_ref<const std::string&>();
        if(s.contains("minLength") || s.contains("maxLength")) {
            const auto length=static_cast<size_t>(std::count_if(text.begin(),text.end(),[](unsigned char b){ return (b&0xc0)!=0x80; }));
            if(length<s.value("minLength",size_t(0)) || length>s.value("maxLength",SIZE_MAX)) return false;
        }
        if(s.contains("pattern")) {
            if(s.at("pattern")=="^[A-Za-z_][A-Za-z0-9_-]*$") {
                if(text.empty() || text.front()=='-' || std::isdigit(static_cast<unsigned char>(text.front())) ||
                   text.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")!=std::string::npos) return false;
            } else if(!std::regex_match(text,std::regex(s.at("pattern").get<std::string>()))) return false;
        }
    }
    return true;
}
bool matches(const Json& s,const Json& v,bool allowExpr) {
    return matchesValue(s,v,allowExpr,nullptr);
}
void Operation::check(const Json& args,bool isStatic) const {
    std::string pointer;
    if(!args.is_object() || expression(args) || !matchesValue(schema,args,isStatic,&pointer))
        throw ArgumentError(std::move(pointer));
    if(effect==Effect::Open && name!="manduo_import_directory") require(args.at("path").is_string() && !args.at("path").get_ref<const std::string&>().empty(),"INVALID_PATH");
    for(auto field:{"runId","skillId","workspaceId","projectId","sequenceId","action","mode","accountId","selectionRef"})
        if(args.contains(field)) require(!expression(args.at(field)),"DYNAMIC_SCOPE");
    if(args.contains("workspace")) {
        auto& workspace=args.at("workspace");
        require(workspace.is_object() && !expression(workspace),"INVALID_ARGUMENTS");
        for(auto& field:workspace) require(field.is_string(),"INVALID_ARGUMENTS");
    }
    if((name=="manduo_preview_edit" || name=="manduo_commit_edit") && args.contains("batch")) {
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
    if(!revision.empty() && scope==sealedScope)return;
    // Bind the same canonical JSON bytes as [scope,schema,rulesRev,...rows].
    // Permissions and project changes only replace the first element. A profile
    // change rebuilds this catalog, and a rule change clears revision first.
    if(revision.empty()) {
        rulesRevision=project::sha256Bytes(rules.dump());
        signatureTail=","+schema().dump()+","+Json(rulesRevision).dump();
        for(const auto& [name,entry]:operations) {
            auto row=Json::array({name,effectName(entry.effect),entry.description}).dump();
            row.back()=',';
            signatureTail+=","+row+entry.schema.dump()+"]";
        }
        signatureTail+="]";
    }
    revision=project::sha256Bytes("["+Json(scope).dump()+signatureTail);
    sealedScope=scope;
}
static const Json& findInput() {
    static const auto input=Json::parse(R"({"type":"object","properties":{"query":{"type":"string"},"cursor":{"type":"string"},"limit":{"type":"integer","minimum":1},"effect":{"enum":["read","open","preview","commit","mixed","workspace","job"]},"target":{"enum":["host","project","workspace"]}},"additionalProperties":false})");
    return input;
}
static const Json& schemaExamples() {
    static const auto examples=Json::parse(R"({
      "manduo_dump_sequence":{"id":"range","op":"manduo_dump_sequence","args":{"range":{"beginFrame":0,"endFrame":25}}},
      "manduo_transcribe_source":{"id":"draft","op":"manduo_transcribe_source","args":{"scope":"range","clipId":"clip-1","expectedRevision":0,"beginFrame":0,"endFrame":25}},
      "manduo_read_source_audio":{"id":"audio","op":"manduo_read_source_audio","args":{"assetVersionId":"av-1","durationSec":2}},
      "manduo_read_source_frames":{"id":"frames","op":"manduo_read_source_frames","args":{"assetVersionId":"av-1","frames":[0]}}
    })");
    return examples;
}
static const Json& describeInput() {
    static const auto input=Json::parse(R"({"type":"object","properties":{"view":{"enum":["version","schema","rules"]},"cursor":{"type":"string"},"limit":{"type":"integer","minimum":1},"ids":{"type":"array","items":{"type":"string","minLength":1}}},"required":["view"],"additionalProperties":false})");
    return input;
}
Json Catalog::describe(const Json& args,bool find) const {
    if(args.contains("view") && args.at("view")=="workflows")return python::workflows(*this,args);
    const bool py=args.contains("view") && args.at("view")=="python";
    if(py) {
        auto q=args;
        if(find)q.erase("view"); else q["view"]="schema";
        if(q.contains("symbols")) {
            require(!find && q.at("symbols").is_array() && !q.contains("ids"),"INVALID_ARGUMENTS");
            auto& ids=q["ids"]=Json::array();
            for(auto& value:q.at("symbols")){
                require(value.is_string(),"INVALID_ARGUMENTS");
                auto name=value.get<std::string>();
                if(name.starts_with("ops."))name.erase(0,4);
                ids.push_back(name);
            }
            q.erase("symbols");
        }
        require(matches(find?findInput():describeInput(),q),"INVALID_ARGUMENTS");
    } else require(matches(find?findInput():describeInput(),args),"INVALID_ARGUMENTS");
    auto ids=args.value("ids",std::vector<std::string>{});
    if(py && args.contains("symbols")) for(const auto& value:args.at("symbols")) {
        auto name=value.get<std::string>();
        ids.push_back(name.starts_with("ops.")?name.substr(4):name);
    }
    for(auto& id:ids) resolve(id);
    Json out={{"catalogRev",revision},{"programVersion",1},{"rulesRev",rulesRevision},{"limits",schema().at("x-limits")}};
    if(!find && args.at("view")=="version") {
        require(!args.contains("cursor"),"INVALID_CURSOR");
        out["python"]=python::capabilities();
        try {
            out["python"]["workflowRev"]=python::RunStore::version(*this);
        } catch(const std::exception&) {
            // Corruption of optional script storage must not disable legacy discovery.
            out["python"]["workflowRev"]=nullptr;
        }
        return out;
    }
    if(!find && args.at("view")=="rules") { require(!args.contains("cursor"),"INVALID_CURSOR"); out["rules"]=rules; return out; }
    const std::string q=args.value("query","");
    Json query=args;
    query.erase("cursor");
    auto token=[&](const std::string& op) {
        return project::sha256Bytes(Json::array({revision,query,op}).dump());
    };
    bool skipping=args.contains("cursor");
    const auto limit=args.value("limit",SIZE_MAX);
    size_t bytes=0;
    auto& records=out["operations"]=Json::array();
    for(const auto& [name,entry]:operations) {
        if(!ids.empty() && std::find(ids.begin(),ids.end(),name)==ids.end()) continue;
        if(name.find(q)==std::string::npos && entry.description.find(q)==std::string::npos) continue;
        if(args.contains("effect") && effectName(entry.effect)!=args.at("effect").get<std::string>()) continue;
        if(args.contains("target")) {
            const auto kinds=targetKinds(entry);
            const auto want=args.at("target").get<std::string>();
            if(std::find(kinds.begin(),kinds.end(),want)==kinds.end()) continue;
        }
        if(skipping) {
            if(token(name)!=args.at("cursor").get<std::string>()) continue;
            skipping=false;
        }
        Json row={{"operationId",name},{"description",entry.description},{"effect",effectName(entry.effect)}};
        if(!find) {
            row["inputSchema"]=entry.schema;
            row["result"]={{"data","output"},{"status","state"},{"failure","error.nativeCode"}};
        }
        if(py) {
            row["symbol"]="ops."+name;
            row["signature"]="ops."+name+"(*, effect_id=None, **args)";
            row["example"]="ops.call('"+name+"', args"+(entry.effect==Effect::Read?"":", effect_id='step-1'")+")";
            row["requiresEffectId"]=entry.effect!=Effect::Read;
            row["requiresTarget"]=targetKinds(entry);
            out["apiRev"]=python::apiRev;
        }
        if(!find && args.value("view","")=="schema" && schemaExamples().contains(name))
            row["example"]=schemaExamples().at(name);
        bytes+=row.dump().size();
        if(!records.empty() && (bytes>256*1024 || records.size()>=limit)) {
            out["nextCursor"]=token(name);
            break;
        }
        records.push_back(std::move(row));
    }
    require(!skipping,"INVALID_CURSOR");
    return out;
}
Json tools(bool scripts) {
    Json result=Json::array();
    auto add=[&](const char* name,const char* desc,const Json& input,bool ro=true) {
        result.push_back({{"name",name},{"description",desc},{"inputSchema",input},{"annotations",{{"readOnlyHint",ro}}}});
    };
    add("manduo_find","List visible operations by optional query.",findInput());
    add("manduo_describe","Read current revisions, schemas or rules.",describeInput());
    add("manduo_check","Statically check all steps without execution.",schema());
    add("manduo_read","Evaluate a read-only program.",schema());
    add("manduo_run","Run an ordered program against the authorized session.",schema(),false);
    if(scripts) {
        result.at(1)["description"]="Read revisions, schemas or rules. Use view=version for python.ready and view=python for SDK signatures.";
        result.at(2)["description"]="Check a Python script or JSON steps without executing operations. Dynamic calls are checked at run time.";
        result.at(3)["description"]="Prefer Python for conditional reads and paging. Choose JSON for short or fixed reads. Read-only.";
        result.at(4)["description"]="Prefer Python for adaptive workflows. Choose JSON for fixed steps. Both use the authorized session and require approval for protected actions.";
        result.at(0)["inputSchema"]["properties"]["view"]={{"enum",{"python","workflows"}}};
        auto& props=result.at(1)["inputSchema"]["properties"];
        props["query"]={{"type","string"}};
        props["view"]["enum"].push_back("python");props["view"]["enum"].push_back("workflows");
        props["symbols"]=props.at("ids");
        for(size_t i=2;i<5;++i){
            auto ext=python::scriptSchema();
            ext["properties"]["action"]["enum"]=i==2?Json::array({"execute"}):i==3?
                Json::array({"execute","status","page"}):Json::array({"execute","resume","cancel","workflow.save","workflow.retire"});
            result.at(i)["inputSchema"]={{"type","object"},{"oneOf",Json::array({ext,schema()})}};
        }
    }
    return {{"tools",std::move(result)}};
}
}
