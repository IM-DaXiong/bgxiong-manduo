#include "Plot.h"
#include "Grounding.h"
#include "Coverage.h"
#include "LocalDirector.h"
#include <QCryptographicHash>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>
#include <set>

namespace manduo::agent {
namespace {
using std::string;

J fields(const J& properties) {
    J required=J::array();
    for(const auto& it:properties.items())required.push_back(it.key());
    return {{"type","object"},{"properties",properties},{"required",required},{"additionalProperties",false}};
}
J choices(const J& items){return {{"enum",items}};}
J words(int limit){return {{"type","string"},{"minLength",1},{"maxLength",limit}};}
J indices(const EvidenceWindow& w) {
    J cols=J::array();
    for(int i=1;i<=w.frames.size();++i)cols.push_back(i);
    return choices(cols);
}
string sha(const QByteArray& bytes) {
    return QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex().toStdString();
}
struct Audit {
    const J& rules;
    const std::function<bool()>& cancel;
    const std::function<void(string,const J&)>& log;

    // Each frame is sent as its own image. A detail is a second view of
    // the same timestamp. It must not change the numbering of later frames.
    J ask(LocalDirector& model,string phase,int round,J context,const J& schema,
          const EvidenceWindow* w,const J& evidence,int tokens,bool details=false) const {
        if(cancel())throw std::runtime_error("已停止");
        QList<QByteArray> images;
        QStringList labels;
        J input={{"phase",phase},{"round",round},{"model",model.modelName().toStdString()},
                 {"images",J::array()}};
        if(w) {
            const auto& proof=w->evidence;
            input["window"]=proof;
            for(const auto key:{"timesMs","cutBefore","translation","frames"})
                if(proof.contains(key))context[key]=proof.at(key);
            context["center"]=proof.at("centerIndex").get<int>()+1;
            auto add=[&](int i,const QByteArray& bytes,bool crop) {
                const auto hash=sha(bytes);
                if(!crop && proof.at("frameSha256").at(i)!=hash)throw std::runtime_error("原片取证帧不一致");
                const int ms=proof.at("timesMs").at(i);
                const string view=crop?"detail":"full";
                input["images"].push_back({{"frame",w->frames[i]},{"ms",ms},{"sha256",hash},{"view",view}});
                images.append(bytes);
                labels.append(QString("\nF%1 %2ms #%3 %4\n").arg(i+1).arg(ms).arg(w->frames[i])
                              .arg(crop?"detail":"full"));
            };
            for(int i=0;i<w->frames.size();++i)add(i,w->fullFrames.at(i),false);
            if(details && w->details.size()==w->frames.size()) {
                for(int i:{0,int(w->frames.size()/2),int(w->frames.size()-1)})add(i,w->details.at(i),true);
                context["detail"]=true;
            }
        }
        auto rule=[&](const string& key){return QString::fromStdString(rules.at(key).get<string>());};
        const auto prompt=rule("common")+"\n"+rule(phase)+"\n"+QString::fromStdString(context.dump())+
            "\nJSON Schema\n"+QString::fromStdString(schema.dump());
        input["prompt"]=prompt.toStdString();
        if(!evidence.is_null())input.update(evidence);
        log("plotInput",input);
        const auto decision=model.complete(prompt,schema,images,{},tokens,labels);
        log("plotDecision",{{"phase",phase},{"round",round},{"result",decision}});
        if(cancel())throw std::runtime_error("已停止");
        return decision;
    }
};
J kind(){return choices({"result","reveal","interaction","motion","pose","unclear"});}
J observation(const EvidenceWindow& w) {
    return fields({{"before",words(36)},{"after",words(36)},{"change",words(48)},{"kind",kind()},
        {"peak",indices(w)},{"subject",words(16)},{"fact",words(19)},{"core",words(16)}});
}
J verdict(const EvidenceWindow& w) {
    const auto col=indices(w);
    const auto test=choices({"confirmed","contradicted","uncertain"});
    const auto optional=choices({"confirmed","absent","contradicted","uncertain"});
    return fields({{"reason",words(66)},{"select",choices({"wide.fact","wide.core","close.fact","close.core","none"})},
        {"claim",choices({"visible","absence","inferred"})},{"subject",test},{"action",test},{"object",optional},{"qualifier",optional},{"time",test},
        {"kind",kind()},{"first",col},{"peak",col},{"last",col},
        {"coverage",choices({"covered","missed","disproved","uncertain"})}});
}
bool major(const J& seen) {
    return seen.at("kind")=="result" || seen.at("kind")=="reveal";
}
int position(const EvidenceWindow& w,const J& seen) {
    return w.frames.at(seen.at("peak").get<int>()-1);
}
struct WindowPass {
    J wide,close,review,verified;
    int round=0;
    EvidenceWindow focus;
};

// A grouped reading may identify a change correctly and still point to a
// neighbouring frame. Never schedule a key result at that unchecked index.
EvidenceWindow isolate(const EvidenceWindow& pool,int i) {
    EvidenceWindow single;
    single.center=pool.frames.at(i);
    single.frames={single.center};
    single.fullFrames={pool.fullFrames.at(i)};
    single.evidence={{"center",single.center},{"centerIndex",0},{"frames",J::array({single.center})},
        {"timesMs",J::array({pool.evidence.at("timesMs").at(i)})},
        {"frameSha256",J::array({pool.evidence.at("frameSha256").at(i)})},{"cutBefore",J::array({false})}};
    return single;
}
J exactSchema(const EvidenceWindow& single) {
    J props=verdict(single).at("properties");
    props["evidence"]=choices({"direct","aftermath","uncertain"});
    return fields(props);
}

void localize(Film& film,const QString& source,const EvidenceWindow& story,int id,int budget,
              WindowPass& pass,Audit& audit,LocalDirector& model,
              const std::function<void(QString)>& progress) {
    const auto pool=film.localizeFrames(source,story,budget);
    const auto target=major(pass.wide)?pass.wide:pass.close;
    audit.log("localization",{{"eventId",id},{"window",pool.evidence},{"target",target}});
    J observations=J::array(),ids=J::array({0});
    const auto singleSchema=fields({{"subject",words(18)},{"change",words(48)},{"kind",kind()},
        {"peak",choices({1})},{"fact",words(19)},{"core",words(16)}});
    for(int i=0;i<pool.frames.size();++i) {
        progress(QString("正在逐帧查证第 %1 段 %2/%3").arg(id).arg(i+1).arg(pool.frames.size()));
        const auto image=isolate(pool,i);
        auto seen=audit.ask(model,"single",100*id+i+1,J::object(),singleSchema,&image,{},290);
        seen["index"]=i+1;
        observations.push_back(seen);
        ids.push_back(i+1);
    }
    progress(QString("正在核对第 %1 段的发生时间").arg(id));
    const auto ref=choices(ids);
    const auto ranking=fields({{"reason",words(75)},{"first",ref},{"second",ref},{"third",ref}});
    const auto order=audit.ask(model,"locate",id,{{"target",target},{"observations",observations}},
                               ranking,nullptr,{},295);
    std::set<int> seen;
    pass.verified={{"accepted",false},{"issues",J::array({"关键变化没有单帧直接证据"})}};
    for(const auto key:{"first","second","third"}) {
        const int index=order.at(key);
        if(!index || !seen.insert(index).second)continue;
        const auto image=isolate(pool,index-1);
        J observation=observations.at(index-1);
        observation.erase("index");
        const int round=100*id+index;
        const auto vote=audit.ask(model,"confirm",round,{{"wide",target},{"close",observation}},
                                  exactSchema(image),&image,{},380);
        const auto result=groundEvent(image,target,observation,vote,audit.rules);
        audit.log("frameGate",{{"eventId",id},{"round",round},{"result",result}});
        if(result.at("accepted")==true) {
            pass={target,observation,vote,result,round,image};
            break;
        }
    }
}

bool needsRepair(const WindowPass& pass) {
    if(!pass.verified.at("accepted").get<bool>())return true;
    if(pass.verified.contains("measurement"))return false;
    return pass.review.at("coverage")=="missed" || pass.review.at("coverage")=="uncertain" ||
        ((major(pass.wide) || major(pass.close)) && !major(pass.verified) &&
         pass.review.at("coverage")!="disproved");
}
}

J reviewPlot(const QString& data,Film& film,const QString& source,const J& initialPlan,
             const J& planSchema,const J& plotRules,std::function<bool()> cancel,
             std::function<void(QString)> progress,std::function<void(string,const J&)> log) {
    Audit audit{plotRules,cancel,log};
    progress("正在分段查找前后变化");
    const auto story=film.storyWindows(source);
    J scans=J::array();
    int cursor=0;
    for(const auto& w:story) {
        if(w.evidence.at("coreBegin")!=cursor || w.evidence.at("coreEnd")<=cursor)
            throw std::runtime_error("原片分析存在空段");
        cursor=w.evidence.at("coreEnd").get<int>();
        scans.push_back(w.evidence);
    }
    if(cursor!=film.frames)throw std::runtime_error("没有看完原片");
    log("coverageScan",{{"windows",scans}});
    // Stateless requests. Do not pass a draft, earlier scene descriptions,
    // the filename or user brief into either independent visual reading.
    LocalDirector judge(data,cancel,LocalDirector::Role::Vision);
    const int count=int(story.size());
    std::vector<WindowPass> passes(count);
    QList<int> centers;
    for(int i=0;i<count;++i) {
        progress(QString("正在对照前后画面 %1/%2").arg(i+1).arg(count));
        const auto& w=story[i];
        auto& pass=passes[i];
        pass.wide=audit.ask(judge,"scan",i+1,J::object(),observation(w),&w,{},370);
        const int peak=position(w,pass.wide);
        // The observer can select an important reveal outside the motion peak.
        // A generic pose cannot suppress a physical change elsewhere in a band.
        centers.append(major(pass.wide)?peak:w.center);
    }
    const auto windows=film.evidenceWindows(source,centers);
    J events=J::array(),unresolved=J::array();
    auto inspect=[&](int i,const EvidenceWindow& w,bool repair) {
        auto& pass=passes[i];
        pass.round=2*i+1+int(repair);
        pass.focus=w;
        pass.close=audit.ask(judge,"inspect",pass.round,J::object(),observation(w),&w,{},370,repair);
        pass.review=audit.ask(judge,"check",pass.round,{{"wide",pass.wide},{"close",pass.close}},
                              verdict(w),&w,{},385,repair);
        pass.verified=groundEvent(w,pass.wide,pass.close,pass.review,plotRules);
    };
    for(int i=0;i<count;++i) {
        progress(QString("正在复核变化、对象与时刻 %1/%2").arg(i+1).arg(count));
        inspect(i,windows.at(i),false);
    }
    int keyCount=0;
    for(const auto& pass:passes)if(major(pass.wide) || major(pass.close) ||
        (pass.verified.at("accepted")==true && major(pass.verified)))++keyCount;
    const int sampleBudget=std::clamp(80/std::max(1,keyCount),6,18);
    // Re-open ambiguous observations at another scale. An unresolved high
    // consequence change cannot silently become a low-stakes opening line.
    for(int i=0;i<count;++i) {
        auto& pass=passes[i];
        const auto& w=story[i];
        const bool important=major(pass.wide) || major(pass.close);
        const bool missing=pass.review.at("coverage")=="missed";
        const bool poseOnly=pass.verified.value("kind","")=="pose" && w.evidence.at("strength")>0.;
        const bool preliminaryKey=important || (pass.verified.at("accepted")==true && major(pass.verified));
        const bool needsExact=preliminaryKey && !pass.verified.contains("measurement");
        if(!needsExact && (needsRepair(pass) || poseOnly)) {
            const int peak=position(w,pass.wide);
            const int center=centers.at(i)==peak?w.center:peak;
            const double radius=std::abs(center-centers.at(i))<film.at(.4)?1.75:.85;
            log("visualRepair",{{"eventId",i+1},{"poseOnly",poseOnly},{"previous",pass.verified},{"center",center},
                {"radiusSeconds",radius},{"reason",pass.review.at("reason")}});
            progress(QString("正在补看第 %1 段及变化细节").arg(i+1));
            const auto next=film.evidenceWindows(source,{center},radius);
            inspect(i,next.front(),true);
        }
        const bool locate=!pass.verified.contains("measurement") &&
            (needsExact || major(pass.close) || (pass.verified.at("accepted")==true && major(pass.verified)));
        J record={{"eventId",i+1},{"strength",w.evidence.at("strength")},{"round",pass.round},
            {"result",pass.verified},{"window",pass.focus.evidence}};
        auto segment=record;
        segment["locate"]=locate;
        if(locate)segment["target"]=major(pass.wide)?pass.wide:pass.close;
        log("segmentGate",segment);
        if(locate) {
            localize(film,source,w,i+1,sampleBudget,pass,audit,judge,progress);
            record.update({{"window",pass.focus.evidence},{"round",pass.round},{"result",pass.verified}});
            if(pass.verified.at("accepted")!=true)unresolved.push_back(i+1);
        } else if(missing && pass.review.at("coverage")!="disproved" &&
                  !pass.verified.contains("measurement")) {
            unresolved.push_back(i+1);
        }
        log("eventGate",record);
        events.push_back(record);
    }
    const int limit=planSchema.at("properties").at("lines").at("maxItems");
    const auto scheduleNow=[&](){return scheduleEvents(events,limit,film.at(3.5),film.frames/film.duration());};
    auto schedule=scheduleNow();
    // The union of alternatives may hide an omission: two separate peaks
    // can have identical wording, so no individual option contains both.
    if(schedule.at("coveredCount")<schedule.at("requiredCount")) {
        const auto priority=schedule.at("priority");
        for(const auto& number:priority) {
            const int id=number.get<int>();
            auto& event=events.at(id-1).at("result");
            const auto& pass=passes.at(id-1);
            const auto& w=pass.focus;
            auto schema=w.frames.size()==1?exactSchema(w):verdict(w);
            const auto& excluded=event.at("lines").front();
            J candidates=J::array({"none"});
            for(const auto key:{"fact","core"}) {
                if(pass.wide.at(key)!=excluded)candidates.push_back(string("wide.")+key);
                if(pass.close.at(key)!=excluded)candidates.push_back(string("close.")+key);
            }
            if(candidates.size()==1)continue;
            schema["properties"]["select"]=choices(candidates);
            progress(QString("正在复核第 %1 段的另一种说法").arg(id));
            const auto vote=audit.ask(judge,"alternate",id,{{"wide",pass.wide},{"close",pass.close},
                {"excluded",excluded}},schema,&w,{},385);
            const auto other=groundEvent(w,pass.wide,pass.close,vote,plotRules);
            log("alternateGate",{{"eventId",id},{"result",other}});
            if(other.at("accepted")==true && other.at("kind")==event.at("kind") &&
               other.at("firstFrame")==event.at("firstFrame") && other.at("endFrame")==event.at("endFrame") &&
               other.at("frame")==event.at("frame")) {
                event["lines"].push_back(other.at("lines").front());
                schedule=scheduleNow();
                if(schedule.at("coveredCount")==schedule.at("requiredCount"))break;
            }
        }
    }
    log("plotSchedule",schedule);
    const auto& options=schedule.at("options");
    J unsupported=J::array();
    for(const auto& line:initialPlan.at("lines")) {
        bool matched=false;
        for(const auto& event:events) {
            const auto& verified=event.at("result");
            if(verified.at("accepted")!=true)continue;
            const auto& lines=verified.at("lines");
            if(std::find(lines.begin(),lines.end(),line.at("text"))!=lines.end())matched=true;
        }
        if(!matched)unsupported.push_back(line.at("text"));
    }
    log("plotGate",{{"round",0},{"passed",false},{"issues",J::array({"初稿缺少原帧绑定，按各段核实结果重新编排"})},
        {"unverified",unsupported},{"priority",schedule.at("priority")},{"unresolved",unresolved}});
    if(options.empty() || !unresolved.empty() || schedule.at("coveredCount")<schedule.at("requiredCount"))
        throw std::runtime_error("补看后仍有关键画面无法确认，未提交配音配乐");
    J ids=J::array(),proposals=J::array();
    for(const auto& option:options) {
        ids.push_back(option.at("id"));
        J summary=J::array();
        for(const auto& line:option.at("lines"))summary.push_back({line.at("sec"),line.at("text")});
        proposals.push_back({{"id",option.at("id")},{"lines",summary}});
    }
    J context={{"durationSec",film.duration()},{"options",proposals}};
    if(plotRules.contains("brief"))context["brief"]=plotRules.at("brief");
    const auto schema=fields({{"optionId",choices(ids)},{"idea",words(72)},{"scoreA",words(380)},{"scoreB",words(380)}});
    const auto fit=fields({{"music",choices({"fits","conflict","uncertain"})},{"reason",words(56)}});
    for(int round=1;round<=3;++round) {
        progress(round==1?"正在按核实的画面重编旁白与配乐":"正在根据复核意见返修配乐");
        const auto choice=audit.ask(judge,"rewrite",round,context,schema,{},{},740);
        J revised=initialPlan;
        const int selected=choice.at("optionId");
        revised["lines"]=options.at(selected-1).at("lines");
        QStringList scene;
        for(const auto& line:revised.at("lines"))scene.append(QString::fromStdString(line.at("text").get<string>()));
        revised["scene"]=scene.join("，").toStdString();
        for(const auto key:{"idea","scoreA","scoreB"})revised[key]=choice.at(key);
        J issues=J::array();
        // These are alternatives, never two simultaneous layers. Each
        // review sees only one candidate and the approved visual cues.
        int attempt=2*(round-1);
        for(const string key:{"scoreA","scoreB"}) {
            const auto checked=audit.ask(judge,"fit",++attempt,{{"durationSec",film.duration()},
                {"lines",revised.at("lines")},{"instrumental",choice.at(key)}},fit,{},
                {{"candidate",key},{"proposal",round}},220);
            if(checked.at("music")!="fits")issues.push_back({{"candidate",key},{"reason",checked.at("reason")}});
        }
        if(choice.at("scoreA")==choice.at("scoreB"))issues.push_back("两套配乐没有差异");
        log("plotGate",{{"round",round},{"optionId",selected},{"passed",issues.empty()},{"issues",issues}});
        if(issues.empty())return revised;
        context["previous"]=choice;
        context["issues"]=issues;
    }
    throw std::runtime_error("返修后的配乐与已核实画面仍不匹配");
}
}
