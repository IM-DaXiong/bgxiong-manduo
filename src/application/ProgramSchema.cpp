#include "OperationCatalog.h"
#include "contracts.h"
#include <algorithm>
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
static bool matchesIn(const Json& s,const Json& v,bool allowExpr,std::string* pointer,const Json* document) {
    auto matches=[document](const Json& rule,const Json& input,bool expr=false) {
        return matchesIn(rule,input,expr,nullptr,document);
    };
    // Report only names from the public schema and array indices. Alternative
    // branches and unknown keys never echo arbitrary input in diagnostics.
    auto failAt=[&](const std::string& field) {
        if(pointer) pointer->insert(0,(Json::json_pointer{} / field).to_string());
        return false;
    };
    if(allowExpr && expression(v)) {
        if(v.contains("$literal")) return matchesIn(s,v.at("$literal"),false,pointer,document);
        return true;
    }
    if(s.contains("$ref")) {
        static const auto edits=Json::parse(editBatchSchemaText);
        const auto ref=s.at("$ref").get<std::string>();
        if(!ref.starts_with("#/")) return false;
        const Json::json_pointer path(ref.substr(1));
        const auto& root=document ? *document : edits;
        return root.contains(path) && matchesIn(root.at(path),v,allowExpr,pointer,document);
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
        if(v.size()<s.value("minProperties",size_t(0))) return false;
        if(s.contains("properties") || s.contains("propertyNames") || s.contains("additionalProperties")) {
            for(const auto& [key,value]:v.items()) {
                if(s.contains("propertyNames") && !matches(s.at("propertyNames"),key)) return false;
                if(s.contains("properties") && s.at("properties").contains(key)) {
                    if(!matchesIn(s.at("properties").at(key),value,allowExpr,pointer,document)) return failAt(key);
                } else if(s.contains("additionalProperties")) {
                    const auto& additional=s.at("additionalProperties");
                    if(additional.is_boolean() ? !additional.get<bool>() : !matches(additional,value,allowExpr)) return false;
                }
            }
        }
    } else if(v.is_array()) {
        if(v.size()<s.value("minItems",size_t(0)) || v.size()>s.value("maxItems",SIZE_MAX)) return false;
        if(s.contains("items")) for(size_t i=0;i<v.size();++i)
            if(!matchesIn(s.at("items"),v.at(i),allowExpr,pointer,document)) return failAt(std::to_string(i));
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
bool matchesValue(const Json& s,const Json& v,bool allowExpr,std::string* pointer) {
    return matchesIn(s,v,allowExpr,pointer,&s==&schema() ? &s : nullptr);
}
bool matches(const Json& s,const Json& v,bool allowExpr) {
    return matchesValue(s,v,allowExpr,nullptr);
}
void validateProgramEnvelope(const std::string& entry,const Json& p) {
    require(p.is_object(),"INVALID_PROGRAM");
    require(p.contains("programVersion") && p.at("programVersion").is_number_integer()
            && p.at("programVersion")==2,"UNSUPPORTED_PROGRAM_VERSION");
    require(matches(schema(),p),"INVALID_PROGRAM");
    auto checkText=[](const Json& object,const char* key,size_t limit) {
        if(!object.contains(key)) return;
        const auto& text=object.at(key).get_ref<const std::string&>();
        require(text.size()<=limit && text.find_first_not_of(" \t\n\r")!=std::string::npos,"INVALID_PROGRAM");
    };
    for(auto key:{"catalogRev","rulesRev","cursor","targetRef","requestDigest","runRef","continuation","expectedSourceDigest"})
        checkText(p,key,512);
    checkText(p,"programId",128);
    checkText(p,"name",256);
    if(p.contains("bindings")) for(const auto& binding:p.at("bindings"))
        for(auto key:{"targetRef","catalogRev","rulesRev"}) checkText(binding,key,512);
    auto checkWorkflow=[&](const Json& ref) {
        checkText(ref,"id",256);
        checkText(ref,"digest",512);
    };
    for(auto key:{"workflowRef","baseWorkflowRef"}) if(p.contains(key)) checkWorkflow(p.at(key));
    for(auto key:{"ids","symbols"}) if(p.contains(key)) for(const auto& id:p.at(key))
        require(id.get_ref<const std::string&>().find_first_not_of(" \t\n\r")!=std::string::npos,"INVALID_PROGRAM");
    if(!p.contains("action")) {
        require(entry==(p.contains("view") ? "manduo_describe" : "manduo_find"),"INVALID_PROGRAM");
        return;
    }
    const auto& action=p.at("action");
    if(action!="execute") {
        const bool read=action=="status" || action=="page";
        require(entry==(read ? "manduo_read" : "manduo_run"),"INVALID_PROGRAM");
        return;
    }
    require(entry=="manduo_check" || entry=="manduo_read" || entry=="manduo_run","INVALID_PROGRAM");
    const auto& payload=p.at("payload");
    if(p.at("kind")=="python") {
        checkText(payload,"sdkRev",512);
        if(payload.contains("workflowRef")) checkWorkflow(payload.at("workflowRef"));
        if(payload.contains("source")) {
            const auto& source=payload.at("source").get_ref<const std::string&>();
            require(source.size()<=schema().at("x-limits").at("sourceBytes").get<size_t>()
                    && source.find('\0')==std::string::npos
                    && source.find_first_not_of(" \r\n\t")!=std::string::npos,"INVALID_PROGRAM");
        }
        return;
    }
    require(p.at("bindings").contains(payload.at("binding").get<std::string>()),"INVALID_PROGRAM");
    std::set<std::string> ids;
    for(const auto& step:payload.at("steps"))
        require(ids.insert(step.at("id").get<std::string>()).second,"PROGRAM_DUPLICATE_STEP");
}
} // namespace manduo::program
