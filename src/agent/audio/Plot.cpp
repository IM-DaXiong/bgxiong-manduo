#include "Plot.h"
#include "Grounding.h"
#include "Coverage.h"
#include "LocalDirector.h"
#include <QCryptographicHash>
#include <QBuffer>
#include <QPainter>
#include <QImage>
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

    LocalDirector::Observer observer(string phase,int round) const {
        return [this,phase=std::move(phase),round](J metric) {
            metric["phase"]=phase;
            metric["round"]=round;
            log("modelCall",metric);
        };
    }
    J strip(LocalDirector& model,const string& phase,int id,const EvidenceWindow& w,const J& schema) const {
        // Put all five views on one image plane. This keeps the same scale
        // and coordinate system and avoids ambiguous multi-image references.
        QImage sheet;
        J sources=J::array();
        for(int i=0;i<5;++i) {
            const auto& jpeg=w.details.at(i);
            const auto digest=sha(jpeg);
            if(w.evidence.at("detailSha256").at(i)!=digest)throw std::runtime_error("交接取证摘要不一致");
            const auto part=QImage::fromData(jpeg,"JPEG");
            if(part.isNull() || part.width()!=part.height())throw std::runtime_error("交接局部解码失败");
            if(!i) {
                sheet=QImage(5*part.width()+8,part.height(),QImage::Format_RGB32);
                sheet.fill(Qt::black);
            }
            if(part.height()!=sheet.height())throw std::runtime_error("局部取证范围不一致");
            QPainter painter(&sheet);
            painter.drawImage(i*(part.width()+2),0,part);
            sources.push_back({{"frame",w.frames.at(i)},{"sha256",digest}});
        }
        QBuffer bytes;
        if(!bytes.open(QIODevice::WriteOnly) || !sheet.save(&bytes,"JPEG",95))
            throw std::runtime_error("无法生成交接序列");
        const auto prompt=QString::fromStdString(rules.at("common").get<string>()+"\n"+
            rules.at(phase).get<string>()+"\n{}\nJSON Schema\n"+schema.dump());
        const QString label=phase=="sequence"?"F1 F2 F3 F4 F5":"";
        log("plotInput",{{"phase",phase},{"round",id},{"model",model.modelName().toStdString()},
            {"window",w.evidence},{"prompt",prompt.toStdString()},{"sources",sources},
            {"images",J::array({J{{"sha256",sha(bytes.data())},{"view","strip"},{"label",label.toStdString()}}})}});
        if(cancel())throw std::runtime_error("已停止");
        const auto decision=model.complete(prompt,schema,{bytes.data()},{},310,{label},observer(phase,id));
        log("plotDecision",{{"phase",phase},{"round",id},{"result",decision}});
        if(cancel())throw std::runtime_error("已停止");
        return decision;
    }

    // Each frame is sent as its own image. A detail is a second view of
    // the same timestamp. It must not change the numbering of later frames.
    J ask(LocalDirector& model,string phase,int round,J context,const J& schema,
          const EvidenceWindow* w,const J& evidence,int tokens) const {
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
            const int mid=proof.at("centerIndex"),last=int(w->frames.size())-1;
            // Show the endpoints separately from the decisive instant.
            // Never ask a model to recover an index from a seven-image set.
            QList<int> shown;
            if(phase=="boundary")shown={0,last};
            if(phase=="focus" || phase=="revise")shown={mid-1,mid,mid+1};
            if(phase=="challenge")shown={mid};
            if(!shown.isEmpty()) {
                context["shown"]=J::array();
                for(int i:shown) {
                    add(i,w->fullFrames.at(i),false);
                    context["shown"].push_back(i+1);
                }
            } else if(phase=="contact") {
                context["crop"]=proof.at("crop");
                for(int i=0;i<=last;++i) {
                    if(proof.at("detailSha256").at(i)!=sha(w->details.at(i)))
                        throw std::runtime_error("局部交互画面与原帧不符");
                    add(i,w->details.at(i),true);
                }
            } else {
                for(int i=0;i<=last;++i)add(i,w->fullFrames.at(i),false);
            }
        }
        auto rule=[&](const string& key){return QString::fromStdString(rules.at(key).get<string>());};
        const auto prompt=rule("common")+"\n"+rule(phase)+"\n"+QString::fromStdString(context.dump())+
            "\nJSON Schema\n"+QString::fromStdString(schema.dump());
        input["prompt"]=prompt.toStdString();
        if(!evidence.is_null())input.update(evidence);
        log("plotInput",input);
        const auto decision=model.complete(prompt,schema,images,{},tokens,labels,observer(phase,round));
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

};

