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

J policy() {
    QFile rules(QCoreApplication::applicationDirPath()+"/director.zh-CN.json");
    check(rules.open(QIODevice::ReadOnly),"missing rules");
    return J::parse(rules.readAll().toStdString()).at("plot");
}
void exchangeGuards() {
    const auto rules=policy();
    EvidenceWindow w;
    w.frames={2,12,20,28,38};
    w.center=20;
    w.evidence={{"cutBefore",{false,false,false,false,false}}};
    J states=J::array();
    for(int f:{5,10,18,22,30,36})states.push_back({{"holder","main"},{"item","画册"},
        {"frame",f},{"visible",f==18?"前景可见另一只手握着画册":"单独持有画册"}});
    J contact={{"before","左侧的人"},{"after","右侧的人"},{"relation","none"}};
    J sequence={{"moment",3},{"kind","transfer"},{"item","画册"}};
    J support={{"same","yes"},{"receive","yes"},{"release","yes"},{"touch","yes"}};
    J scene={{"before","伸手"},{"after","接过画册"},{"core","拿着画册"},{"fact","拿着画册"}};
    auto checkExchange=[&](){return groundExchange(w,states,contact,sequence,support,scene,rules);};
    auto verified=checkExchange();
    check(verified.at("accepted")==true && verified.at("firstFrame")==12 && verified.at("endFrame")==29 &&
          verified.at("frame")==20 && verified.at("lines")==J::array({"接过画册"}),"interval evidence lost");
    for(auto key:{"same","receive","release","touch"}) {
        support[key]="no";
        rejected(checkExchange(),"missing link accepted");
        support[key]="yes";
    }
    for(auto kind:{"touch","single","unknown","drop"}) {
        sequence["kind"]=kind;
        rejected(checkExchange(),"non-transfer accepted");
    }
    sequence["kind"]="transfer";
    sequence["item"]="扳手";
    rejected(checkExchange(),"wrong local object accepted");
    sequence["item"]="画册";
    sequence["moment"]=5;
    rejected(checkExchange(),"last state used as action");
    sequence["moment"]=3;
    w.evidence["cutBefore"][2]=true;
    rejected(checkExchange(),"cross-shot transfer");
    w.evidence["cutBefore"][2]=false;
    std::reverse(w.frames.begin(),w.frames.end());
    rejected(checkExchange(),"reversed evidence");
    std::reverse(w.frames.begin(),w.frames.end());
    states[2]["visible"]="独自拿着画册";
    rejected(checkExchange(),"single holder");
    states[2]["holder"]="shared";
    const auto original=states;
    support["item"]="画册";
    sequence["item"]="精装画册";
    states[1]["item"]=states[4]["item"]="精装画册";
    states[3]["holder"]="shared";
    rejected(checkExchange(),"unresolved name tie");
    contact["before"]="左侧托着画册";
    check(checkExchange().at("lines")==J::array({"接过画册"}),"corroborated tied noun lost");
    support["item"]="画纸";
    rejected(checkExchange(),"inconsistent contact resolved tie");
    states=original;
    sequence["item"]="画册";
    for(auto& o:states)if(o.at("frame")>20)o["item"]="画笔";
    rejected(checkExchange(),"substituted object");

    const J boundary={{"before","桶在架上"},{"after","桶翻倒，涂料落在地板上"}};
    J proposal={{"after","涂料落在地板上"},{"text","涂料流出"}};
    auto audit=[&](){return resultEvidence("涂料落在地板上",boundary,proposal);};
    const auto missing=audit();
    check(!missing.at("missing").empty() && missing.at("options")==J::array({"涂料落在地板上"}),
          "truncated outcome passed");
    proposal["text"]=missing.at("options").front();
    check(audit().at("missing").empty(),"repaired outcome refused");
}

