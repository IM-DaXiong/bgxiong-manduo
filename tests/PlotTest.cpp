// --guards tests decisions and PCM timing offline. The integration mode takes
// a synthetic silent clip of a red square moving right and rejects a false draft.
// This executable has no Creator tools and can never submit audio jobs.
#include "agent/audio/Grounding.h"
#include "agent/audio/Plot.h"
#include <QCoreApplication>
#include <QDataStream>
#include <QFile>
#include <QRegularExpression>
#include <algorithm>
#include <iostream>
#include <map>
#include <stdexcept>

using namespace manduo::agent;

namespace {
void check(bool ok,const char* message) {
    if(!ok)throw std::runtime_error(message);
}

void rejected(const J& result,const char* message) {
    check(result.at("accepted")==false && !result.at("issues").empty() && !result.contains("lines"),message);
}

void eventGuards() {
    EvidenceWindow window;
    window.center=40;
    window.frames={10,30,40,50,70};
    window.evidence={{"cutBefore",{false,false,false,false,false}}};
    // The readers number columns from one. Only the intersection of their
    // visible intervals can become a half-open interval on the source.
    const J local={{"actor","机械臂"},{"action","抬起"},{"object","纸箱"},{"relation","contact"},
                   {"visibility","clear"},{"first",1},{"peak",3},{"last",4},
                   {"line","机械臂抬起纸箱"},{"simple","机械臂抬起"}};
    auto witness=local;
    witness["first"]=2;
    witness["last"]=5;
    const J review={{"actor","confirmed"},{"action","confirmed"},{"object","confirmed"},{"time","confirmed"},
                    {"line","supported"},{"simple","actionOnly"}};
    const auto event=groundEvent(window,local,witness,review);
    check(event.at("accepted")==true && event.at("firstFrame")==30 && event.at("frame")==40 &&
          event.at("endFrame")==51 && event.at("object")=="纸箱" && event.at("reduced")==false &&
          event.at("lines")==J::array({local.at("line"),local.at("simple")}),"confirmed event mapping");

    auto cut=window;
    cut.evidence["cutBefore"][2]=true;
    rejected(groundEvent(cut,local,witness,review),"action crossed a cut");
    cut=window;
    cut.evidence["cutBefore"][4]=true;
    rejected(groundEvent(cut,local,witness,review),"witness alone crossed a cut");
    auto other=witness;
    other["visibility"]="uncertain";
    rejected(groundEvent(window,local,other,review),"obscured witness");
    other=witness;
    other["peak"]=5;
    rejected(groundEvent(window,local,other,review),"peaks refer to different occurrences");
    other["first"]=5;
    rejected(groundEvent(window,local,other,review),"disjoint times");
    other["peak"]=6;
    rejected(groundEvent(window,local,other,review),"out of range column");
    for(const char* key:{"actor","action","time"}) {
        auto uncertain=review;
        uncertain[key]="uncertain";
        rejected(groundEvent(window,local,witness,uncertain),"missing independent confirmation");
    }
    auto conflict=review;
    conflict["action"]="contradicted";
    other=witness;
    other["action"]="放下";
    rejected(groundEvent(window,local,other,conflict),"contradictory action");

    // A disputed patient cannot survive even a favorable vote on the full line.
    other=witness;
    other["object"]="木板";
    conflict=review;
    conflict["object"]="contradicted";
    const auto shortOnly=groundEvent(window,local,other,conflict);
    check(shortOnly.at("accepted")==true && shortOnly.at("object").is_null() &&
          shortOnly.at("relation")=="none" && shortOnly.at("reduced")==true &&
          shortOnly.at("lines")==J::array({local.at("simple")}),"patient was not removed");
    auto leaked=local;
    leaked["simple"]="抬起纸箱";
    rejected(groundEvent(window,leaked,other,conflict),"short line still named disputed patient");
    conflict["simple"]="uncertain";
    rejected(groundEvent(window,local,other,conflict),"unverified short line");
    other=witness;
    other["relation"]="uncertain";
    auto fullOnly=review;
    fullOnly["simple"]="uncertain";
    rejected(groundEvent(window,local,other,fullOnly),"unconfirmed contact");
    fullOnly["line"]="uncertain";
    rejected(groundEvent(window,local,witness,fullOnly),"neither line verified");

    auto solo=local;
    solo["object"]="无";
    solo["relation"]="none";
    solo["line"]=solo.at("simple");
    auto absent=review;
    absent["object"]="absent";
    const auto unassisted=groundEvent(window,solo,solo,absent);
    check(unassisted.at("accepted")==true && unassisted.at("object").is_null() &&
          unassisted.at("lines")==J::array({solo.at("line")}),"intransitive action or duplicate lines");

    // Two identical visual votes can still disagree with measured motion.
    auto moving=window;
    moving.evidence["translation"]={{"axis","left"},{"dxPct",-18.75},{"dyPct",0.}};
    auto describe=[&](const char* direction,const char* action) {
        auto seen=solo;
        seen["direction"]=direction;
        seen["action"]=action;
        seen["line"]=seen["simple"]=std::string("机械臂")+action;
        return seen;
    };
    const auto left=describe("left","向左移动");
    const auto right=describe("right","向右移动");
    const auto still=describe("still","静止不动");
    rejected(groundEvent(moving,still,still,absent),"two still votes overrode measured translation");
    rejected(groundEvent(moving,right,right,absent),"two opposite votes overrode measured translation");
    rejected(groundEvent(moving,left,still,absent),"witness ignored measured translation");
    rejected(groundEvent(moving,right,left,absent),"writer ignored measured translation");
    check(groundEvent(moving,left,left,absent).at("accepted")==true,"consistent leftward motion rejected");
}

// One second of 16 kHz mono PCM. Only the requested 20 ms block has energy.
ListeningClip voice(int block) {
    QByteArray wav;
    QDataStream out(&wav,QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF",4);
    out<<quint32(36+32000);
    out.writeRawData("WAVEfmt ",8);
    out<<quint32(16)<<quint16(1)<<quint16(1)<<quint32(16000)<<quint32(32000)<<quint16(2)<<quint16(16);
    out.writeRawData("data",4);
    out<<quint32(32000);
    for(int i=0;i<16000;++i)out<<qint16(i/320==block ? ((i/40)%2 ? -16384 : 16384) : 0);
    return {wav,block<0?-120.:-23.01,block<0?-120.:-6.02,1.};
}

void timingGuards() {
    const J line={{"frame",40},{"firstFrame",30},{"endFrame",51}};
    const J head={{"frame",0},{"firstFrame",0},{"endFrame",1}};
    const J tail={{"frame",99},{"firstFrame",99},{"endFrame",100}};
    check(coversEvent(line,40,41,100) && coversEvent(head,0,1,100) && coversEvent(tail,99,100,100),
          "inclusive first / exclusive end");
    check(!coversEvent(line,30,40,100) && !coversEvent(line,41,51,100) &&
          !coversEvent(line,-1,41,100) && !coversEvent(line,40,101,100) &&
          !coversEvent(tail,98,99,99),"outside timeline or missing peak");
    const auto early=voice(10),late=voice(40);
    check(timedStart(line,early,0,100,25)==35 && timedStart(line,late,0,100,25)==20,
          "leading silence changed without realigning the active block");
    check(timedStart(line,early,0,100,30000./1001.)==34,"fractional frame rate");
    check(timedStart(head,voice(0),0,100,25)==0 && timedStart(tail,voice(48),0,100,25)==75,
          "valid placement at first or last frame");
    check(!timedStart(head,late,0,100,25) && !timedStart(tail,early,0,100,25),
          "silence at the edge counted as speech");
    check(!timedStart(line,voice(-1),0,100,25),"silent narration");
    check(!timedStart(line,late,30,100,25) && !timedStart(line,early,80,100,25) &&
          !timedStart(head,voice(0),0,24,25),"previous clip conflict or timeline overflow");
}
} // namespace

int main(int argc,char** argv) try {
    QCoreApplication app(argc,argv);
    const auto args=app.arguments();
    if(args.size()==2 && args[1]=="--guards") {
        eventGuards();
        timingGuards();
        std::cout<<"PASS event, narration and voiced timing guards"<<std::endl;
        return 0;
    }
    if(args.size()!=3)return 2;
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
    int rejectedDrafts=0,approved=0,observations=0;
    std::map<int,J> verified;
    auto log=[&](std::string name,const J& d) {
        if(name=="plotInput" && d.at("phase")=="observe") {
            ++observations;
            const auto prompt=d.at("prompt").get<std::string>();
            if(prompt.find("山谷")!=std::string::npos || d.at("frames").size()<10)throw std::runtime_error("blind");
            int last=-1;
            for(const auto& frame:d.at("frames")) {
                if(frame.at("frame")<=last || frame.at("jpegSha256").get<std::string>().size()!=64)throw std::runtime_error("order");
                last=frame.at("frame").get<int>();
            }
        }
        if(name=="eventGate" && d.at("result").at("accepted")==true)
            verified.emplace(d.at("eventId").get<int>(),d.at("result"));
        if(name=="plotGate") {
            if(d.at("passed")==true)++approved;
            else if(d.at("round")==0)++rejectedDrafts;
        }
        std::cout<<name<<" "<<d.dump()<<std::endl;
    };
    const auto result=reviewPlot(args[1],film,args[2],draft,schema,policy,cancel,[](QString){},log);
    if(!observations || !rejectedDrafts || approved!=1 || result.at("lines")==draft.at("lines"))return 4;
    check(result.at("lines").size()==1,"unexpected narration count");
    const auto& selected=result.at("lines").front();
    const auto& event=verified.at(selected.at("eventId").get<int>());
    for(const auto key:{"firstFrame","frame","endFrame"})
        check(selected.at(key)==event.at(key),"verified event moved to a different time");
    const auto& options=event.at("lines");
    const auto spoken=selected.at("text").get<std::string>();
    check(std::find(options.begin(),options.end(),spoken)!=options.end() && result.at("scene")==spoken,
          "scene or narration outside verified choices");
    const QRegularExpression right(QStringLiteral("(?:向|往|朝|到|至)[^，。]{0,6}右|右(?:移|滑|行|滚|飘)"));
    check(right.match(QString::fromStdString(spoken)).hasMatch(),"missing rightward movement in selected narration");
    std::cout<<"PASS temporal audit and rewrite"<<std::endl;
    return 0;
} catch(const std::exception& e) {
    std::cerr<<e.what()<<std::endl;
    return 1;
}