// A still supplies an independent observation, never an approval.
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
J discover(const EvidenceWindow& pool,const J& observations,const J& overview,int segment,
           const Audit& audit,LocalDirector& model) {
    const auto index=indices(pool);
    const auto candidate=fields({{"index",index},{"other",index},{"change",words(32)}});
    const J list={{"type","array"},{"minItems",0},{"maxItems",3},{"items",candidate}};
    return audit.ask(model,"discover",segment,{{"observations",observations},{"overview",overview}},
                     fields({{"reason",words(64)},{"relations",list},{"effects",list}}),nullptr,{},500);
}
struct Lead {
    string channel;
    std::vector<int> indices;
    J target;
    bool required;
};

// Time order and shot boundaries are properties of the decoded source, not
// answers the model can override. Independently nominate missed transitions.
std::vector<Lead> leads(const EvidenceWindow& pool,const J& observations,const J& findings,
                        const J& wide,const J& close,const J& contact,const Film& film) {
    const int n=int(observations.size());
    auto same=[&](int a,int b) {
        if(a>b)std::swap(a,b);
        if(a<1 || b>n)return false;
        for(int j=a;j<b;++j)if(observations.at(j).at("cutBefore")==true)return false;
        return true;
    };
    auto frame=[&](int index){return pool.frames.at(index-1);};
    auto get=[&](int index,const char* key){return observations.at(index-1).at(key).get<string>();};
    std::vector<Lead> result;
    auto add=[&](string channel,int selected,int other,const J& target,bool required) {
        if(!same(selected,selected))return;
        Lead lead{channel,{},target,required};
        auto offer=[&](int k) {
            if(!same(k,selected) || !same(std::max(1,k-1),std::min(n,k+1)) ||
               frame(k)<=0 || frame(k)>=film.frames-1 ||
               std::find(lead.indices.begin(),lead.indices.end(),k)!=lead.indices.end())return;
            if(channel=="effect" && get(k,"phase")=="trace")return;
            lead.indices.push_back(k);
        };
        // A record of the process itself outranks a description of what
        // remained. In a transfer favour the overlap or switch of holders.
        auto direct=[&](int k) {
            if(!same(k,selected))return false;
            return channel=="effect"?get(k,"phase")=="active":get(k,"holder")=="shared";
        };
        if(direct(selected))offer(selected);
        if(direct(other))offer(other);
        for(int distance=1;distance<=2;++distance)
            for(int k:{selected-distance,selected+distance})if(direct(k))offer(k);
        offer(selected);
        if(std::abs(other-selected)<=3)offer(other);
        offer(selected-1);
        offer(selected+1);
        if(lead.indices.size()>3)lead.indices.resize(3);
        if(lead.indices.empty())return;
        for(auto& earlier:result) {
            if(earlier.channel!=channel || !same(earlier.indices.front(),lead.indices.front()))continue;
            if(earlier.indices.front()!=lead.indices.front()) {
                // Only coalesce a second detector's support for the same
                // candidate, not two independently named changes.
                if(earlier.required && required)continue;
                if(std::find(earlier.indices.begin(),earlier.indices.end(),lead.indices.front())==
                   earlier.indices.end())continue;
            }
            earlier.required|=required;
            return;
        }
        result.push_back(std::move(lead));
    };
    if(contact.at("relation")=="transfer") {
        int point=1;
        for(int k=2;k<=n;++k)if(std::abs(frame(k)-pool.center)<std::abs(frame(point)-pool.center))point=k;
        add("relation",point,point+1,contact.at("change"),true);
    }
    for(const auto& k:{"relations","effects"})
        for(const auto& item:findings.at(k))
            add(string(k)=="relations"?"relation":"effect",item.at("index"),item.at("other"),item.at("change"),true);

    int held=0;
    for(int i=1;i<=n;++i) {
        const auto holder=get(i,"holder");
        if(!same(held,i))held=0;
        if(holder=="main" || holder=="other") {
            if(held && holder!=get(held,"holder") && frame(i)-frame(held)<=film.at(1.7)) {
                int center=i;
                for(int k=held+1;k<i;++k)if(get(k,"holder")=="shared")center=k;
                add("relation",center,held,{{"from",observations.at(held-1)},{"to",observations.at(i-1)}},false);
            }
            held=i;
        }
        if(get(i,"phase")=="active" && frame(i)>=pool.evidence.at("coreBegin").get<int>() &&
           frame(i)<pool.evidence.at("coreEnd").get<int>() &&
           (!same(i-1,i) || get(i-1,"phase")!="active" || frame(i-1)<pool.evidence.at("coreBegin").get<int>()))
            add("effect",i,i+1,observations.at(i-1).at("visible"),false);
    }
    // A wide view can catch an event between two isolated observations.
    for(const auto& view:{wide,close}) {
        if(!major(view) && view.at("kind")!="interaction")continue;
        const string channel=major(view)?"effect":"relation";
        auto matched=std::find_if(result.begin(),result.end(),[&](const Lead& x){return x.channel==channel;});
        if(matched!=result.end()) {
            if(!matched->required) {
                matched->target=view.at("fact");
                matched->required=true;
            }
            continue;
        }
        int point=1;
        for(int k=2;k<=n;++k)if(std::abs(frame(k)-pool.center)<std::abs(frame(point)-pool.center))point=k;
        add(channel,point,point+1,view.at("fact"),true);
    }
    return result;
}
J focusSchema() {
    return fields({{"before",words(31)},{"after",words(31)},{"visible",words(38)},
             {"stage",choices({"active","before","after","unclear"})},{"text",words(10)},{"verb",words(5)}});
}
J challengeSchema() {
    const auto test=choices({"confirmed","contradicted","uncertain"});
    return fields({{"reason",words(52)},{"transition",choices({"changed","same","unclear"})},
        {"evidence",choices({"direct","before","aftermath","uncertain"})},
        {"claim",choices({"visible","absence","inferred"})},{"subject",test},{"action",test},{"object",test},{"time",test},
        {"qualifier",choices({"confirmed","absent","contradicted","uncertain"})},
        {"coverage",choices({"covered","missed","disproved","uncertain"})}});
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
    J events=J::array(),unresolved=J::array(),minor=J::array();
    int attemptId=0;
    for(int i=0;i<count;++i) {
        auto& pass=passes[i];
        const int id=i+1;
        const auto& w=story.at(i);
        const auto& detail=windows.at(i);
        progress(QString("正在复核第 %1 段的前后变化").arg(id));
        pass.close=audit.ask(judge,"inspect",id,J::object(),observation(detail),&detail,{},370);
        pass.review=audit.ask(judge,"check",id,{{"wide",pass.wide},{"close",pass.close}},
                              verdict(detail),&detail,{},385);
        pass.verified=groundEvent(detail,pass.wide,pass.close,pass.review,plotRules);
        const bool measured=pass.verified.contains("measurement");
        J record={{"eventId",id},{"segment",id},{"strength",w.evidence.at("strength")},{"round",id},
                  {"result",pass.verified},{"window",detail.evidence},{"measured",measured}};
        log("segmentGate",record);
        if(pass.verified.at("accepted")==true &&
           (pass.verified.at("kind")=="motion" || pass.verified.at("kind")=="pose"))minor.push_back(record);
        // A measured, coherent translation has no independent object event
        // unless the wide view also reports one.
        if(measured && pass.wide.at("kind")=="motion")continue;

        const auto pool=film.localizeFrames(source,w,13);
        log("localization",{{"eventId",id},{"window",pool.evidence}});
        J observations=J::array();
        const auto state=fields({{"item",words(15)},{"holder",choices({"main","other","shared","free","unclear"})},
            {"phase",choices({"active","trace","stable","unclear"})},{"visible",words(42)}});
        for(int j=0;j<pool.frames.size();++j) {
            progress(QString("正在核实第 %1 段的物体关系 %2/%3").arg(id).arg(j+1).arg(pool.frames.size()));
            const auto image=isolate(pool,j);
            auto s=audit.ask(judge,"state",100*id+j+1,J::object(),state,&image,{},210);
            s.update({{"index",j+1},{"frame",pool.frames.at(j)},{"cutBefore",pool.evidence.at("cutBefore").at(j)}});
            observations.push_back(s);
        }
        const auto found=discover(pool,observations,pass.wide,id,audit,judge);
        // Infer the change of controller independently of whole-frame
        // identity labels. Follow a fixed crop, never a re-centred object.
        const auto contactSchema=fields({{"before",words(34)},{"after",words(34)},{"contact",words(42)},
            {"relation",choices({"transfer","single","none","unclear"})},{"change",words(24)}});
        const auto contact=audit.ask(judge,"contact",id,J::object(),contactSchema,&detail,{},295);
        const bool declared=contact.at("relation")=="transfer";
        const bool conflict=contact.at("before")!=contact.at("after") && participantSeen(observations,detail,plotRules);
        const auto& cuts=detail.evidence.at("cutBefore");
        bool exchange=false;
        if((declared || conflict) && detail.frames.size()==5 &&
           std::all_of(cuts.begin(),cuts.end(),[](const J& c){return c==false;})) {
            progress(QString("正在复查第 %1 段的交接过程").arg(id));
            const J sequence=audit.strip(judge,"sequence",id,detail,fields({
                {"item",words(12)},{"kind",choices({"single","touch","drop","transfer","unknown"})},
                {"moment",choices({0,1,2,3,4,5})},{"reason",words(60)}}));
            const auto yn=choices({"yes","no","unclear"});
            const J support=audit.strip(judge,"support",id,detail,fields({{"account",words(60)},{"item",words(15)},
                {"receive",yn},{"release",yn},{"same",yn},{"touch",yn}}));
            const auto checked=groundExchange(detail,observations,contact,sequence,support,pass.close,plotRules);
            // Distinct namespace for interval and single-frame attempts.
            const J gate={{"segment",id},{"round",-id},{"window",detail.evidence},{"result",checked}};
            log("exchangeGate",gate);
            if(checked.at("accepted")==true) {
                exchange=true;
                auto event=gate;
                event.update({{"eventId",events.size()+1},{"strength",w.evidence.at("strength")}});
                events.push_back(event);
            } else if(!declared && (sequence.at("kind")=="transfer" ||
                       (support.at("receive")=="yes" && support.at("release")=="yes")))unresolved.push_back(id);
        }
        auto contactLead=contact;
        if(exchange)contactLead["relation"]="resolved";
        const auto candidates=leads(pool,observations,found,pass.wide,pass.close,contactLead,film);
        auto missing=[&](const string& channel){
            return std::none_of(candidates.begin(),candidates.end(),[&](const Lead& l){
                return l.channel==channel && l.required;
            });
        };
        if((missing("effect") && (major(pass.wide) || major(pass.close) || !found.at("effects").empty())) ||
           (!exchange && missing("relation") && (pass.wide.at("kind")=="interaction" || pass.close.at("kind")=="interaction" ||
                                    !found.at("relations").empty() || contact.at("relation")=="transfer")) ||
           (!exchange && candidates.empty() && pass.review.at("coverage")=="missed"))
            unresolved.push_back(id);
        for(const auto& lead:candidates) {
            // A sparse pool can contain exactly one direct observation.
            // Get independent, nearby source frames in the same shot to
            // repair wording or timing instead of drifting into a trace.
            std::vector<int> indices,instants;
            auto addInstant=[&](int index,int offset) {
                const int original=pool.frames.at(index-1),frame=original+offset;
                if(instants.size()>=3 || std::find(instants.begin(),instants.end(),frame)!=instants.end())return;
                // Segment edges have real neighbours in the original; sample
                // inward for retries and recheck the shot on the decoded strip.
                if(frame<=0 || frame>=film.frames-1 ||
                   (index==1?offset<0:frame<=pool.frames.at(index-2)) ||
                   (index==pool.frames.size()?offset>0:frame>=pool.frames.at(index)))return;
                indices.push_back(index);
                instants.push_back(frame);
            };
            const int first=lead.indices.front();
            addInstant(first,0);
            for(int index:lead.indices) {
                const auto& seen=observations.at(index-1);
                if(lead.channel=="effect" && seen.at("phase")=="active")addInstant(index,0);
            }
            const int nearby=std::max(1,film.at(.12));
            addInstant(first,nearby);
            addInstant(first,-nearby);
            for(int index:lead.indices)addInstant(index,0);
            log("nomination",{{"segment",id},{"channel",lead.channel},{"indices",indices},{"centers",instants},
                              {"target",lead.target},{"required",lead.required}});
            bool proved=false;
            int disproved=0,examined=0;
            J correction;
            for(int frame:instants) {
                const bool repair=examined>0;
                auto cut=film.transitionWindow(source,frame,repair?1.1:.78);
                const auto mid=cut.frames.indexOf(frame);
                if(mid<=0 || mid+1>=cut.frames.size())continue;
                J neighbors=J::array();
                for(const auto& o:observations)
                    if(o.at("frame")>=cut.evidence.at("shotBegin") && o.at("frame")<cut.evidence.at("shotEnd") &&
                       std::abs(o.at("frame").get<int>()-frame)<=film.at(1.3))neighbors.push_back(o);
                progress(QString(repair?"正在按独立复核意见返修第 %1 段":"正在核对第 %1 段的连续画面").arg(id));
                ++attemptId;
                ++examined;
                const auto boundary=audit.ask(judge,"boundary",attemptId,{{"channel",lead.channel}},
                    fields({{"before",words(34)},{"after",words(34)},{"change",words(45)}}),&cut,{},240);
                J question={{"channel",lead.channel},{"observations",neighbors},{"target",lead.target},{"boundary",boundary}};
                if(repair) {
                    question["correction"]=correction;
                    log("visualRepair",{{"segment",id},{"round",attemptId},{"previous",correction},{"frame",frame}});
                }
                auto proposed=audit.ask(judge,"focus",attemptId,question,focusSchema(),&cut,{},330);
                J omitted=J::array();
                if(lead.channel=="effect" && proposed.at("stage")=="active") {
                    const auto proof=resultEvidence(lead.target,boundary,proposed);
                    omitted=proof.at("missing");
                    if(!omitted.empty() && !proof.at("options").empty()) {
                        const auto patch=audit.ask(judge,"revise",attemptId,{{"original",proposed},{"evidence",proof}},
                            fields({{"text",choices(proof.at("options"))},{"verb",words(5)}}),&cut,{},140);
                        log("resultRepair",{{"round",attemptId},{"frame",frame},{"previous",proposed},{"evidence",proof},{"patch",patch}});
                        proposed.update(patch);
                        omitted=resultEvidence(lead.target,boundary,proposed).at("missing");
                    }
                }
                const auto challenge=audit.ask(judge,"challenge",attemptId,{{"channel",lead.channel},
                    {"proposal",proposed},{"target",lead.target},{"observations",neighbors},{"boundary",boundary}},challengeSchema(),&cut,{},355);
                auto result=groundTransition(cut,lead.channel,proposed,challenge,plotRules);
                if(!omitted.empty())result={{"accepted",false},{"issues",J::array({"短句遗漏独立证实的结果"})}};
                log("frameGate",{{"round",attemptId},{"segment",id},{"channel",lead.channel},
                                 {"window",cut.evidence},{"result",result}});
                if(result.at("accepted")!=true) {
                    if(omitted.empty() && challenge.at("coverage")=="disproved")++disproved;
                    correction={{"issues",result.at("issues")},{"diagnosis",challenge.at("reason")}};
                    continue;
                }
                proved=true;
                // Repeated nominations in adjacent overlapping margins may be
                // the same occurrence. Never collapse two separated episodes.
                bool duplicate=false;
                for(const auto& prior:events) {
                    const int earlier=prior.at("result").at("frame");
                    if(prior.at("result").at("kind")!=result.at("kind") ||
                       earlier<cut.evidence.at("shotBegin").get<int>() ||
                       earlier>=cut.evidence.at("shotEnd").get<int>() ||
                       std::abs(frame-earlier)>film.at(1.))continue;
                    // A long action can straddle two bands. Require a separate
                    // replay of both centres and intermediate frames
                    // before treating them as one. Proximity is not proof.
                    const auto replay=film.transitionWindow(source,earlier,
                        std::max(.12,std::abs(frame-earlier)*film.duration()/film.frames));
                    const auto match=choices({"same","different","unknown"});
                    const auto comparison=fields({{"identity",match},{"change",match},
                        {"trajectory",choices({"continuous","restart","unknown"})},{"reason",words(52)}});
                    const auto prev=prior.at("round").get<int>();
                    const auto verdict=audit.ask(judge,"continuity",attemptId*1000+prev,
                        {{"a",prior.at("result")},{"b",result}},comparison,&replay,{},245);
                    if(verdict.at("identity")=="same" && verdict.at("change")=="same" &&
                       verdict.at("trajectory")=="continuous") {
                        duplicate=true;
                        log("sameOccurrence",{{"round",attemptId},{"prior",prior.at("eventId")}});
                        break;
                    }
                }
                if(!duplicate)
                    events.push_back({{"eventId",events.size()+1},{"segment",id},{"round",attemptId},
                        {"window",cut.evidence},{"strength",w.evidence.at("strength")},{"result",result}});
                break;
            }
            if(!proved && lead.required && (!examined || disproved!=examined))unresolved.push_back(id);
        }
    }
    const bool critical=!events.empty();
    if(!critical)events=minor;
    for(const auto& record:events)log("eventGate",record);
    const int limit=critical?int(events.size()):planSchema.at("properties").at("lines").at("maxItems").get<int>();
    const auto schedule=scheduleEvents(events,limit,film.at(3.5),film.frames/film.duration());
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
        J actual=J::array();
        for(const auto& line:revised.at("lines"))actual.push_back(line.at("eventId"));
        if(critical && actual!=schedule.at("priority"))
            throw std::runtime_error("复核选稿后仍有关键动作缺失或顺序不符");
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