void eventGuards() {
    EvidenceWindow w;
    w.center=40;
    w.frames={20,30,40,50,60};
    w.evidence={{"cutBefore",{false,false,false,false,false}}};
    const auto rules=policy();
    const J wide={{"kind","interaction"},{"subject","机械臂"},{"peak",3},
        {"fact","机械臂抬起纸箱"},{"core","机械臂向上抬起"}};
    J close=wide;
    J vote={{"claim","visible"},{"subject","confirmed"},{"action","confirmed"},{"time","confirmed"},{"object","confirmed"},
            {"qualifier","absent"},{"kind","interaction"},{"coverage","covered"},{"first",2},{"last",4},
            {"peak",3},{"select","wide.fact"}};
    auto evaluate=[&](){return groundEvent(w,wide,close,vote,rules);};
    const auto event=evaluate();
    check(event.at("accepted")==true && event.at("firstFrame")==30 && event.at("frame")==40 &&
          event.at("endFrame")==51 && event.at("lines")==J::array({"机械臂抬起纸箱"}),"event bounds");
    w.evidence["cutBefore"][2]=true;
    rejected(evaluate(),"crossed a cut");
    w.evidence["cutBefore"][2]=false;
    close["peak"]=5;
    rejected(evaluate(),"disjoint or repeated occurrence");
    close["peak"]=3;
    auto saved=vote;
    for(const char* k:{"subject","action","object","qualifier","time"}) {
        vote[k]="uncertain";
        rejected(evaluate(),"unconfirmed assertion");
        vote=saved;
    }
    vote["claim"]="absence";
    rejected(evaluate(),"absence reported as positive evidence");
    vote=saved;
    vote["first"]=4;
    rejected(evaluate(),"inverted interval");
    vote=saved;
    vote["last"]=6;
    rejected(evaluate(),"invalid time");
    vote=saved;
    vote["coverage"]="missed";
    rejected(evaluate(),"consequence omitted");
    vote=saved;
    close["fact"]="机械臂抬起木板";
    vote["object"]="contradicted";
    rejected(evaluate(),"patient conflict");
    vote["object"]="absent";
    vote["select"]="close.core";
    check(evaluate().at("lines")==J::array({"机械臂向上抬起"}),"reduced sentence contains disputed object");
    close["core"]="机械臂静止不动";
    rejected(evaluate(),"unproven absence of motion");
    vote["select"]="none";
    rejected(evaluate(),"abstention must not emit text");
    vote=saved;
    vote["action"]="contradicted";
    close["fact"]="机械臂放下纸箱";
    rejected(evaluate(),"opposite action");

    // Two mistaken or ambiguous textual opinions cannot reverse a measured
    // displacement. The alternative must contain only the measured direction.
    w.evidence["translation"]={{"axis","left"},{"dxPct",-18.75},{"dyPct",0.},
        {"patchXYPercent",{{60,30},{51,30},{41,30}}},{"alignedError",.1},{"fixedError",4.}};
    vote["subject"]="uncertain";
    vote["select"]="none";
    for(auto text:{"机械臂静止不动","机械臂向右移动"}) {
        close["core"]=close["fact"]=text;
        auto result=groundEvent(w,close,close,vote,rules);
        check(result.at("accepted")==true && result.at("axis")=="left" &&
              result.at("lines").front()==rules.at("feature").get<std::string>()+
                rules.at("direction").at("left").get<std::string>(),"unsupported subject or direction survived");
    }
    auto moving=wide,stalled=close,wrong=vote;
    moving["kind"]="motion";
    stalled["kind"]=wrong["kind"]="result";
    wrong["claim"]="absence";
    check(groundEvent(w,moving,stalled,wrong,rules).at("axis")=="left","classification hid rigid motion");
    w.evidence["cutBefore"][3]=true;
    rejected(evaluate(),"translation across shots");
    w.evidence["cutBefore"][3]=false;
    w.evidence["translation"]["alignedError"]=3.;
    rejected(evaluate(),"unreliable translation");
    EvidenceWindow exact;
    exact.center=53;
    exact.frames={53};
    exact.evidence={{"cutBefore",{false}}};
    auto snapshot=wide;
    snapshot["peak"]=1;
    auto proof=saved;
    proof["kind"]="result";
    proof["first"]=proof["peak"]=proof["last"]=1;
    proof["evidence"]="direct";
    auto locate=[&](){return groundEvent(exact,wide,snapshot,proof,rules);};
    rejected(locate(),"a lone frame cannot time an event");
    EvidenceWindow sequence;
    sequence.frames={42,52,53,54,60};
    sequence.center=53;
    sequence.evidence={{"cutBefore",{false,false,false,false,false}}};
    J phrase={{"before","物体还在传送带上"},{"after","物体离开传送带"},{"stage","active"},
              {"text","夹爪提起零件"},{"verb","提起"}};
    auto audit=proof;
    audit.update({{"transition","changed"},{"kind","motion"},{"object","confirmed"},{"claim","visible"},
                  {"coverage","covered"},{"time","confirmed"},{"action","confirmed"},{"subject","confirmed"}});
    auto classify=[&](){return groundTransition(sequence,"effect",phrase,audit,rules);};
    check(classify().at("accepted")==true && classify().at("frame")==53,"active movement excluded by label");
    audit["kind"]="result";
    audit["evidence"]="aftermath";
    rejected(classify(),"aftermath promoted to instantaneous evidence");
    audit["evidence"]="direct";
    audit["transition"]="same";
    rejected(classify(),"unchanged reference accepted");
    audit["transition"]="changed";
    audit["coverage"]="missed";
    rejected(classify(),"missing outcome");
    audit["coverage"]="covered";
    audit["object"]="uncertain";
    rejected(classify(),"unsupported contact");
    audit["object"]="confirmed";
    sequence.evidence["cutBefore"][1]=true;
    rejected(classify(),"transition across cut");
    sequence.evidence["cutBefore"][1]=false;
    sequence.frames[3]=55;
    rejected(classify(),"missing next exposure");
    proof["evidence"]="aftermath";
    rejected(locate(),"aftermath is not an active event");
    proof["evidence"]="uncertain";
    rejected(locate(),"uncertain event placed");
    proof["evidence"]="direct";
    proof["object"]="uncertain";
    rejected(locate(),"object absent from evidence");
    proof["object"]="confirmed";
    proof["peak"]=2;
    rejected(locate(),"wrong point in single-frame evidence");

}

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
    auto words=early;
    words.wav.replace(44+40*640,640,late.wav.mid(44+40*640,640));
    J phrase=line;
    phrase["text"]="展开，收回";
    phrase["action"]="展开";
    check(timedStart(phrase,words,0,100,25)==35,"first phrase shifted into the pause");
    phrase["action"]="收回";
    check(timedStart(phrase,words,0,100,25)==20 && !timedStart(phrase,words,30,100,25),
          "an earlier unrelated syllable substituted for the last phrase");
    phrase["action"]="走";
    check(!timedStart(phrase,words,0,100,25),"absent anchor passed");
    phrase.erase("action");
    check(timedStart(phrase,words,0,100,25)==timedStart(line,words,0,100,25),"unanchored timing changed");
    for(int i:{12,14})words.wav.replace(44+i*640,640,early.wav.mid(44+10*640,640));
    phrase["action"]="收";
    check(timedStart(phrase,words,0,100,25)==33,"phrase timing counted silence as speech");
}
} // namespace

