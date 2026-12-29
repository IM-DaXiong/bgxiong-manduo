// Opt-in offline integration check with a synthetic silent clip and a false draft.
// This executable has no Creator tools and can never submit audio jobs.
#include "agent/audio/Plot.h"
#include <QCoreApplication>
#include <QFile>
#include <iostream>
#include <stdexcept>

using namespace manduo::agent;
int main(int argc,char** argv) try {
    QCoreApplication app(argc,argv);
    const auto args=app.arguments();
    if(args.size()!=3)return 2;
    if(args[1]=="--clauses") {
        QFile input(args[2]);
        if(!input.open(QIODevice::ReadOnly))return 6;
        const auto data=J::parse(input.readAll().toStdString());
        if(!data.is_array() || data.empty())return 7;
        for(const auto& observation:data) {
            auto lines=observedLines(observation);
            for(const auto& line:lines) {
                const auto field=line.at("field").get<std::string>();
                const auto phrase=line.at("text").get<std::string>();
                if((field!="motion" && field!="outcome") || observation.at(field).get<std::string>().find(phrase)==std::string::npos)
                    throw std::runtime_error("ungrounded line");
            }
        }
        std::cout<<"PASS intact clauses "<<data.size()<<std::endl;
        return 0;
    }
    const auto cancel=[](){return false;};
    Film film(args[1],args[2],cancel);
    QFile rules(app.applicationDirPath()+"/director.zh-CN.json");
    if(!rules.open(QIODevice::ReadOnly))return 3;
    const auto policy=J::parse(rules.readAll().toStdString()).at("plot");
    const J word={{"type","string"},{"minLength",1}};
    const J line={{"type","object"},{"properties",{{"text",word},{"startPct",{{"enum",{0,5,10,15,20,25,30,35,40}}}}}},
        {"required",{"startPct","text"}},{"additionalProperties",false}};
    J schema={{"properties",{{"scene",word},{"idea",word},{"scoreA",word},{"scoreB",word},
        {"lines",{{"type","array"},{"items",line},{"minItems",1},{"maxItems",1}}}}}};
    const J draft={{"scene","行人在山谷中散步"},{"idea","山谷里的风声"},{"scoreA","acoustic folk"},{"scoreB","hiking ballad"},
        {"lines",J::array({{{"startPct",0},{"text","漫步在山间小道"}}})}};
    int rejected=0,approved=0;
    auto log=[&](std::string name,const J& d) {
        if(name=="plotInput" && d.at("phase")=="observe") {
            const auto prompt=d.at("prompt").get<std::string>();
            if(prompt.find("山谷")!=std::string::npos || d.at("frames").size()<7)throw std::runtime_error("blind");
            int last=-1;
            for(const auto& frame:d.at("frames")) {
                if(frame.at("frame")<=last || frame.at("jpegSha256").get<std::string>().size()!=64)throw std::runtime_error("order");
                last=frame.at("frame").get<int>();
            }
        }
        if(name=="plotGate") {
            if(d.at("passed")==true)++approved;
            else ++rejected;
        }
        std::cout<<name<<" "<<d.dump()<<std::endl;
    };
    const auto result=reviewPlot(args[1],film,args[2],draft,schema,policy,cancel,[](QString){},log);
    if(!rejected || approved!=1 || result.at("lines")==draft.at("lines"))return 4;
    if(result.at("scene").get<std::string>().find("右")==std::string::npos)
        throw std::runtime_error("missing direction of movement");
    std::cout<<"PASS temporal audit and rewrite"<<std::endl;
    return 0;
} catch(const std::exception& e) {
    std::cerr<<e.what()<<std::endl;
    return 1;
}
