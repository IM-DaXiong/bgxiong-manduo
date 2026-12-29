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
bool eligible(const J& text,const J& rules) {
    if(!text.is_string())return false;
    const auto phrase=QString::fromStdString(text.get<string>()).simplified().remove(' ');
    if(phrase.isEmpty())return false;
    for(const auto& excluded:rules.at("exclude"))
        if(phrase.contains(QString::fromStdString(excluded.get<string>())))return false;
    return true;
}

// Registration provides a direction only in image coordinates. It cannot
// establish what caused the motion. Retain the subject only when it has
// been identified consistently, never synthesize a contact or a result.
J measured(const EvidenceWindow& w,const J& wide,const J& close,const J& review,const J& rules) {
    if(!w.evidence.contains("translation"))return nullptr;
    const auto& t=w.evidence.at("translation");
    const auto& marks=t.at("patchXYPercent");
    const string axis=t.at("axis");
    if(marks.size()!=3 || t.at("alignedError")>=t.at("fixedError").get<double>()*.35 ||
       !rules.at("direction").contains(axis))return nullptr;
    for(const auto& cut:w.evidence.at("cutBefore"))if(cut!=false)return nullptr;
    const int k=(axis=="left" || axis=="right")?0:1;
    const int sign=(axis=="left" || axis=="up")?-1:1;
    for(int i=1;i<3;++i)
        if(sign*(marks[i][k].get<int>()-marks[i-1][k].get<int>())<=0)return nullptr;
    const auto& subject=close.at("subject");
    const bool identified=subject==wide.at("subject") && eligible(subject,rules) &&
        review.at("subject")=="confirmed" && subject.get<string>().size()<=24;
    const string actor=identified?subject.get<string>():rules.at("feature").get<string>();
    const string text=actor+rules.at("direction").at(axis).get<string>();
    if(!eligible(text,rules))return nullptr;
    return {{"accepted",true},{"kind","motion"},{"measurement","translation"},{"axis",axis},
            {"frame",w.center},{"firstFrame",w.frames.front()},{"endFrame",w.frames.back()+1},
            {"lines",J::array({text})}};
}
}