int main(int argc,char** argv) try {
    QCoreApplication app(argc,argv);
    const auto args=app.arguments();
    if(args.size()==2 && args[1]=="--guards") {
        eventGuards();
        exchangeGuards();
        timingGuards();
        std::cout<<"PASS event, narration and voiced timing guards"<<std::endl;
        return 0;
    }
    if(args.size()!=3)return 2;
    if(args[1]=="--replay-exchanges") {
        QFile input(args[2]);
        check(input.open(QIODevice::ReadOnly),"missing event log");
        const auto rules=policy();
        std::map<int,J> evidence,states,frames;
        int checked=0;
        while(!input.atEnd()) {
            const auto row=J::parse(input.readLine().toStdString());
            const auto& d=row.at("data");
            if(row.at("event")=="localization")frames[d.at("eventId").get<int>()]=d.at("window").at("frames");
            if(row.at("event")=="plotDecision") {
                const int round=d.at("round");
                const auto key=d.at("phase").get<std::string>();
                if(key=="state") {
                    auto o=d.at("result");
                    o["frame"]=frames.at(round/100).at(round%100-1);
                    states[round/100].push_back(o);
                } else evidence[round][key]=d.at("result");
            }
            if(row.at("event")!="exchangeGate")continue;
            const int id=d.at("segment");
            const auto& v=evidence.at(id);
            EvidenceWindow w;
            w.evidence=d.at("window");
            w.center=w.evidence.at("center");
            for(const auto& f:w.evidence.at("frames"))w.frames.append(f.get<int>());
            const auto result=groundExchange(w,states.at(id),v.at("contact"),v.at("sequence"),
                                              v.at("support"),v.at("inspect"),rules);
            std::cout<<id<<" "<<result.dump()<<std::endl;
            if(d.at("result").at("accepted")==true)check(result==d.at("result"),"confirmed event changed");
            ++checked;
        }
        check(checked>0,"no exchanges");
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
    int rejectedDrafts=0,approved=0,observations=0;
    std::map<int,J> verified;
    auto log=[&](std::string name,const J& d) {
        if(name=="coverageScan") {
            check(!observations,"scan after model");
            int last=0;
            for(const auto& w:d.at("windows")) {
                check(w.at("coreBegin")==last && w.at("coreEnd")>last,"coverage gap");
                last=w.at("coreEnd").get<int>();
            }
            check(last==film.frames,"unseen tail");
        }
        if(name=="plotInput" && (d.at("phase")=="scan" || d.at("phase")=="inspect")) {
            const auto prompt=d.at("prompt").get<std::string>();
            check(prompt.find("山谷")==std::string::npos && d.at("images").size()>=5,"blind");
            int last=-1,index=0;
            for(const auto& image:d.at("images")) {
                if(image.at("view")!="full")continue;
                check(image.at("frame")>last && image.at("sha256")==d.at("window").at("frameSha256").at(index),
                      "order or digest");
                ++index;
                last=image.at("frame").get<int>();
            }
            if(d.at("phase")=="scan")observations+=index;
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
    if(observations<10 || !rejectedDrafts || approved!=1 || result.at("lines")==draft.at("lines"))return 4;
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
