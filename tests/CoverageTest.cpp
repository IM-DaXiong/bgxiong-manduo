// Offline. No model, source media or project required.
#include "agent/audio/Coverage.h"
#include <cmath>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>

using namespace manduo::agent;
namespace {
void check(bool ok,const char* message) {
    if(!ok)throw std::runtime_error(message);
}
J event(int id,int frame,const char* kind,const std::string& line,double strength=0,int first=-1,int end=-1) {
    return {{"eventId",id},{"strength",strength},{"result",{{"accepted",true},{"kind",kind},
        {"frame",frame},{"firstFrame",first<0?frame:first},{"endFrame",end<0?frame+1:end},
        {"lines",J::array({line})}}}};
}
J ids(const J& option) {
    J result=J::array();
    for(const auto& line:option.at("lines"))result.push_back(line.at("eventId"));
    return result;
}
void priorities() {
    J events=J::array();
    for(int i=1;i<=15;++i)events.push_back(event(i,i*10,"pose","pose"+std::to_string(i),250));
    events.push_back(event(16,160,"motion","move",240));
    events.push_back(event(17,170,"interaction","meet",1));
    events.push_back(event(18,200,"reveal","open",0));
    events.push_back(event(19,190,"result","land",0));
    const auto plan=scheduleEvents(events,9,10,25.);
    check(plan.at("priority")==J::array({17,19,18}) && plan.at("uncovered").empty(),"key event omission");
    check(plan.at("options").size()==1 && ids(plan.at("options").front())==J::array({17,19,18}),
          "early poses, raw strength or input order took precedence");
    const auto single=scheduleEvents(events,1,10,25.);
    check(single.at("requiredCount")==3 && single.at("coveredCount")==1 &&
          single.at("uncovered").size()==2,"a line cap hid unplaced interactions");
    const auto ordinary=scheduleEvents(J::array({events[0],events[15]}),1,10,25.);
    check(ids(ordinary.at("options").front())==J::array({16}),"pose displaced a motion");
}
void repeatedEvents() {
    J first=event(11,0,"result","Repeat!");
    J second=event(12,30,"result","Repeat!");
    const auto same=scheduleEvents(J::array({second,first}),2,30,30000./1001.);
    check(same.at("requiredCount")==2 && same.at("coveredCount")==2 &&
          same.at("uncovered").empty() && same.at("options").size()==1,
          "one verified occurrence was discarded for lack of synonyms");
    for(const auto& option:same.at("options"))
        check(ids(option)==J::array({11,12}) && option.at("repeated")==J::array({12}),
              "unavoidable repetition not recorded");
    second["result"]["lines"].push_back("Again");
    const auto repeated=scheduleEvents(J::array({second,first}),2,30,30000./1001.);
    check(repeated.at("requiredCount")==2 && repeated.at("coveredCount")==2,
          "alternate wording did not close the coverage gap");
    check(repeated.at("options").size()==1 && repeated.at("uncovered").empty() &&
          repeated.at("options").front().at("repeated").empty(),"real recurrence lost");
    second["result"]["lines"][0]="repeat";
    check(scheduleEvents(J::array({second,first}),2,30,30000./1001.)==repeated,
          "cosmetic change counted as another approved wording");
    const auto& lines=repeated.at("options").front().at("lines");
    check(lines.size()==2 && lines[0].at("text")=="Repeat!" && lines[1].at("text")=="Again",
          "duplicate wording or modified approved text");
    check(lines[0].at("frame")==0 && lines[1].at("frame")==30 &&
          std::abs(lines[1].at("sec").get<double>()-1.001)<1e-9,"frame-rate conversion drift");

    const auto overlap=scheduleEvents(J::array({event(1,0,"motion","early",1,0,20),
        event(2,25,"motion","overlap",9,19,30),event(3,25,"motion","touching",0,20,30)}),3,0,24.);
    const auto& chosen=overlap.at("options").front();
    check(overlap.at("options").size()==1 && ids(chosen)==J::array({1,3}),"overlapping evidence reused");
    check(chosen.at("lines")[1].at("firstFrame")==20 && chosen.at("lines")[1].at("endFrame")==30,
          "half-open evidence range changed");
}
void continuity() {
    J a=event(3,10,"interaction","opens",1,5,14);
    a["result"]["lines"].push_back("unfolds");
    J b=event(5,12,"reveal","unfolds",1,11,18);
    b["result"]["lines"].push_back("appears");
    J last=event(4,89,"result","light fades");
    last["result"]["action"]="fades";
    const auto result=scheduleEvents(J::array({last,b,event(7,0,"motion","turns"),a,
        event(8,30,"interaction","opens"),event(6,38,"result","closes")}),5,88,25.);
    const auto order=J::array({3,5,8,6,4});
    check(result.at("priority")==order && result.at("requiredCount")==5 &&
          result.at("coveredCount")==5 && result.at("uncovered").empty(),"adjacent event dropped");
    check(!result.at("options").empty(),"no complete schedule");
    for(const auto& option:result.at("options")) {
        check(ids(option)==order && option.at("repeated").empty(),"incomplete or unnecessarily repeated");
        const auto& lines=option.at("lines");
        check(lines[0].at("text")=="unfolds" && lines[1].at("text")=="appears" && lines[2].at("text")=="opens",
              "matching did not recover earlier alternatives");
        check(lines[0].at("frame")==10 && lines[1].at("frame")==12 &&
              lines.back().at("action")=="fades" && !lines.front().contains("action"),
              "action anchor or original frame changed");
    }
}
void limits() {
    const auto rejected=J{{"eventId",4},{"result",{{"accepted",false},{"issues",J::array({"uncertain"})}}}};
    const auto none=scheduleEvents(J::array({rejected}),3,1,25.);
    check(none.at("priority").empty() && none.at("options").empty() && none.at("uncovered").empty(),
          "unverified footage entered a schedule");
    const J events=J::array({event(1,0,"result","start"),event(2,8,"result","middle",255),
                             event(3,16,"reveal","end"),rejected});
    const auto gaps=scheduleEvents(events,3,16,25.);
    check(gaps.at("requiredCount")==3 && gaps.at("coveredCount")==3,"gap hid a key event");
    check(gaps.at("options").size()==1 && ids(gaps.at("options").front())==J::array({1,2,3}) &&
          gaps.at("uncovered").empty(),"middle event dropped");
    const auto disabled=scheduleEvents(events,0,0,25.);
    check(disabled.at("requiredCount")==3 && disabled.at("coveredCount")==0,"zero capacity counted");
    check(disabled.at("options").empty() && disabled.at("uncovered")==J::array({1,2,3}),"zero capacity");
    J many=J::array();
    for(int n=1;n<=12;++n) {
        auto item=event(n,10*n,"result","primary "+std::to_string(n),n);
        item["result"]["lines"].push_back("second "+std::to_string(n));
        many.push_back(item);
    }
    const auto all=scheduleEvents(many,12,99,25.);
    check(all.at("options").size()==10 && all.at("requiredCount")==12 && all.at("coveredCount")==12,
          "option cap suppressed required events");
    for(const auto& o:all.at("options"))check(ids(o)==all.at("priority"),"missing key in an option");
    for(auto& item:many)item["result"]["kind"]="motion";
    const auto capped=scheduleEvents(many,1,0,25.);
    check(capped.at("options").size()==10 && capped.at("priority").empty() && capped.at("uncovered").empty() &&
          ids(capped.at("options").front())==J::array({12}),"optional motion cap or strength");
    std::set<int> seen;
    int expected=0;
    for(const auto& o:capped.at("options")) {
        check(o.at("id")==++expected,"non-contiguous option ids");
        check(seen.insert(o.at("lines").front().at("eventId").get<int>()).second,"wording displaced an event");
    }
    const auto spread=scheduleEvents(many,12,10,25.);
    check(spread.at("uncovered").empty() && ids(spread.at("options").front())==J::array({1,7,12}),
          "equivalent schedules failed to cover the full duration");
    for(const auto& o:spread.at("options"))check(o.at("lines").size()==3,"weaker fallback leaked through");
    bool invalid=false;
    try { (void)scheduleEvents(J::array({event(1,10,"motion","move",0,2,10)}),3,0,25.); }
    catch(const std::invalid_argument&) { invalid=true; }
    check(invalid,"accepted point outside its evidence");
}
}

int main() try {
    priorities();
    repeatedEvents();
    continuity();
    limits();
    std::cout<<"PASS verified event coverage, recurrence, timing and bounds\n";
    return 0;
} catch(const std::exception& e) {
    std::cerr<<e.what()<<std::endl;
    return 1;
}
