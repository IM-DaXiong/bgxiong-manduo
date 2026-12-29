#include "Coverage.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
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
    std::string action;
};
using Plan=std::vector<const Choice*>;
using Ids=std::vector<int>;
Ids ids(const Plan& plan) {
    Ids result;
    for(const auto* c:plan)result.push_back(c->id);
    return result;
}

// Match occurrences to distinct approved phrases. If the next occurrence
// needs an earlier one's phrase, try to reassign that earlier occurrence.
// A phrase shortage can never be resolved by moving or dropping an event.
std::pair<Plan,size_t> matchWords(const std::vector<Plan>& events,size_t fixed,const Choice* preferred) {
    Plan selected(events.size(),nullptr);
    std::map<QString,size_t> owner;
    if(preferred) {
        selected[fixed]=preferred;
        owner.emplace(preferred->key,fixed);
    }
    auto assign=[&](auto& self,size_t i,std::set<QString>& visited)->bool {
        for(const auto* c:events[i]) {
            if(!visited.insert(c->key).second)continue;
            const auto found=owner.find(c->key);
            if(found!=owner.end() && (found->second==fixed || !self(self,found->second,visited)))continue;
            owner[c->key]=i;
            selected[i]=c;
            return true;
        }
        return false;
    };
    for(size_t i=0;i<events.size();++i)if(i!=fixed) {
        std::set<QString> visited;
        if(!assign(assign,i,visited))selected[i]=events[i].front();
    }
    return {selected,owner.size()};
}

std::vector<Plan> requiredPlans(std::vector<Plan> events,int maxLines) {
    if(maxLines<=0)return {};
    if(int(events.size())>maxLines) {
        // Diagnostic only: the caller must reject a schedule with missing IDs.
        std::stable_sort(events.begin(),events.end(),[](const Plan& a,const Plan& b){
            const auto *x=a.front(),*y=b.front();
            return x->level!=y->level ? x->level<y->level : x->strength>y->strength;
        });
        events.resize(maxLines);
        std::sort(events.begin(),events.end(),[](const Plan& a,const Plan& b){
            return std::tie(a.front()->frame,a.front()->id)<std::tie(b.front()->frame,b.front()->id);
        });
    }
    const auto [best,distinct]=matchWords(events,events.size(),nullptr);
    std::vector<Plan> result{best};
    // Try one alternative at a time, avoiding the product of all wordings.
    for(size_t i=0;i<events.size();++i)for(const auto* c:events[i]) {
        if(c==best[i])continue;
        auto [other,count]=matchWords(events,i,c);
        if(count==distinct && std::find(result.begin(),result.end(),other)==result.end())
            result.push_back(std::move(other));
        if(result.size()==10)return result;
    }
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
        const auto action=r.contains("action") && !r.at("action").is_null()
            ?r.at("action").get<std::string>():std::string{};
        if(first<0 || first>frame || frame>=end || !std::isfinite(strength) || !verified.insert(id).second)
            throw std::invalid_argument("invalid verified event");
        std::set<QString> keys;
        for(const auto& line:r.at("lines")) {
            const auto text=line.get<std::string>();
            const auto key=wording(text);
            if(!key.isEmpty() && keys.insert(key).second)
                choices.push_back({id,frame,first,end,level,strength,text,key,action});
        }
        if(keys.empty())throw std::invalid_argument("verified event has no approved wording");
    }
    std::stable_sort(choices.begin(),choices.end(),[](const auto& a,const auto& b){
        return std::tie(a.frame,a.id)<std::tie(b.frame,b.id);
    });
    J priority=J::array(),uncovered=J::array(),options=J::array();
    std::vector<Plan> required;
    for(const auto& c:choices)if(c.level<=1) {
        if(priority.empty() || priority.back()!=c.id) {
            priority.push_back(c.id);
            required.emplace_back();
        }
        required.back().push_back(&c);
    }

    // Without required occurrences, retain the sparse motion/pose selection.
    // Only this optional narration uses the former spacing and three-line cap.
    using Coverage=std::array<int,4>;
    Coverage best{};
    Plan current;
    std::vector<Plan> candidates;
    auto visit=[&](auto& self,size_t from,Coverage counts)->void {
        if(counts>best) { best=counts; candidates.clear(); }
        if(counts==best && !current.empty())candidates.push_back(current);
        if(int(current.size())>=std::min(maxLines,3))return;
        for(size_t i=from;i<choices.size();++i) {
            const auto& c=choices[i];
            if(!current.empty() && (c.first<current.back()->end ||
                                    c.frame-current.back()->frame<minGapFrames))continue;
            if(std::any_of(current.begin(),current.end(),[&](const Choice* prior){return prior->key==c.key;}))continue;
            auto next=counts;
            ++next[c.level];
            current.push_back(&c);
            self(self,i+1,next);
            current.pop_back();
        }
    };
    if(required.empty())visit(visit,0,Coverage{});
    else candidates=requiredPlans(required,maxLines);
    const size_t covered=required.empty() || candidates.empty()?0:candidates.front().size();

    // Prefer another occurrence to a second phrasing of the same occurrence.
    // Motion strength breaks ties only after verified coverage and distribution.
    std::set<int> shown;
    std::set<Ids> groups;
    auto rank=[&](const Plan& plan) {
        int fresh=0;
        const int span=plan.back()->frame-plan.front()->frame;
        int gap=span;
        double strength=0;
        for(size_t i=0;i<plan.size();++i) {
            const auto& c=*plan[i];
            if(!shown.contains(c.id))++fresh;
            if(i)gap=std::min(gap,c.frame-plan[i-1]->frame);
            strength+=c.strength;
        }
        return std::tuple{fresh,!groups.contains(ids(plan)),gap,span,strength};
    };
    while(options.size()<10 && !candidates.empty()) {
        auto chosen=std::max_element(candidates.begin(),candidates.end(),
            [&](const Plan& a,const Plan& b){return rank(a)<rank(b);});
        J lines=J::array(),repeated=J::array();
        std::set<QString> spoken;
        for(const auto* c:*chosen) {
            shown.insert(c->id);
            if(!spoken.insert(c->key).second)repeated.push_back(c->id);
            lines.push_back({{"eventId",c->id},{"frame",c->frame},{"firstFrame",c->first},
                {"endFrame",c->end},{"sec",std::round(1000.*c->frame/fps)/1000.},{"text",c->text}});
            if(!c->action.empty())lines.back()["action"]=c->action;
        }
        groups.insert(ids(*chosen));
        options.push_back({{"id",options.size()+1},{"lines",lines},{"repeated",repeated}});
        candidates.erase(chosen);
    }
    for(int id:priority)if(!shown.contains(id))uncovered.push_back(id);
    return {{"options",options},{"priority",priority},{"uncovered",uncovered},
            {"requiredCount",priority.size()},{"coveredCount",covered}};
}
}
