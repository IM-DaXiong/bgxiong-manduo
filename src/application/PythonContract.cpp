#include "PythonSession.h"
#include "OperationCatalog.h"
#include "project/Sha256.h"
#include "contracts.h"
#include <charconv>
#include <limits>

namespace manduo::program::python {
const Json& scriptSchema() {
    static const Json spec=[]{
        auto row=Json::parse(pythonSchemaText);
        row.at("properties").erase("callContext");
        return row;
    }();
    return spec;
}
void validate(const std::string& entry,const Json& p) {
    require(matches(scriptSchema(),p),"SCRIPT_INVALID");
    auto a=p.at("action").get<std::string>();
    require(p.at("programId").get_ref<const std::string&>().size()<=256,"LIMIT_EXCEEDED");
    require(entry=="manduo_run" || entry=="manduo_read" || entry=="manduo_check","UNKNOWN_TOOL");
    std::set<std::string> keys{"scriptVersion","action","programId"};
    if(a=="execute") {
        keys.insert({"language","source","workflowRef","inputs","catalogRev","apiRev","rulesRev","target"});
        if(p.contains("source")) require(p.at("source").get_ref<const std::string&>().size()<=maxSource,"LIMIT_EXCEEDED");
        require(p.at("apiRev")==apiRev,"API_STALE");
    } else if(a=="status"||a=="page") {
        require(entry=="manduo_read","INVALID_ACTION");
        if(a=="page") keys.insert({"runRef","cursor"});
        else if(p.contains("runRef")) keys.insert("runRef");
        else keys.insert({"target","requestDigest"});
    } else {
        require(entry=="manduo_run","INVALID_ACTION");
        if(a=="resume") keys.insert({"runRef","continuation","expectedRevision"});
        else if(a=="cancel") keys.insert("runRef");
        else if(a=="workflow.save") keys.insert({"runRef","name","inputSchema","expectedSourceDigest","baseWorkflowRef"});
        else if(a=="workflow.retire") keys.insert("workflowRef");
        else throw Error("INVALID_ACTION");
    }
    for(const auto& [key,v]:p.items()) require(keys.contains(key),"UNKNOWN_FIELD");
    for(auto ref:{"workflowRef","baseWorkflowRef"}) if(p.contains(ref)) {
        const auto& w=p.at(ref);
        require(w.size()==3 && w.contains("id") && w.at("id").is_string() && !w.at("id").get_ref<const std::string&>().empty()
            && w.contains("version") && w.at("version").is_number_integer() && w.at("version")>=1
            && w.contains("digest") && w.at("digest").is_string(),"WORKFLOW_INVALID");
    }
    if(p.contains("target")) {
        const auto& t=p.at("target");
        require(t==Json{{"kind","host"}} || (t.size()==2 && t.contains("kind") && (t.at("kind")=="project" || t.at("kind")=="workspace")
            && t.contains("id") && t.at("id").is_string() && !t.at("id").get_ref<const std::string&>().empty()),"TARGET_INVALID");
    }
    require(p.dump().size()<=frameSize,"LIMIT_EXCEEDED");
}
Json capabilities() {
    const auto r=runtime();
    return {{"scriptVersion",1},{"apiRev",apiRev},{"runtimeState",r.at("state")},{"supported",r.at("supported")},
            {"isolation","appcontainer-job"},{"ready",r.at("state")=="ready"},{"component",r.at("component")},
            {"actions",{"execute","status","page","resume","cancel","workflow.save","workflow.retire"}},
            {"limits",{{"sourceBytes",maxSource},{"frameBytes",frameSize},{"resultPageBytes",pageSize},
                       {"batches",maxSteps},{"activeSeconds",60},{"maxConcurrent",2}}}};
}
Json failed(const Catalog& c,const Json& p,const std::string& code,const std::string& phase) {
    return {{"scriptVersion",1},{"apiRev",apiRev},{"catalogRev",c.revision},{"programId",p.contains("programId")&&p.at("programId").is_string()?p.at("programId"):Json("")},
            {"steps",Json::array()},{"state",code=="CANCELLED"?"cancelled":"failed"},
            {"error",{{"code",code},{"phase",phase},{"writeState","none"},{"retryable",code=="RUNTIME_REQUIRED"},
                {"message",explain(code).at("message")},
            {"nextAction",explain(code).at("nextAction")}}}};
}
std::string scopeOf(const Catalog& c) {
    return project::sha256Bytes("manduo-python/v1/"+c.principal+"/"+c.sealedScope);
}
namespace {
std::u16string sortKey(const std::string& s) {
    std::u16string key;
    for(size_t i=0;i<s.size();) {
        unsigned ch=static_cast<unsigned char>(s[i++]);
        int follow=ch<128?0:ch<224?1:ch<240?2:3;
        if(follow) ch&=127>>(follow+1);
        while(follow--) ch=(ch<<6)|(s.at(i++)&63);
        if(ch>=0x10000) {ch-=0x10000;key.push_back(static_cast<char16_t>(0xd800+(ch>>10)));ch=0xdc00+(ch&1023);}
        key.push_back(static_cast<char16_t>(ch));
    }
    return key;
}
std::string number(double d) {
    if(!d)return "0";
    if(d<0)return "-"+number(-d);
    char buf[64];
    auto r=std::to_chars(buf,buf+sizeof(buf),d,std::chars_format::scientific);
    require(r.ec==std::errc{},"INVALID_NUMBER");
    std::string s(buf,r.ptr);
    auto pos=s.find('e');
    auto exp=std::stoi(s.substr(pos+1));
    s.resize(pos);
    if(exp>=21 || exp< -6)return s+"e"+(exp<0?"":"+")+std::to_string(exp);
    if(s.size()>1)s.erase(1,1);
    if(exp<0)return "0."+std::string(-1-exp,'0')+s;
    if(size_t(exp+1)>=s.size())return s+std::string(exp+1-s.size(),'0');
    return s.insert(exp+1,".");
}
std::string canonical(const Json& j) {
    if(j.is_number_float())return number(j.get<double>());
    if(j.is_number_integer())require(j>=-9007199254740991LL && j<=9007199254740991LL,"INVALID_NUMBER");
    if(!j.is_structured())return j.dump();
    std::string s;
    if(j.is_array()) {
        for(const auto& v:j) {if(!s.empty())s+=',';s+=canonical(v);}
        return "["+s+"]";
    }
    std::map<std::u16string,std::string> keys;
    for(const auto& [k,v]:j.items())keys.emplace(sortKey(k),k);
    for(const auto& [_,k]:keys) {if(!s.empty())s+=',';s+=Json(k).dump()+":"+canonical(j.at(k));}
    return "{"+s+"}";
}
}
std::string requestDigest(const Json& p) {return project::sha256Bytes(canonical(p));}
}
