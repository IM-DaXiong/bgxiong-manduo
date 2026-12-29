#include "Plot.h"
#include "Grounding.h"
#include "LocalDirector.h"
#include <QCryptographicHash>
#include <QImage>
#include <QBuffer>
#include <QPainter>
#include <algorithm>
#include <cmath>
#include <vector>
#include <stdexcept>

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

string sha(const QByteArray& bytes) {
    return QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex().toStdString();
}

// Draw source indices without depending on an installed font or a GUI event loop.
void number(QPainter& p,int x,int y,int index) {
    static constexpr int masks[]={63,6,91,79,102,109,125,7,127,111};
    const QRect bars[]={{2,0,8,2},{10,2,2,8},{10,12,2,8},{2,20,8,2},{0,12,2,8},{0,2,2,8},{2,10,8,2}};
    for(int digit:{index/10,index%10}) {
        for(int b=0;b<7;++b)if(masks[digit]&(1<<b))
            p.fillRect(bars[b].translated(x,y),Qt::white);
        x+=16;
    }
}

QByteArray sheet(const QList<QByteArray>& frames,int columns,int bound) {
    const auto first=QImage::fromData(frames.front(),"JPEG");
    if(first.isNull())throw std::runtime_error("无法解码时序图像");
    const auto size=first.size().scaled(bound,bound,Qt::KeepAspectRatio);
    const int w=size.width()+4,h=size.height()+30;
    QImage page(w*columns,h*((int(frames.size())+columns-1)/columns),QImage::Format_RGB32);
    page.fill(Qt::black);
    QPainter painter(&page);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    for(int i=0;i<frames.size();++i) {
        const auto frame=QImage::fromData(frames[i],"JPEG");
        if(frame.size()!=first.size())throw std::runtime_error("时序画面尺寸不一致");
        const int x=i%columns*w,y=i/columns*h;
        number(painter,x+3,y+3,i+1);
        painter.drawImage(QRect(QPoint(x+2,y+27),size),frame);
    }
    painter.end();
    QBuffer bytes;
    if(!bytes.open(QIODevice::WriteOnly) || !page.save(&bytes,"JPEG",95))
        throw std::runtime_error("无法生成时序对照图");
    return bytes.data();
}

struct Audit {
    const J& rules;
    const std::function<bool()>& cancel;
    const std::function<void(string,const J&)>& log;

    J ask(LocalDirector& model,string phase,int round,const J& context,const J& schema,
          const QByteArray& image,const J& evidence,int tokens) const {
        if(cancel())throw std::runtime_error("已停止");
        auto rule=[&](const string& key){return QString::fromStdString(rules.at(key).get<string>());};
        const auto prompt=rule("common")+"\n"+rule(phase)+"\n"+QString::fromStdString(context.dump())+
            "\nJSON Schema\n"+QString::fromStdString(schema.dump());
        QList<QByteArray> images;
        QStringList labels;
        if(!image.isEmpty()){
            images.append(image);
            labels.append("01 ...");
        }
        J input={{"phase",phase},{"round",round},{"model",model.modelName().toStdString()},
                 {"imageSha256",image.isEmpty()?J(nullptr):J(sha(image))},{"prompt",prompt.toStdString()}};
        if(!evidence.is_null())input.update(evidence);
        log("plotInput",input);
        const auto decision=model.complete(prompt,schema,images,{},tokens,labels);
        log("plotDecision",{{"phase",phase},{"round",round},{"result",decision}});
        if(cancel())throw std::runtime_error("已停止");
        return decision;
    }
};

J observation(int count,bool writer) {
    J columns=J::array();
    for(int i=1;i<=count;++i)columns.push_back(i);
    const auto col=choices(columns);
    J description={{"actor",words(18)},{"action",words(24)},{"object",words(18)},
        {"relation",choices({"contact","none","uncertain"})},
        {"first",col},{"peak",col},{"last",col},{"visibility",choices({"clear","uncertain","blocked"})},
        {"direction",choices({"left","right","up","down","still","other"})},{"change",words(56)}};
    if(writer) {
        description["line"]=words(18);
        description["simple"]=words(18);
    }
    return fields(description);
}

