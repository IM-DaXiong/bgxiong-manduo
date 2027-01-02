#include "application/OperationCatalog.h"
#include <fstream>
#include <iostream>

using namespace manduo::program;
int main(int argc,char** argv) {
    if(argc!=2) return 2;
    std::ifstream input(argv[1]);
    const auto vectors=Json::parse(input);
    const auto& states=schema().at("x-states");
    if(states.size()!=vectors.at("states").size()) return 1;
    for(const auto& item:vectors.at("states"))
        if(states.at(item.at("state").get<std::string>()).at("isError")!=item.at("isError")) return 1;
    for(const auto& name:vectors.at("invalidStates"))
        if(states.contains(name.get<std::string>())) return 1;
    for(auto entry:{"manduo_find","manduo_describe","manduo_check","manduo_read","manduo_run"}) {
        for(auto raw:{"{}","{\"programVersion\":true}","{\"programVersion\":2.0}",
                      "{\"programVersion\":1}","{\"programVersion\":3}","{\"programVersion\":\"2\"}"}) {
            try { validateProgramEnvelope(entry,decode(raw)); return 1; }
            catch(const Error& e) { if(std::string(e.what())!="UNSUPPORTED_PROGRAM_VERSION") return 1; }
        }
    }
    size_t count=0;
    for(const auto& c:vectors.at("cases")) {
        const auto name=c.at("entry").get<std::string>();
        const auto entry="manduo"+name.substr(name.find('_'));
        std::string actual;
        try { validateProgramEnvelope(entry,c.at("program")); }
        catch(const Error& e) { actual=e.what(); }
        if(actual.empty()!=c.at("valid").get<bool>() || actual!=c.value("errorCode","")) {
            std::cerr<<c.at("id")<<" received "<<actual<<"\n";
            return 1;
        }
        ++count;
    }
    if(!decode(R"({"programVersion":2,"program\u0056ersion":2})").is_discarded()) return 1;
    if(!decode(R"({"payload":{"x":0,"x":1}})").is_discarded()) return 1;
    std::cout<<count<<" envelope cases + duplicate keys passed\n";
    return count ? 0 : 1;
}
