#include "Plot.h"
#include "LocalDirector.h"
#include <QCryptographicHash>
#include <QImage>
#include <QBuffer>
#include <QPainter>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>

namespace manduo::agent {
namespace {
using std::string;
// Re-read the action as a single chronological sheet. Per-frame captions
// alone can mistake a still image of an action for an unmoving subject.
QByteArray contactSheet(const QList<QByteArray>& frames,int& columns) {
    const QImage first=QImage::fromData(frames.front(),"JPEG");
    if(first.isNull())throw std::runtime_error("无法解码时序对照图");
    columns=std::clamp(int(std::round(std::sqrt(double(frames.size())*first.height()/first.width()))),2,6);
    const int rows=(int(frames.size())+columns-1)/columns;
    const QSize tile=first.size().scaled(384,384,Qt::KeepAspectRatio);
    const int w=tile.width()+6,h=tile.height()+6;
    QImage sheet(w*columns,h*rows,QImage::Format_RGB32);
    sheet.fill(Qt::darkGray);
    QPainter painter(&sheet);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    for(int i=0;i<frames.size();++i) {
        const auto frame=QImage::fromData(frames[i],"JPEG");
        if(frame.size()!=first.size())throw std::runtime_error("时序画面尺寸不一致");
        painter.drawImage(QRect(QPoint(i%columns*w+3,i/columns*h+3),tile),frame);
    }
    painter.end();
    QBuffer bytes;
    if(!bytes.open(QIODevice::WriteOnly) || !sheet.save(&bytes,"JPEG",94))
        throw std::runtime_error("无法生成时序对照图");
    return bytes.data();
}

J objectSchema(const J& fields) {
    J required=J::array();
    for(const auto& item:fields.items())required.push_back(item.key());
    return {{"type","object"},{"properties",fields},{"required",required},{"additionalProperties",false}};
}
J choices(const J& list){return {{"enum",list}};}
J shortText(int limit){return {{"type","string"},{"minLength",1},{"maxLength",limit}};}

// Require one factual note per sampled image, not a general impression.
J observationSchema(const J& ids) {
    J notes=J::object();
    for(const auto& id:ids)notes[id.get<string>()]=shortText(32);
    return objectSchema({
        {"frames",objectSchema(notes)},
        {"keyFrames",{{"type","array"},{"minItems",2},{"maxItems",std::min<size_t>(4,ids.size())},
                      {"items",choices(ids)}}},
        {"motion",shortText(64)},{"outcome",shortText(64)},
        {"turn",choices({"有转折","连续变化","静态展示","无法辨清"})},
        {"uncertain",shortText(48)}
    });
}

string coverage(const J& observation) {
    return observation.at("turn").get<string>()+"已呼应";
}

J auditSchema(const J& ids,size_t lines,const J& observation) {
    const J match=choices({"贴合","遗漏","冲突","无依据"});
    const J line=objectSchema({{"frame",choices(ids)},{"reason",shortText(42)},
                              {"status",choices({"有据","无依据","冲突","空泛","时机不当"})}});
    return objectSchema({
        {"action",match},{"ending",match},
        {"lines",{{"type","array"},{"minItems",lines},{"maxItems",lines},{"items",line}}},
        {"music",choices({"节奏情绪贴合","节奏情绪冲突","遗漏关键变化","缺少节奏依据"})},{"note",shortText(96)},{"scene",match},
        {"turn",choices({coverage(observation),"遗漏","误读"})},
        {"verdict",choices({"pass","repair","uncertain"})}
    });
}

J storyIssues(const J& observation,const J& anchors,const J& check,const J& draft) {
    J issues=J::array();
    for(const char* key:{"scene","action","ending"})
        if(check.at(key)!="贴合")issues.push_back(string(key)+" "+check.at(key).get<string>());
    if(check.at("turn")!=coverage(observation))issues.push_back("未准确呼应盲审确认的画面变化");
    // Never accept an action mentioned only in a critic's explanation.
    bool linked=false;
    for(const auto& phrase:anchors) {
        const auto sentence=phrase.at("text").get<string>();
        if(draft.at("scene").get<string>().find(sentence)==string::npos)continue;
        for(const auto& line:draft.at("lines"))
            if(line.at("text").get<string>().find(sentence)!=string::npos)linked=true;
    }
    if(!linked)issues.push_back("旁白正文和场景摘要未共同体现独立审片确认的关键动作或状态");
    int previous=-1;
    for(size_t i=0;i<draft.at("lines").size();++i) {
        const auto& line=draft.at("lines").at(i);
        const auto& status=check.at("lines").at(i).at("status");
        if(status!="有据")issues.push_back("旁白"+std::to_string(i+1)+" "+status.get<string>());
        int start=line.at("startPct").get<int>();
        if(start<=previous)issues.push_back("旁白起点须按时间递增");
        previous=start;
    }
    return issues;
}
}

// Source only whole clauses from the blind reader. In particular, never ask
// a writer to split or regenerate a predicate, and never truncate a word.
J observedLines(const J& observation) {
    J lines=J::array();
    std::set<string> unique;
    static const QRegularExpression boundary(QStringLiteral("[，,。！？!?；;、\\n]+"));
    for(const auto field:{"motion","outcome"}) {
        const auto sentence=QString::fromStdString(observation.at(field).get<string>()).trimmed();
        auto clauses=sentence.split(boundary,Qt::SkipEmptyParts);
        if(sentence.size()<=18)clauses={sentence};
        for(const auto& part:clauses) {
            auto clause=part.trimmed();
            if(clause.size()<3 || clause.size()>18)continue;
            const auto text=clause.toStdString();
            if(unique.insert(text).second)lines.push_back({{"field",field},{"text",text}});
        }
    }
    if(lines.empty())throw std::runtime_error("盲审未形成完整可朗读的动作或结果短句");
    return lines;
}

J reviewPlot(const QString& data,Film& film,const QString& source,const J& initialPlan,
             const J& planSchema,const J& plotRules,std::function<bool()> cancel,
             std::function<void(QString)> progress,std::function<void(string,const J&)> log) {
    auto guard=[&]{if(cancel())throw std::runtime_error("已停止");};
    guard();
    progress("正在提取原片动作前后的画面");
    const auto samples=film.plotFrames(source);
    J frames=J::array(),ids=J::array(),times=J::object();
    std::set<int> all;
    for(const auto& sample:samples) {
        const auto id=QString("F%1").arg(int(frames.size())+1,2,10,QChar('0')).toStdString();
        const auto hash=QCryptographicHash::hash(sample.jpeg,QCryptographicHash::Sha256).toHex();
        const auto sec=std::round(1000.*sample.frame*film.duration()/film.frames)/1000.;
        all.insert(int(frames.size()));
        ids.push_back(id);
        times[id]=sec;
        frames.push_back({{"id",id},{"frame",sample.frame},{"sec",sec},{"sampling",sample.sampling.toStdString()},
                          {"jpegSha256",hash.toStdString()}});
    }
    progress("正在独立核对原片动作与结局");
    LocalDirector reader(data,cancel,LocalDirector::Role::Vision);
    const auto rule=[&](const char* name){
        const auto text=QString::fromStdString(plotRules.at(name).get<string>()).trimmed();
        if(text.isEmpty())throw std::runtime_error("缺少画面审稿规则");
        return text;
    };
    auto ask=[&](const char* phase,int round,const J& context,const J& schema,
                 const std::set<int>& selected,int tokens) {
        guard();
        QList<QByteArray> images;
        QStringList labels;
        J supplied=J::array();
        for(int index:selected) {
            images.append(samples.at(index).jpeg);
            labels.append(QString::fromStdString(ids.at(index).get<string>()));
            supplied.push_back(frames.at(index));
        }
        J sheet=nullptr;
        if(string(phase)=="check") {
            int columns=0;
            auto bytes=contactSheet(images,columns);
            sheet={{"columns",columns},{"sha256",QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex().toStdString()}};
            images={bytes};
            labels={QString("columns=%1 ").arg(columns)+labels.join(" ")};
        }
        const auto prompt=rule("common")+"\n"+rule(phase)+"\n"+QString::fromStdString(context.dump())+
                          "\nJSON Schema\n"+QString::fromStdString(schema.dump());
        log("plotInput",{{"phase",phase},{"round",round},{"model",reader.modelName().toStdString()},
                         {"frames",supplied},{"sheet",sheet},{"prompt",prompt.toStdString()},{"maxTokens",tokens}});
        const auto decision=reader.complete(prompt,schema,images,{},tokens,labels);
        log("plotDecision",{{"phase",phase},{"round",round},{"result",decision}});
        guard();
        return decision;
    };

    // No path, title, sound, user brief or initial interpretation in this call.
    const auto evidence=ask("observe",0,{{"timeSec",times}},observationSchema(ids),all,1100);
    std::set<string> keys;
    for(const auto& id:evidence.at("keyFrames"))keys.insert(id.get<string>());
    if(keys.size()<2 || evidence.at("turn")=="无法辨清") {
        log("plotGate",{{"round",0},{"passed",false},{"issues",J::array({"画面证据不足"})}});
        throw std::runtime_error("无法确认原片动作或结果，已保留画面审稿记录");
    }
    auto summary=evidence;
    summary.erase("frames");

    const auto scene=summary.at("motion").get<string>()+" "+summary.at("outcome").get<string>();
    const auto anchors=observedLines(summary);
    J options=J::array();
    for(const auto& line:anchors)options.push_back(line.at("text"));
    log("plotFocus",{{"scene",scene},{"anchors",anchors}});

    // Only creative fields can be replaced. Keep the sound director's voice,
    // source level and all other settings from the audible planning pass.
    J draft=J::object(),editable=J::object();
    for(const char* key:{"scene","idea","lines","scoreA","scoreB"}) {
        draft[key]=initialPlan.at(key);
        editable[key]=planSchema.at("properties").at(key);
    }
    const auto count=draft.at("lines").size();
    const auto ordinary=editable.at("lines").at("items");
    auto keyLine=ordinary;
    keyLine["properties"]["text"]=choices(options);
    J repairFields={{"idea",editable.at("idea")},{"keyLine",keyLine},
                    {"scoreA",editable.at("scoreA")},{"scoreB",editable.at("scoreB")}};
    if(count>1)repairFields["otherLines"]={{"type","array"},{"items",ordinary},{"minItems",count-1},{"maxItems",count-1}};
    const auto repairSchema=objectSchema(repairFields);
    int round=0;
    for(;;) {
        progress(round?"正在复审返修后的旁白与配乐":"正在逐句核对旁白与画面");
        J context={{"durationSec",film.duration()},{"timeSec",times},{"observation",summary},{"draft",draft}};
        const auto check=ask("check",round,context,auditSchema(ids,draft.at("lines").size(),evidence),all,620);
        auto issues=storyIssues(evidence,anchors,check,draft);
        const bool storyOk=issues.empty();
        const bool musicOk=check.at("music")=="节奏情绪贴合" && draft.at("scoreA")!=draft.at("scoreB");
        if(!musicOk)issues.push_back("配乐需要两版不同且贴合的方案 "+check.at("music").get<string>());
        if(check.at("verdict")!="pass")issues.push_back(check.at("note"));
        log("plotGate",{{"round",round},{"passed",issues.empty()},{"issues",issues}});
        if(issues.empty()) {
            auto accepted=initialPlan;
            accepted.update(draft);
            return accepted;
        }
        if(round>=2)throw std::runtime_error("两轮返修后仍无法确认旁白与画面相符，已保留审稿记录");
        progress("正在按画面证据返修旁白与配乐");
        context["check"]=check;
        for(const auto& key:keys)context["keyFrameNotes"][key]=evidence.at("frames").at(key);
        context["issues"]=issues;
        if(plotRules.contains("brief"))context["brief"]=plotRules.at("brief");
        // A music-only correction must not rewrite a grounded story. Omit
        // the rejected prompts so the author can compose two fresh proposals.
        J rewrite=draft;
        if(!musicOk && storyOk) {
            context.at("draft").erase("scoreA");
            context.at("draft").erase("scoreB");
            auto scoreSchema=objectSchema({{"scoreA",editable.at("scoreA")},{"scoreB",editable.at("scoreB")}});
            rewrite.update(ask("rescore",++round,context,scoreSchema,{},680));
        } else {
            context.erase("draft");
            context.erase("check");
            context["issues"]=issues;
            if(check.at("verdict")!="pass" && context["issues"].back()==check.at("note"))
                context["issues"].erase(context["issues"].end()-1);
            context["scene"]=scene;
            context["otherLineCount"]=count-1;
            const auto made=ask("rewrite",++round,context,repairSchema,{},1000);
            auto lines=made.value("otherLines",J::array());
            lines.push_back(made.at("keyLine"));
            std::stable_sort(lines.begin(),lines.end(),[](const J& a,const J& b){return a.at("startPct")<b.at("startPct");});
            rewrite={{"scene",scene},{"idea",made.at("idea")},{"lines",lines},
                     {"scoreA",made.at("scoreA")},{"scoreB",made.at("scoreB")}};
        }
        if(rewrite==draft)throw std::runtime_error("画面返修没有更新方案，已保留审稿记录");
        draft=rewrite;
    }
}
}
