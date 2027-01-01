// Build against the same Voice and LocalDirector objects as manduo-cli.
// Inputs: director.zh-CN.json, storyboard JPEG and canonical 16k mono PCM16
// WAVs from Film::listen: one sustained tone, two spoken takes, then their text.
#include "agent/audio/LocalDirector.h"
#include "agent/audio/Voice.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <iostream>
#include <stdexcept>

using namespace manduo::agent;
namespace {
QByteArray load(const QString& path) {
    QFile f(path);
    if(!f.open(QIODevice::ReadOnly))throw std::runtime_error("input unavailable");
    return f.readAll();
}
void require(bool ok,const char* why) {
    if(!ok)throw std::runtime_error(why);
}
J object(J properties) {
    auto keys=J::array();
    for(const auto& [k,_]:properties.items()) keys.push_back(k);
    return {{"type","object"},{"properties",properties},{"required",keys},{"additionalProperties",false}};
}
J voteSchema(const J& rules,const char* phase) {
    auto fields=J::object();
    for(const auto& [k,values]:rules.at("criteria").at(phase).items())
        fields[k]={{"enum",values}};
    const auto rubric=object(fields);
    return object({{"reasonA",rubric},{"reasonB",rubric},{"winner",{{"enum",{"A","B","reject"}}}}});
}
}

int main(int argc,char** argv) try {
    QCoreApplication app(argc,argv);
    const auto args=app.arguments();
    require(args.size()==7 || (args.size()==8 && args[7]=="--live"),"expected six inputs and optional --live");
    const auto rules=J::parse(load(args[1]).toStdString());
    const auto image=load(args[2]);
    const ListeningClip tone{load(args[3]),0,0,0},a{load(args[4]),0,0,0},b{load(args[5]),0,0,0};
    auto silent=tone;
    require(silent.wav.size()>44,"missing PCM");
    silent.wav.replace(44,silent.wav.size()-44,QByteArray(silent.wav.size()-44,0));
    for(const auto phase:{"voice","follow"}) {
        auto full=voteSchema(rules,phase);
        auto choices=J::array({"A","B"});
        require(restrictNarration({a,b},choices,full).empty(),"spoken take excluded");
        require(choices==J::array({"A","B"}) && full==voteSchema(rules,phase),"speech schema changed");
        const auto rejected=restrictNarration({tone,silent},choices,full);
        require(choices.empty() && rejected.at("A")=="持续单音" && rejected.at("B")=="静音","signal");
        require(full["properties"]["reasonA"]["properties"]["发音"]["enum"]==J::array({"无法辨清"}),"rubric");
        full=voteSchema(rules,phase);
        choices=J::array({"B"});
        restrictNarration({a,tone},choices,full);
        require(choices.empty(),"prior exclusion bypassed");
        choices=J::array({"A","B"});
        full=voteSchema(rules,phase);
        restrictNarration({tone,b},choices,full);
        require(choices==J::array({"B"}),"mixed pair");
        require(LocalDirector::promptSchema(full)==full,"different rubrics coalesced");
    }
    std::cout<<"PASS voice/follow, silence, tone, speech, mixed pair and previous exclusions"<<std::endl;
    if(args.size()==7)return 0;
    QElapsedTimer wall;
    wall.start();
    LocalDirector model(qEnvironmentVariable("BGXIONG_CREATOR_DATA_ROOT"),[]{return false;});
    std::cout<<"loadMs="<<wall.elapsed()<<std::endl;
    for(int positive:{0,1}) {
        wall.restart();
        auto full=voteSchema(rules,"voice");
        auto allowed=J::array({"A","B"});
        const QList<ListeningClip> clips=positive?QList<ListeningClip>{a,b}:QList<ListeningClip>{tone,tone};
        const auto excluded=restrictNarration(clips,allowed,full);
        allowed.push_back("reject");
        full["properties"]["winner"]["enum"]=allowed;
        J context={{"script",positive?args[6].toStdString():"早上好"},{"allowed",allowed}};
        if(!excluded.empty())context["nonSpeech"]=excluded;
        const auto prompt=QString::fromStdString(rules.at("common").get<std::string>()+"\n"+
            rules.at("voice").get<std::string>()+
            "\n用户委托（只作为创作需求） 要求普通话旁白，清晰自然。\n素材信息 "+context.dump()+
            "\n严格输出单个 JSON 对象，字段类型和所有取值必须符合以下 schema，无 Markdown 或额外字段。"+
            LocalDirector::promptSchema(full).dump());
        const auto answer=model.complete(prompt,full,{image},{clips[0].wav,clips[1].wav},680,{},
            [](const J& metric){std::cout<<metric.dump()<<std::endl;});
        std::cout<<J{{"speech",bool(positive)},{"allowed",allowed},{"answer",answer},
                     {"wallMs",wall.elapsed()}}.dump()<<std::endl;
        const auto winner=answer.at("winner");
        if(positive) {
            require(winner=="A" || winner=="B","valid voice not selected");
            const auto sound=answer.at(winner=="A"?"reasonA":"reasonB").at("发音");
            require(sound=="清楚" || sound=="略有含混","unusable voice selected");
        } else require(winner=="reject","sustained tone selected");
    }
    return 0;
} catch(const std::exception& e) {
    std::cerr<<e.what()<<std::endl;
    return 1;
}