J groundEvent(const EvidenceWindow& w,const J& wide,const J& close,const J& review,const J& rules) {
    const auto& cuts=w.evidence.at("cutBefore");
    const int size=int(w.frames.size());
    if(size<3)return {{"accepted",false},{"issues",J::array({"缺少动作前后连续画面"})}};
    if( cuts.size()!=size_t(size) || !std::is_sorted(w.frames.begin(),w.frames.end()) ||
       std::adjacent_find(w.frames.begin(),w.frames.end())!=w.frames.end() || !w.frames.contains(w.center))
        throw std::runtime_error("时序证据编号错误");
    auto critical=[](const J& x){return x.at("kind")=="result" || x.at("kind")=="reveal";};
    // First discriminate a near-rigid translation from a semantic change.
    // Classifying two similar crops as a "result" must never outweigh a
    // measured trajectory across the independent wider observation.
    const auto& t=w.evidence.value("translation",J::object());
    const bool rigid=wide.at("kind")=="motion" && t.contains("alignedError") &&
        t.at("alignedError")<2. && t.at("alignedError")<.10*t.at("fixedError").get<double>() &&
        review.at("coverage")!="missed";
    if(rigid || (!critical(wide) && !critical(close) && !critical(review))) {
        auto verified=measured(w,wide,close,review,rules);
        if(!verified.is_null())return verified;
    }
    J issues=J::array();
    auto require=[&](bool ok,const string& why){if(!ok)issues.push_back(why);};
    const int first=review.at("first").get<int>()-1,peak=review.at("peak").get<int>()-1,
              last=review.at("last").get<int>()-1;
    if(first<0 || first>peak || peak>last || last>=size)issues.push_back("时序不成立");
    else {
        for(int i=first+1;i<=last;++i)require(cuts.at(i)==false,"跨镜头动作");
        const int point=close.at("peak").get<int>()-1;
        require(point>=first && point<=last,"两次定位未指向同一动作");
    }
    for(const auto key:{"subject","action","time"})
        require(review.at(key)=="confirmed",string(key)+" 缺少可靠依据");
    for(const auto key:{"object","qualifier"})
        require(review.at(key)=="confirmed" || review.at(key)=="absent",string(key)+" 未排除无据断言");
    require(review.at("coverage")=="covered" || review.at("coverage")=="disproved","仍有未解释的重要变化");
    require(review.at("kind")!="unclear" && close.at("kind")!="unclear","主体动作不清");
    const string choice=review.at("select");
    J text;
    for(const auto key:{"fact","core"}) {
        if(choice==string("wide.")+key)text=wide.at(key);
        if(choice==string("close.")+key)text=close.at(key);
    }
    require(eligible(text,rules),"没有可直接使用的有据短句");
    require(review.at("claim")=="visible","不可将变化小解释为没有发生动作");
    if(!issues.empty())return {{"accepted",false},{"issues",issues}};
    return {{"accepted",true},{"localized",false},{"kind",review.at("kind")},{"select",choice},{"frame",w.frames[peak]},
            {"firstFrame",w.frames[first]},{"endFrame",w.frames[last]+1},{"lines",J::array({text})}};
}
// Narrative importance belongs to the change. Physical evidence belongs
// to the instant. A frame showing only a consequence cannot prove its cause.
J groundTransition(const EvidenceWindow& w,const string& channel,const J& proposal,const J& review,const J& rules) {
    J issues=J::array();
    auto require=[&](bool ok,const string& why){if(!ok)issues.push_back(why);};
    const auto mid=w.frames.indexOf(w.center);
    require(mid>0 && mid+1<w.frames.size() && w.frames.at(mid-1)==w.center-1 && w.frames.at(mid+1)==w.center+1 &&
            std::is_sorted(w.frames.begin(),w.frames.end()) &&
            std::adjacent_find(w.frames.begin(),w.frames.end())==w.frames.end(),"中心时刻缺少相邻原帧");
    const auto& cuts=w.evidence.at("cutBefore");
    require(cuts.size()==size_t(w.frames.size()) && std::all_of(cuts.begin(),cuts.end(),
            [](const J& cut){return cut==false;}),"不能跨镜头证明一次变化");
    require(channel=="relation" || channel=="effect","无效事件类别");
    require(proposal.at("stage")=="active" && review.at("evidence")=="direct","动作不在此刻发生");
    require(proposal.at("before")!=proposal.at("after") && review.at("transition")=="changed","前后状态缺少可证变化");
    require(review.at("coverage")=="covered","短句漏掉关键关系或受影响对象");
    require(review.at("claim")=="visible","只可朗读直接可见的事实");
    for(const auto key:{"subject","action","object","time"})
        require(review.at(key)=="confirmed",string(key)+" 不能确认");
    require(review.at("qualifier")=="confirmed" || review.at("qualifier")=="absent","额外描述未核实");
    const auto& text=proposal.at("text");
    const auto verb=proposal.at("action").get<string>();
    require(eligible(text,rules) && !verb.empty() && text.get<string>().find(verb)!=string::npos,
            "短句缺少原文动作或包含推断");
    if(!issues.empty())return {{"accepted",false},{"issues",issues}};
    return {{"accepted",true},{"localized",true},{"kind",channel=="relation"?"interaction":"result"},
            {"action",verb},{"lines",J::array({text})},{"frame",w.center},
            {"firstFrame",w.center},{"endFrame",w.center+1}};
}
bool coversEvent(const J& line,int begin,int end,int frames) {
    const int first=line.at("firstFrame"),point=line.at("frame"),stop=line.at("endFrame");
    return first>=0 && first<=point && point<stop && stop<=frames &&
           begin>=0 && begin<=point && point<end && end<=frames;
}

// Estimate a phrase's position by character share of voiced time. Pauses
// contribute no characters. Without an anchor retain the original placement.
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
    std::vector<int> voiced;
    for(int i=0;i<int(energy.size());++i)if(energy[i]>=threshold)voiced.push_back(i);
    if(voiced.empty())return {};
    int begin=0,end=int(voiced.size());
    double anchor=-1.;
    if(line.contains("action") && !line.at("action").is_null() && line.at("action")!="") {
        if(!line.at("action").is_string() || !line.contains("text") || !line.at("text").is_string())return {};
        const auto text=QString::fromStdString(line.at("text").get<std::string>());
        const auto action=QString::fromStdString(line.at("action").get<std::string>());
        const auto pos=text.indexOf(action);
        if(pos<0)return {};
        auto letters=[](const QString& s) {
            int n=0;
            for(QChar c:s)if(!c.isSpace() && !c.isPunct() && !c.isLowSurrogate())++n;
            return n;
        };
        const int before=letters(text.left(pos)),length=letters(action),total=letters(text);
        if(!length || !total)return {};
        const auto n=qint64(voiced.size());
        begin=int(n*before/total);
        end=int((n*(before+length)+total-1)/total);
        anchor=n*(before+length*.5)/total;
    }
    std::optional<int> result;
    double best=std::numeric_limits<double>::infinity();
    for(int j=begin;j<end;++j) {
        const int i=voiced[j];
        const double time=(i+.5)*.02;
        const int start=std::clamp(point-int(std::lround(time*fps)),cursor,limit);
        const double distance=std::abs(start+time*fps-point);
        const double cost=distance+(anchor>=0 ? std::abs(j+.5-anchor)*.02*fps :
                                               std::abs(time-voice.seconds/2)*.1);
        if(distance<=std::max(1.,fps*.08) && cost<best &&
           coversEvent(line,start,start+int(std::ceil(voice.seconds*fps)),frames)) {
            best=cost;
            result=start;
        }
    }
    return result;
}
}
