#include "Coverage.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace manduo::agent {
namespace {
int tier(const J& kind) {
    if(kind=="result" || kind=="reveal")return 0;
    if(kind=="interaction")return 1;
    if(kind=="motion")return 2;
    if(kind=="pose")return 3;
    throw std::invalid_argument("unknown event kind");
}

// Ignore formatting for duplicate detection only. Never edit the approved text.
QString wording(const std::string& text) {
    QString key;
    for(QChar c:QString::fromStdString(text).normalized(QString::NormalizationForm_KC).toCaseFolded())
        if(!c.isSpace() && !c.isPunct())key+=c;
    return key;
}

struct Choice {
    int id,frame,first,end,level;
    double strength;
    std::string text;
    QString key;
};
using Plan=std::vector<const Choice*>;
using Ids=std::array<int,3>;
Ids ids(const Plan& plan) {
    Ids result{};
    for(size_t i=0;i<plan.size();++i)result[i]=plan[i]->id;
    return result;
}
}

J scheduleEvents(const J& events,int maxLines,int minGapFrames,double fps) {
    if(!events.is_array() || !std::isfinite(fps) || fps<=0 || minGapFrames<0)
        throw std::invalid_argument("invalid schedule inputs");
    std::vector<Choice> choices;
    std::set<int> verified;
    for(const auto& record:events) {
        const auto& r=record.at("result");
        if(!r.at("accepted").get<bool>())continue;
        const int id=record.at("eventId"),frame=r.at("frame"),first=r.at("firstFrame"),end=r.at("endFrame");
        const int level=tier(r.at("kind"));
        const double strength=record.at("strength");
        if(first<0 || first>frame || frame>=end || !std::isfinite(strength) || !verified.insert(id).second)
            throw std::invalid_argument("invalid verified event");
        std::set<QString> keys;
        for(const auto& line:r.at("lines")) {
            const auto text=line.get<std::string>();
            const auto key=wording(text);
            if(!key.isEmpty() && keys.insert(key).second)
                choices.push_back({id,frame,first,end,level,strength,text,key});
        }
        if(keys.empty())throw std::invalid_argument("verified event has no approved wording");
    }
    std::stable_sort(choices.begin(),choices.end(),[](const auto& a,const auto& b){
        return std::tie(a.frame,a.id)<std::tie(b.frame,b.id);
    });
    J priority=J::array(),uncovered=J::array(),options=J::array();
    for(const auto& c:choices)
        if(!c.level && (priority.empty() || priority.back()!=c.id))priority.push_back(c.id);

    // Compare coverage before ranking individual arrangements. Looking only at
    // the first ten visits would let early poses hide later outcomes.
    using Coverage=std::array<int,4>;
    Coverage best{};
    int requiredCount=0;
    Plan current;
    std::vector<Plan> candidates;
    auto visit=[&](auto& self,size_t from,Coverage counts,bool distinct)->void {
        // Two verified occurrences can share a single approved sentence. Count
        // the feasible times even when this wording cannot enter a proposal.
        requiredCount=std::max(requiredCount,counts[0]);
        if(distinct) {
            if(counts>best) { best=counts; candidates.clear(); }
            if(counts==best && !current.empty())candidates.push_back(current);
        }
        if(int(current.size())>=std::min(maxLines,3))return;
        for(size_t i=from;i<choices.size();++i) {
            const auto& c=choices[i];
            if(!current.empty() && (c.first<current.back()->end ||
                                    c.frame-current.back()->frame<minGapFrames))continue;
            const bool unique=distinct && std::none_of(current.begin(),current.end(),
                [&](const Choice* prior){return prior->key==c.key;});
            auto next=counts;
            ++next[c.level];
            current.push_back(&c);
            self(self,i+1,next,unique);
            current.pop_back();
        }
    };
    visit(visit,0,Coverage{},true);

    // Prefer another occurrence to a second phrasing of the same occurrence.
    // Motion strength breaks ties only after verified coverage and distribution.
    std::set<int> shown;
    std::set<Ids> groups;
    auto rank=[&](const Plan& plan) {
        int freshKey=0,fresh=0;
        const int span=plan.back()->frame-plan.front()->frame;
        int gap=span;
        double strength=0;
        for(size_t i=0;i<plan.size();++i) {
            const auto& c=*plan[i];
            if(!shown.contains(c.id)) { ++fresh; if(!c.level)++freshKey; }
            if(i)gap=std::min(gap,c.frame-plan[i-1]->frame);
            strength+=c.strength;
        }
        return std::tuple{freshKey,fresh,!groups.contains(ids(plan)),gap,span,strength};
    };
    while(options.size()<10 && !candidates.empty()) {
        auto chosen=std::max_element(candidates.begin(),candidates.end(),
            [&](const Plan& a,const Plan& b){return rank(a)<rank(b);});
        J lines=J::array();
        for(const auto* c:*chosen) {
            shown.insert(c->id);
            lines.push_back({{"eventId",c->id},{"frame",c->frame},{"firstFrame",c->first},
                {"endFrame",c->end},{"sec",std::round(1000.*c->frame/fps)/1000.},{"text",c->text}});
        }
        groups.insert(ids(*chosen));
        options.push_back({{"id",options.size()+1},{"lines",lines}});
        candidates.erase(chosen);
    }
    for(int id:priority)if(!shown.contains(id))uncovered.push_back(id);
    return {{"options",options},{"priority",priority},{"uncovered",uncovered},
            {"requiredCount",requiredCount},{"coveredCount",best[0]}};
}
}