J verdict() {
    const auto match=choices({"confirmed","contradicted","uncertain"});
    return fields({{"actor",match},{"action",match},{"time",match},
        {"object",choices({"confirmed","absent","contradicted","uncertain"})},
        {"line",choices({"supported","unsupported","uncertain"})},
        {"simple",choices({"actionOnly","unsupported","uncertain"})},{"reason",words(60)}});
}

struct Event {
    EvidenceWindow window;
    J local,witness,accepted;
};

QList<int> nominate(Film& film,const QString& source,Audit& audit,LocalDirector& model) {
    const auto samples=film.plotFrames(source);
    J frames=J::array(),indices=J::array(),seconds=J::array();
    QList<QByteArray> images;
    for(const auto& sample:samples) {
        const int id=int(images.size())+1;
        const double sec=std::round(1000.*sample.frame*film.duration()/film.frames)/1000.;
        indices.push_back(id);
        seconds.push_back(sec);
        frames.push_back({{"id",id},{"frame",sample.frame},{"sec",sec},{"sampling",sample.sampling.toStdString()},
                          {"jpegSha256",sha(sample.jpeg)}});
        images.append(sample.jpeg);
    }
    const int columns=std::clamp(int(std::round(std::sqrt(double(images.size())*
        film.metadata.at("height").get<double>()/film.metadata.at("width").get<double>()))),2,8);
    const auto overview=sheet(images,columns,images.size()>24?208:244);
    const int n=std::min(5,int(samples.size()));
    const auto entry=fields({{"index",choices(indices)},{"visible",words(32)}});
    const auto schema=fields({{"moments",{{"type","array"},{"minItems",n},{"maxItems",n},{"items",entry}}}});
    const auto scan=audit.ask(model,"observe",0,{{"columns",columns},{"timeSec",seconds}},schema,overview,
        {{"frames",frames}},590);
    QList<int> centers;
    for(const auto& moment:scan.at("moments")) {
        const int frame=samples.at(moment.at("index").get<int>()-1).frame;
        if(std::none_of(centers.begin(),centers.end(),[&](int prior){return std::abs(frame-prior)<film.at(1.35);}))
            centers.append(frame);
    }
    // Clustered nominations must not make the rest of the clip invisible.
    for(int i:{int(samples.size())-1,int(samples.size())/2,0}) {
        if(centers.size()>=n)break;
        const int frame=samples.at(i).frame;
        if(std::none_of(centers.begin(),centers.end(),[&](int prior){return std::abs(frame-prior)<film.at(1.35);}))
            centers.append(frame);
    }
    if(centers.empty())throw std::runtime_error("未找到可核实的原片时刻");
    return centers;
}

J timestamps(const EvidenceWindow& window) {
    J context={{"center",window.evidence.at("centerIndex").get<int>()+1},{"timesMs",window.evidence.at("timesMs")},{"cutBefore",window.evidence.at("cutBefore")}};
    if(window.evidence.contains("translation"))context["translation"]=window.evidence.at("translation");
    return context;
}

