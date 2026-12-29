#include "Grounding.h"
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>
#include <stdexcept>

namespace manduo::agent {
namespace {
using std::string;
bool filled(const J& text) {
    return text.is_string() && !QString::fromStdString(text.get<string>()).trimmed().isEmpty();
}
}
J groundEvent(const EvidenceWindow& w,const J& local,const J& witness,const J& review) {
    J issues=J::array();
    auto require=[&](bool ok,const string& why){if(!ok)issues.push_back(why);};
    const auto& cuts=w.evidence.at("cutBefore");
    const int size=int(w.frames.size());
    if(size<3 || cuts.size()!=size_t(size) || !std::is_sorted(w.frames.begin(),w.frames.end()) ||
       std::adjacent_find(w.frames.begin(),w.frames.end())!=w.frames.end())
        throw std::runtime_error("时序证据编号错误");
    int first=0,last=size-1;
    for(const auto* seen:{&local,&witness}) {
        int peak=seen->at("peak").get<int>()-1;
        int start=seen->at("first").get<int>()-1;
        int stop=seen->at("last").get<int>()-1;
        if(start<0 || start>peak || peak>stop || stop>=size) {
            issues.push_back("时序不成立");
            continue;
        }
        for(int i=start+1;i<=stop;++i)require(cuts.at(i)==false,"动作证据跨剪切");
        first=std::max(first,start);
        last=std::min(last,stop);
        if(w.evidence.contains("translation"))
            require(seen->value("direction","")==w.evidence.at("translation").at("axis").get<string>(),"方向与跨帧配准不符");
        require(seen->at("visibility")=="clear","画面遮挡或证据不足");
        require(filled(seen->at("actor")) && filled(seen->at("action")),"缺少主体或动作");
    }
    int a=local.at("peak").get<int>()-1,b=witness.at("peak").get<int>()-1;
    require(first<=last && std::abs(a-b)<=1 && a>=first && a<=last,"两次观察的动作时段不符");
    for(const auto key:{"actor","action","time"})
        require(review.at(key)=="confirmed",string(key)+" 未经独立确认");
    const auto& patient=local.at("object");
    const bool objectKnown=review.at("object")=="confirmed" && local.at("relation")==witness.at("relation") &&
        local.at("relation")=="contact" && filled(patient) && filled(witness.at("object"));
    const bool noTarget=local.at("relation")=="none" && witness.at("relation")=="none" &&
                        review.at("object")=="absent";
    // A short alternative is evaluated separately. It must contain no claim
    // about the patient, even if the full narration received a positive vote.
    J lines=J::array();
    const auto& simple=local.at("simple");
    if((objectKnown || noTarget) && review.at("line")=="supported" && filled(local.at("line")))
        lines.push_back(local.at("line"));
    if(review.at("simple")=="actionOnly" && filled(simple) &&
       (noTarget || !filled(patient) || simple.get<string>().find(patient.get<string>())==string::npos) &&
       (lines.empty() || lines.front()!=simple))
        lines.push_back(simple);
    require(!lines.empty(),"无逐项核实的可用旁白");
    if(!issues.empty())return {{"accepted",false},{"issues",issues}};
    return {{"accepted",true},{"frame",w.frames[a]},{"firstFrame",w.frames[first]},
            {"endFrame",w.frames[last]+1},{"actor",local.at("actor")},{"action",local.at("action")},
            {"object",objectKnown?patient:J(nullptr)},{"relation",objectKnown?local.at("relation"):J("none")},
            {"reduced",!objectKnown && !noTarget},{"lines",lines}};
}
bool coversEvent(const J& line,int begin,int end,int frames) {
    const int first=line.at("firstFrame"),point=line.at("frame"),stop=line.at("endFrame");
    return first>=0 && first<=point && point<stop && stop<=frames &&
           begin>=0 && begin<=point && point<end && end<=frames;
}

// Locate the closest active 20 ms block to the middle of the utterance.
// Silence before or after speech must not be mistaken for a matched event.
std::optional<int> timedStart(const J& line,const ListeningClip& voice,int cursor,int frames,double fps) {
    if(cursor<0 || !(fps>0) || voice.wav.size()<=44 || !(voice.seconds>0))return {};
    const int limit=frames-int(std::ceil(voice.seconds*fps));
    if(cursor>limit)return {};
    const int point=line.at("frame");
    constexpr int block=320;
    const int samples=int(voice.wav.size()-44)/2;
    std::vector<double> energy;
    for(int i=0;i<samples;i+=block) {
        const auto n=std::min(block,samples-i);
        double sum=0;
        for(int j=0;j<n;++j) {
            double x=qFromLittleEndian<qint16>(voice.wav.constData()+44+2*(i+j))/32768.;
            sum+=x*x;
        }
        energy.push_back(sum/n);
    }
    if(energy.empty())return {};
    const auto threshold=std::max(1e-6,*std::max_element(energy.begin(),energy.end())*.01);
    std::optional<int> result;
    double best=std::numeric_limits<double>::infinity();
    for(int i=0;i<int(energy.size());++i) {
        if(energy[i]<threshold)continue;
        const double time=(i+.5)*.02;
        const int start=std::clamp(point-int(std::lround(time*fps)),cursor,limit);
        const double distance=std::abs(start+time*fps-point);
        const double cost=distance+std::abs(time-voice.seconds/2)*.1;
        if(distance<=std::max(1.,fps*.08) && cost<best &&
           coversEvent(line,start,start+int(std::ceil(voice.seconds*fps)),frames)) {
            best=cost;
            result=start;
        }
    }
    return result;
}
}
