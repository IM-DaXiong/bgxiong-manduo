#include "agent/audio/Takes.h"
#include "project/Sha256.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QScopedValueRollback>
#include <QThread>
#include <set>
#include <stdexcept>
#include <utility>

namespace manduo::agent {
namespace {
void require(bool ok,const std::string& why) {
    if(!ok)throw std::runtime_error(why);
}
void writeFile(const QString& file,const QByteArray& bytes,QIODevice::OpenMode mode) {
    QFile out(file);
    require(out.open(QIODevice::WriteOnly|mode) && out.write(bytes)==bytes.size() && out.flush(),
            "音频凭证写入失败");
}
J placementArgs(const J& item,const J& placement,int revision) {
    J args=item.at("scope");
    args.update(item.at("ref"));
    for(const char* key:{"begin","end","sourceIn","trackId","gainDb","fadeInFrames","fadeOutFrames","allowTrim"})
        if(placement.contains(key))args[key]=placement.at(key);
    args["expectedRevision"]=revision;
    return args;
}
}

Takes::Takes(application::ToolCatalog& catalog,QString runId,QString output,
             std::function<bool()> cancelled,std::function<void(QString)> progress)
    :catalog_(catalog),run_(runId.toStdString()),output_(QDir(output).absoluteFilePath("takes")),
     cancelled_(std::move(cancelled)),progress_(std::move(progress)) {
    check();
    require(!run_.empty() && !output.isEmpty() && QDir().mkpath(output_),"无法建立音频凭证目录");
}

void Takes::check() const {
    if(cancelled_ && cancelled_())throw std::runtime_error("cancelled");
}

void Takes::save(const QString& file,const J& data) const {
    auto record=data;
    // Temporary Creator reference handles stay in memory and never travel with a project.
    if(record.contains("arguments") && record.at("arguments").contains("params")) {
        auto& params=record["arguments"]["params"];
        if(params.contains("input") && params.at("input").contains("reference"))
            params["input"]["reference"].erase("ref");
    }
    writeFile(QDir(output_).filePath(file),QByteArray::fromStdString(record.dump())+'\n',QIODevice::Append);
}

J Takes::call(const std::string& kind,const J& args) {
    check();
    require(kind=="speech" || kind=="music","无效的音频任务");
    const auto id=++serial_;
    // Log intent before dispatch. Never replay a write after a lost response.
    save("calls.jsonl",{{"id",id},{"kind",kind},{"arguments",args}});
    check();
    auto reply=catalog_.single(kind=="music"?"manduo_music":"manduo_speech",args);
    if(reply.contains("resource")) {
        auto receipt=reply;
        receipt.at("resource").erase("blob");
        save("calls.jsonl",{{"id",id},{"reply",receipt}});
    } else save("calls.jsonl",{{"id",id},{"reply",reply}});
    check();
    require(reply.value("ok",false),kind+" "+args.at("action").get<std::string>()+
            " "+reply.value("code","failed"));
    return reply;
}

QString Takes::wave(const J& reply,const J& data,const QString& prefix) {
    check();
    const auto bytes=QByteArray::fromBase64(
        QByteArray::fromStdString(reply.at("resource").at("blob").get<std::string>()),
        QByteArray::AbortOnBase64DecodingErrors);
    require(bytes.size()>44 && bytes.startsWith("RIFF") && bytes.mid(8,4)=="WAVE" &&
            project::sha256Bytes(bytes.toStdString())==data.at("previewSha256").get<std::string>(),"音频试听文件校验失败");
    const auto path=QDir(output_).filePath(prefix+"-"+QString::number(serial_)+".wav");
    writeFile(path,bytes,QIODevice::NewOnly);
    save("calls.jsonl",{{"id",serial_},{"file",path.toStdString()},{"sha256",data.at("previewSha256")}});
    return path;
}

J Takes::generate(QString kind,QString cue,J requests,int round) {
    require(round==0 || (kind=="speech" && round==1),"超出语音返修次数");
    check();
    const auto tool=kind.toStdString();
    const auto key=cue.toStdString();
    const bool music=tool=="music";
    require(!key.empty() && requests.is_array() && requests.size()==2,"每个音频段落需要两个候选请求");
    J batch={{"kind",tool},{"cueId",key},{"tasks",J::array()}};
    auto& tasks=batch.at("tasks");
    for(const auto& params:requests) {
        check();
        const auto index=std::to_string(round*2+tasks.size());
        const auto& input=params.at("input");
        const auto quality=input.value("quality",J::object());
        require(!params.contains("selection") && !input.contains("selectionRef") &&
                !input.contains("speechModelId") && !quality.contains("plannerModel") &&
                !params.contains("grantId") && params.value("billingClass","localFree")=="localFree",
                "自动剪辑仅使用自动选择的本机模型");
        if(music)require(quality.value("candidates",J(1))==1,"每次配乐请求仅生成一个候选");
        J scope={{"runId",run_},{"sequenceId","seq-1"},{"cueId",key},{"attemptId","source-"+index}};
        J args=scope;
        args.update({{"requestKey","audio-"+run_+"-"+key+"-"+index},{"action","preflight"},{"params",params}});
        const auto pre=call(tool,args).at("data");
        require(pre.at("ready")==true && pre.at("blockers").empty(),"本机音频资源预检未通过");
        if(music) {
            require(pre.at("billingClass")=="localFree" && pre.at("authorized")==true &&
                    pre.at("resourcesVerified")==true && pre.at("requestChecked")==true &&
                    pre.at("plannerModel").is_string() && pre.at("plannerModel")!="","本机作曲预检未通过");
        } else {
            J quote=scope;
            quote["action"]="quote";
            for(const char* k:{"kind","prompt","input","durationSeconds","count"})
                if(params.contains(k))quote["params"][k]=params.at(k);
            const auto cost=call(tool,quote).at("data");
            require(cost.at("billingClass")=="localFree" && cost.at("estimatedTotal")==0 &&
                    cost.at("priceKnown")==true && cost.at("projection").at("selectionRef")==pre.at("projection").at("selectionRef") &&
                    cost.at("projection").at("inputDigest")==pre.at("projection").at("inputDigest"),"语音报价与预检不一致");
        }
        args["action"]="generate";
        const auto receipt=call(tool,args).at("data");
        const auto id=receipt.at("taskId").get<std::string>();
        require(!id.empty() && (tasks.empty() || tasks.front().at("taskId")!=id),"音频任务编号缺失或重复");
        require(music ? receipt.at("selection")==pre.at("selection") && receipt.at("plannerModel")==pre.at("plannerModel")
                      : receipt.at("selectionRef")==pre.at("projection").at("selectionRef"),"音频模型选择发生变化");
        tasks.push_back({{"scope",scope},{"taskId",id}});
    }

    // Both requests are in flight. Poll by their recorded IDs and never resubmit.
    QElapsedTimer timeout;
    timeout.start();
    if(progress_)progress_(music?QStringLiteral("正在生成两版配乐"):QStringLiteral("正在生成两版旁白"));
    for(;;) {
        bool ready=true;
        for(auto& task:tasks) {
            if(task.contains("result"))continue;
            auto args=task.at("scope");
            args.update({{"action","status"},{"params",{{"taskId",task.at("taskId")}}}});
            const auto data=call(tool,args).at("data");
            require(data.at("taskId")==task.at("taskId"),"音频任务编号发生变化");
            const auto status=data.at("status").get<std::string>();
            if(status=="succeeded") {
                task["result"]=music?data.at("musicResult").at("outputs"):J::array({data.at("audioResult")});
                require(task.at("result").is_array() && task.at("result").size()==1,"缺少单份音频成果");
            } else {
                require(status!="failed" && status!="canceled" && status!="cancelled" && status!="expired" &&
                        status!="rejected" && status!="error",tool+" "+status+" "+task.at("taskId").get<std::string>());
                ready=false;
            }
        }
        if(ready)return batch;
        require(timeout.elapsed()<15*60*1000,"音频生成等待超时，已保留任务编号");
        for(int i=0;i<20;++i){check();QThread::msleep(100);}
    }
}

J Takes::review(J batch,J prior) {
    const auto kind=batch.at("kind").get<std::string>();
    const auto& cue=batch.at("cueId");
    J reviewed={{"kind",kind},{"cueId",cue},{"items",J::array()}};
    if(!prior.is_null()) {
        require(kind=="speech" && prior.at("cueId")==cue && prior.at("kind")==kind &&
                prior.at("items").size()==2,"返修必须沿用原句及试听证据");
        reviewed["items"]=prior.at("items");
    }
    auto& items=reviewed.at("items");
    for(const auto& task:batch.at("tasks")) {
        const auto& source=task.at("result").at(0);
        J ref={{"taskId",task.at("taskId")},{"sha256",source.at("sha256")}};
        if(kind=="music")ref["outputId"]=source.at("outputId");
        auto args=task.at("scope");
        args.update(ref);
        args["action"]="inspect";
        const auto inspected=call(kind,args).at("data");
        require(inspected.at("sha256")==ref.at("sha256") && !inspected.contains("evidenceRef"),"音频分析与原件不一致");
        J item={{"kind",kind},{"scope",task.at("scope")},{"ref",ref},{"analysis",inspected.at("analysis")},
                {"ranges",J::array()},{"files",J::array()}};
        args["action"]="review";
        args["params"]={{"reviewerRef","audioClient"}};
        std::set<std::string> seen;
        int64_t offset=0;
        for(;;) {
            const auto reply=call(kind,args);
            const auto& data=reply.at("data");
            if(!offset)item["durationMs"]=data.at("durationMs");
            require(data.at("source")==ref && data.at("durationMs")==item.at("durationMs") &&
                    data.at("startMs")==offset && data.at("endMs")>offset,"试听范围不连续");
            const auto file=wave(reply,data,"review");
            item.at("files").push_back(file.toStdString());
            item.at("ranges").push_back({{"startMs",offset},{"endMs",data.at("endMs")},{"evidenceRef",data.at("evidenceRef")}});
            offset=data.at("endMs").get<int64_t>();
            const auto next=data.value("nextCursor",J());
            if(next.is_null() || next=="")break;
            require(next.is_string() && seen.insert(next.get<std::string>()).second,"重复的音频试听游标");
            args["params"]["cursor"]=next;
        }
        require(offset==item.at("durationMs"),"音频试听覆盖不完整");
        items.push_back(std::move(item));
    }
    const auto candidates=call(kind,{{"action","candidates"},{"runId",run_},{"sequenceId","seq-1"},{"cueId",cue}});
    require(items.size()==(prior.is_null()?2u:4u) && candidates.at("items").size()==items.size(),"音频候选已变化");
    for(size_t i=0;i<items.size();++i)
        require(candidates.at("items").at(i).at("source")==items.at(i).at("ref"),"候选原件已变化");
    reviewed["choiceRevision"]=candidates.at("choiceRevision");
    save("reviews.jsonl",reviewed);
    return reviewed;
}

QStringList Takes::mix(J item,J placement,int revision) {
    const auto kind=item.at("kind").get<std::string>();
    auto args=placementArgs(item,placement,revision);
    args["action"]="mix";
    QStringList files;
    auto left=args.at("begin").get<int64_t>();
    for(;;) {
        const auto reply=call(kind,args);
        const auto right=reply.at("mixEnd").get<int64_t>();
        require(reply.at("timelineChanged")==false && reply.at("revision")==revision &&
                reply.at("sourceSha256")==item.at("ref").at("sha256") &&
                reply.at("mixBegin")==left && right>left,"混音预演与当前工程不一致");
        files.push_back(wave(reply,reply,"mix"));
        if(reply.at("nextMixBegin").is_null()) {
            require(!args.contains("end") || right==args.at("end"),"混音预演未覆盖完整片段");
            return files;
        }
        require(reply.at("nextMixBegin")==right,"混音预演范围不连续");
        args["mixBegin"]=left=right;
    }
}

J Takes::apply(J reviewed,int chosen,J reasons,J placement,int revision) {
    check();
    const auto kind=reviewed.at("kind").get<std::string>();
    const auto& items=reviewed.at("items");
    require(chosen>=0 && static_cast<size_t>(chosen)<items.size() && reasons.is_array() &&
            reasons.size()==items.size(),"缺少音频选择或候选听评");
    const auto& winner=items.at(chosen);
    J args=winner.at("scope");
    args.update(winner.at("ref"));
    args.update({{"action","select"},{"choiceRevision",reviewed.at("choiceRevision")},{"reviews",J::array()}});
    for(size_t i=0;i<items.size();++i) {
        auto review=items.at(i).at("ref");
        review.update({{"heardRangesMs",items.at(i).at("ranges")},{"reason",reasons.at(i)}});
        args.at("reviews").push_back(std::move(review));
    }
    J decision;
    {
        QScopedValueRollback<const J*> mark(selecting_,&args);
        decision=call(kind,args);
    }
    require(decision.at("selected")==winner.at("ref") && decision.at("reviewer")=="internalAgent",
            "音频选择来源或原件不匹配");
    args=placementArgs(winner,placement,revision);
    args.update({{"action","preview"},{"choiceRevision",decision.at("choiceRevision")},{"createTrack",true},
                 {"requestId","use-"+reviewed.at("cueId").get<std::string>()}});
    const auto preview=call(kind,args);
    args["action"]="commit";
    args["previewRef"]=preview.at("previewRef");
    const auto receipt=call(kind,args);
    require(receipt.at("sha256")==winner.at("ref").at("sha256") && receipt.at("revision")==revision+1 &&
            receipt.at("begin")==args.at("begin") && receipt.at("end")>receipt.at("begin") &&
            (!args.contains("end") || receipt.at("end")==args.at("end")),"音频入轨回执不匹配");
    return receipt;
}
}