J alternatives(const std::vector<Event>& events,const Film& film,int requested) {
    std::vector<int> valid;
    for(int i=0;i<int(events.size());++i)
        if(events[i].accepted.at("accepted")==true)valid.push_back(i);
    std::stable_sort(valid.begin(),valid.end(),[&](int a,int b){
        return events[a].accepted.at("frame")<events[b].accepted.at("frame");
    });
    // At most five windows with two independently reviewed readings each.
    // Keep the highest-ranked verified change; never move it to fill a gap.
    J options=J::array(),lines=J::array();
    int longest=0;
    if(valid.empty())return options;
    const int focus=*std::min_element(valid.begin(),valid.end());
    auto collect=[&](auto& visit,int from,bool hasFocus)->void {
        if(hasFocus && int(lines.size())>=longest) {
            if(int(lines.size())>longest) {
                options.clear();
                longest=int(lines.size());
            }
            options.push_back({{"id",int(options.size())+1},{"lines",lines}});
        }
        if(int(lines.size())>=requested)return;
        for(int i=from;i<int(valid.size());++i) {
            const auto& event=events[valid[i]].accepted;
            const int frame=event.at("frame");
            if(!lines.empty() && frame-lines.back().at("frame").get<int>()<film.at(3.5))continue;
            for(const auto& text:event.at("lines")) {
                if(std::any_of(lines.begin(),lines.end(),[&](const J& line){return line.at("text")==text;}))continue;
                lines.push_back({{"eventId",valid[i]+1},{"frame",frame},{"firstFrame",event.at("firstFrame")},
                    {"endFrame",event.at("endFrame")},{"sec",std::round(frame*film.duration()*1000./film.frames)/1000.},
                    {"text",text}});
                visit(visit,i+1,hasFocus || valid[i]==focus);
                lines.erase(lines.end()-1);
            }
        }
    };
    collect(collect,0,false);
    return options;
}
}

J reviewPlot(const QString& data,Film& film,const QString& source,const J& initialPlan,
             const J& planSchema,const J& plotRules,std::function<bool()> cancel,
             std::function<void(QString)> progress,std::function<void(string,const J&)> log) {
    Audit audit{plotRules,cancel,log};
    std::vector<Event> events;
    {
        progress("正在寻找关键变化和重复出现的时刻");
        LocalDirector reader(data,cancel,LocalDirector::Role::Vision);
        const auto centers=nominate(film,source,audit,reader);
        for(const auto& w:film.evidenceWindows(source,centers)) {
            const int id=int(events.size())+1;
            progress(QString("正在分段核实动作和接触对象 %1/%2").arg(id).arg(centers.size()));
            const auto seen=audit.ask(reader,"inspect",id,timestamps(w),observation(int(w.frames.size()),true),
                                      w.jpeg,{{"window",w.evidence}},440);
            events.push_back({w,seen,{},{}});
        }
    }
    {
        LocalDirector witness(data,cancel,LocalDirector::Role::Witness);
        int id=0;
        for(auto& event:events) {
            const auto& w=event.window;
            progress(QString("正在独立复看原画面 %1/%2").arg(++id).arg(events.size()));
            event.witness=audit.ask(witness,"witness",id,timestamps(w),observation(int(w.frames.size()),false),
                sheet(w.fullFrames,int(w.frames.size()),344),{{"window",w.evidence}},360);
        }
    }
    LocalDirector judge(data,cancel,LocalDirector::Role::Vision);
    int id=0;
    for(auto& event:events) {
        const auto& w=event.window;
        progress(QString("正在比对动作、对象与发生时刻 %1/%2").arg(++id).arg(events.size()));
        J context=timestamps(w);
        context.update({{"local",event.local},{"witness",event.witness}});
        const auto review=audit.ask(judge,"check",id,context,verdict(),w.jpeg,{{"window",w.evidence}},330);
        event.accepted=groundEvent(w,event.local,event.witness,review);
        log("eventGate",{{"eventId",id},{"window",w.evidence},{"result",event.accepted}});
    }
    const int count=planSchema.at("properties").at("lines").at("maxItems");
    const auto options=alternatives(events,film,count);
    log("plotGate",{{"round",0},{"passed",false},{"issues",J::array({"初稿未逐句核实原帧和发生时间，需据实重编"})}});
    if(options.empty())throw std::runtime_error("画面没有可重复核实的动作或状态，已停止编造风险较高的配音");
    log("plotSchedule",{{"options",options}});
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
