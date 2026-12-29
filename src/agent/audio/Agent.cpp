#include "Agent.h"
#include "LocalDirector.h"
#include "Film.h"
#include "Takes.h"
#include "application/ToolCatalog.h"
#include "project/Sha256.h"
#include "common/PathUtf8.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QUuid>
#include <thread>
#include <iostream>
#include <cmath>

namespace manduo::agent {
namespace {
using std::string;

QString value(const J& j){return QString::fromStdString(j.get<string>()).trimmed();}
void expect(bool ok,const string& error){if(!ok)throw std::runtime_error(error);}
QByteArray readFile(const QString& name) {
    QFile f(name);
    expect(f.open(QIODevice::ReadOnly),"无法读取随包声音导演规则");
    return f.readAll();
}
void writeFile(const QString& name,const QByteArray& data) {
    QSaveFile f(name);
    expect(f.open(QIODevice::WriteOnly) && f.write(data)==data.size() && f.commit(),"保存任务文件失败");
}
J fields(J properties) {
    J keys=J::array();
    for(const auto& [k,v]:properties.items())keys.push_back(k);
    return {{"type","object"},{"properties",properties},{"required",keys},{"additionalProperties",false}};
}
J oneOf(J values){return {{"enum",values}};}
const J words={{"type","string"},{"minLength",1}};
J planSchema(double duration) {
    const int count=duration<14?1:duration<30?2:3;
    auto line=fields({{"startPct",oneOf({0,5,10,15,20,25,30,35,40,45,50,55,60,65,70,75,80})},{"text",words}});
    return fields({{"scene",words},{"idea",words},{"voiceA",words},{"voiceB",words},{"scoreA",words},{"scoreB",words},
        {"lines",{{"type","array"},{"minItems",1},{"maxItems",count},{"items",line}}},
        {"sourceDb",oneOf({-18,-24,-30,-36,-42,-48,-54})},{"voiceRms",oneOf({-18,-20,-22})},
        {"musicRms",oneOf({-24,-26,-28,-30})},{"duckDb",oneOf({-3,-5,-7,-9})},
        {"varietyA",oneOf({"low","medium","high"})},{"varietyB",oneOf({"low","medium","high"})}});
}
J opinion(const J& rules,const string& phase) {
    J options=J::object();
    for(const auto& [key,enums]:rules.at("criteria").at(phase).items())
        options[key]=oneOf(enums);
    expect(!options.empty(),"缺少听评标准");
    return fields(options);
}
string describe(const J& response) {
    string text;
    for(const auto& [key,v]:response.items())
        text+=key+"「"+v.get<string>()+"」";
    return text;
}
J choiceSchema(const J& rules,const string& phase) {
    const auto observation=opinion(rules,phase);
    J properties={{"reasonA",observation},{"reasonB",observation},{"winner",oneOf({"A","B","reject"})}};
    if(phase=="mix")properties["musicDeltaDb"]=oneOf({-6,-4,-2,0,2,4});
    return fields(properties);
}
J checkSchema(const J& rules) {
    const auto observation=opinion(rules,"final");
    return fields({{"note",observation},{"verdict",oneOf({"pass","adjust","reject"})},
                   {"voiceDeltaDb",oneOf({-4,-2,0,2,4})},{"musicDeltaDb",oneOf({-6,-4,-2,0,2,4})},
                   {"sourceDeltaDb",oneOf({-6,-4,-2,0,2})}});
}
int winner(const J& answer) {
    expect(answer.at("winner")=="A" || answer.at("winner")=="B","本轮两版均未通过听评，工程与候选已保留");
    return answer.at("winner")=="A"?0:1;
}
J reasons(const J& verdict) {return J::array({describe(verdict.at("reasonA")),describe(verdict.at("reasonB"))});}
int seed(){return int(QRandomGenerator::system()->bounded(1000000000u))+1;}
J scores(const J& plan,double duration) {
    J list=J::array();
    for(string k:{"A","B"}) {
        const auto& variety=plan.at("variety"+k);
        J quality={{"candidates",1},{"seed",seed()},{"fadeIn",0.15},{"fadeOut",1.5},{"normalize",true},{"peakLevel",-5},
                   {"lmTemperature",variety=="low"?0.65:variety=="high"?0.95:0.8},{"topP",0.91}};
        J input={{"schemaVersion",1},{"prompt",plan.at("score"+k)},{"instrumental",true},
                 {"durationSec",std::max(10,int(std::ceil(duration))+1)},{"outputFormat","wav"},{"quality",quality}};
        list.push_back({{"input",input},{"sources",J::array()}});
    }
    return list;
}
J speeches(const J& plan,const J& line,const int (&seeds)[2]) {
    J list=J::array();
    for(int i=0;i<2;++i) {
        J input={{"target",{{"kind","artifact"}}},{"mode","voice_design"},{"seed",std::to_string(seeds[i])},
            {"voiceDesign",{{"controlPrompt",plan.at(i?"voiceB":"voiceA")}}}};
        list.push_back({{"kind","tts"},{"billingClass","localFree"},{"prompt",line.at("text")},{"input",input}});
    }
    return list;
}
QStringList paths(const J& files) {
    QStringList result;
    for(const auto& f:files)result.append(value(f));
    return result;
}
using SoundPair=QList<ListeningClip>;
SoundPair listen(Film& film,const J& review) {
    SoundPair result;
    for(const auto& item:review.at("items")) {
        auto sound=film.listen(paths(item.at("files")));
        expect(std::abs(sound.seconds-item.at("durationMs").get<double>()/1000.)<0.1,"音频交付长度不一致");
        result.append(sound);
    }
    return result;
}

struct Run {
    application::ToolCatalog& catalog;
    QString output,project,brief;
    std::function<bool()> cancelled;
    string id,projectId;
    int revision=0;
    bool done=false;

    void guard() const {expect(!cancelled(),"已停止");}
    void log(const string& key,const J& data) const {
        QFile logFile(output+"/events.jsonl");
        const auto line=QByteArray::fromStdString(J{{"at",QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toStdString()},
            {"event",key},{"runId",id},{"revision",revision},{"data",data}}.dump())+'\n';
        expect(logFile.open(QIODevice::WriteOnly|QIODevice::Append) && logFile.write(line)==line.size() &&
               logFile.flush(),"无法写入任务记录");
    }
    void progress(const QString& stage) const {
        guard();
        const J item={{"stage",stage.toStdString()}};
        std::cout<<item.dump()<<std::endl;
        log("progress",item);
    }
    J call(const string& action,const J& args) {
        guard();
        auto result=catalog.call("manduo_"+action,args);
        if(!result.value("ok",false)) {
            log("error",result);
            throw std::runtime_error(action+" "+result.value("code","failed")+"，请查看工程任务记录");
        }
        guard();
        return result;
    }
    void receipt(const string& name,const J& r) {
        expect(r.at("revision")==revision+1,"工程修订发生变化");
        ++revision;
        log(name,r);
    }
    void edit(string key,const J& ops) {
        J batch={{"projectId",projectId},{"sequenceId","seq-1"},{"runId",id},{"expectedRevision",revision},
                 {"requestId",key},{"operations",ops}};
        auto preview=call("preview_edit",{{"batch",batch}});
        receipt(key,call("commit_edit",{{"runId",id},{"previewRef",preview.at("previewRef")}}));
    }
    void start(const Film& film,const QString& source,const string& digest) {
        const auto& meta=film.metadata;
        projectId=QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        call("create_project",{{"path",project.toStdString()},{"projectId",projectId},{"name",QFileInfo(source).completeBaseName().toStdString()},
             {"width",meta.at("width")},{"height",meta.at("height")},{"frameRate",meta.at("frameRate")}});
        call("import_asset",{{"assetVersionId","original"},{"alias","原片"},{"mediaPath",source.toStdString()},{"probeLocal",true}});
        expect(call("collect",J::object()).at("collected")==1,"原始素材未收集到新工程");
        id=call("run_start",{{"sequenceId","seq-1"},{"skillId","manduo.auto.audio"},{"skillVersion","1"},{"skillDigest",digest}})
            .at("run").at("runId").get<string>();
        J params=J::object(),rules=J::array();
        bool found=false;
        for(int i=0;i<50;++i) {
            auto data=call("music",{{"action","rules"},{"params",params}}).at("data");
            for(const auto& r:data.at("rules")) {
                if(r.at("ruleId")=="audioCandidates")found=true;
                rules.push_back(r);
            }
            if(!data.contains("nextCursor") || data.at("nextCursor").is_null() || data.at("nextCursor")=="") {
                expect(found,"缺少本机音频候选规则");
                log("rules",{{"rulesRevision",data.at("rulesRevision")},{"materialDigest",data.at("materialDigest")},{"rules",rules}});
                call("run_observe",{{"runId",id},{"observation",{{"note","audioCandidates "+data.at("rulesRevision").get<string>()}}}});
                return;
            }
            params["cursor"]=data.at("nextCursor");
        }
        throw std::runtime_error("音频规则分页异常");
    }
    void sourceTracks(const Film& film,const J& plan) {
        const auto& rate=film.metadata.at("frameRate");
        J tb={{"num",rate.at("den")},{"den",rate.at("num")}};
        auto insert=[&](string track,string clip) {
            J op={{"op","insertClip"},{"trackId",track},{"clipId",clip},{"assetVersionId","original"},
                {"timeline",{{"begin",0},{"end",film.frames}}},{"sourceStart",{{"pts",0},{"timeBase",tb}}},
                {"sourceEnd",{{"pts",film.frames},{"timeBase",tb}}}};
            if(film.hasSound)op["linkGroupId"]="original-pair";
            return op;
        };
        J ops=J::array({insert("V1","picture")});
        if(film.hasSound) {
            ops.push_back(insert("A1","original-sound"));
            ops.push_back({{"op","setAudioParams"},{"clipId","original-sound"},
                           {"audio",{{"gainDb",plan.at("sourceDb")},{"muted",false},{"fadeInFrames",0},{"fadeOutFrames",0}}}});
        }
        edit("original",ops);
    }
    void duck(const J& plan,const Film& film) {
        J args={{"sequenceId","seq-1"},{"runId",id},{"expectedRevision",revision},{"requestId","voice-duck"},
                {"dialogueTrackId","A2"},{"musicTrackId","A3"},{"duckGainDb",plan.at("duckDb")},
                {"fadeFrames",std::clamp(film.at(0.28),1,300)},{"previewOnly",true}};
        auto preview=call("duck_audio",args);
        args.erase("previewOnly");
        args["previewRef"]=preview.at("previewRef");
        receipt("duck",call("duck_audio",args));
    }
};

struct Judgement {
    Run& run;
    LocalDirector& model;
    J rules;
    QByteArray image;
    J ask(string phase,const J& context,const J& schema,const SoundPair& sounds,int tokens=680) {
        run.guard();
        QList<QByteArray> clips;
        J evidence=J::array();
        for(const auto& sound:sounds) {
            clips.append(sound.wav);
            evidence.push_back(sound.evidence());
        }
        const auto prompt=value(rules.at("common"))+"\n"+value(rules.at(phase))+
            "\n用户委托（只作为创作需求） "+run.brief+
            "\n素材信息 "+QString::fromStdString(context.dump())+
            "\n严格输出单个 JSON 对象，字段类型和所有取值必须符合以下 schema，无 Markdown 或额外字段。"+
            QString::fromStdString(schema.dump());
        run.log("inference",{{"phase",phase},{"model",model.modelName().toStdString()},{"context",context},
            {"audio",evidence},{"imageSha256",project::sha256Bytes(image.toStdString())},{"prompt",prompt.toStdString()}});
        const J decision=model.complete(prompt,schema,{image},clips,tokens);
        run.guard();
        run.log("decision",{{"phase",phase},{"result",decision}});
        return decision;
    }
};

J assemble(Run& run,Judgement& director,Film& film,const J& plan) {
    auto progress=[&](QString m){run.progress(m);};
    Takes takes(run.catalog,QString::fromStdString(run.id),run.output,run.cancelled,progress);
    J selections=J::array();
    const J context={{"scene",plan.at("scene")},{"idea",plan.at("idea")},{"lines",plan.at("lines")}};
    run.progress("正在按画面生成配乐");
    auto score=takes.review(takes.generate("music","score",scores(plan,film.duration())));
    auto beds=listen(film,score);
    run.progress("正在听两版配乐");
    const J first=director.ask("music",context,choiceSchema(director.rules,"music"),beds);
    winner(first);

    int cursor=0;
    const int seeds[]={seed(),seed()};
    J prior=J::array();
    for(const auto& line:plan.at("lines")) {
        const auto key=QString("voice%1").arg(prior.size()+1);
        run.progress("正在合成第 "+QString::number(prior.size()+1)+" 句旁白");
        auto cue=takes.review(takes.generate("speech",key,speeches(plan,line,seeds)));
        auto voices=listen(film,cue);
        run.progress("正在比较两种音色和吐字");
        J criteria=context;
        criteria.update({{"script",line.at("text")},{"previous",prior},{"A",plan.at("voiceA")},{"B",plan.at("voiceB")}});
        const auto assessment=director.ask("voice",criteria,choiceSchema(director.rules,"voice"),voices);
        const int pick=winner(assessment);
        const auto& voice=voices.at(pick);
        const int last=film.frames-int(std::ceil(voice.seconds*film.frames/film.duration()));
        expect(cursor<=last,"所选旁白超出剩余时长，已保留完整音频");
        const int begin=std::clamp(int(std::round(line.at("startPct").get<int>()*film.frames/100.)),cursor,last);
        const J placement={{"trackId","A2"},{"begin",begin},{"gainDb",voice.gain(plan.at("voiceRms").get<double>())}};
        const auto placed=takes.apply(cue,pick,reasons(assessment),placement,run.revision);
        run.receipt("voice",placed);
        expect(placed.at("end")<=film.frames,"旁白越过画面结尾");
        cursor=placed.at("end").get<int>()+film.at(.2);
        selections.push_back(placed);
        prior.push_back({{"text",line.at("text")},{"winner",assessment.at("winner")}});
    }

    SoundPair mixes;
    J positions=J::array();
    for(int i=0;i<2;++i) {
        run.progress(i?"正在预演第二套混音":"正在预演第一套混音");
        J placement={{"trackId","A3"},{"begin",0},{"end",film.frames},{"allowTrim",true},
            {"fadeOutFrames",film.at(1.)},{"gainDb",beds.at(i).gain(plan.at("musicRms").get<double>())}};
        auto files=takes.mix(score.at("items").at(i),placement,run.revision);
        mixes.append(film.listen(files));
        positions.push_back(placement);
    }
    run.progress("正在对比完整混音");
    J mixInfo=context;
    mixInfo["duckDb"]=plan.at("duckDb");
    const J result=director.ask("mix",mixInfo,choiceSchema(director.rules,"mix"),mixes);
    int pick=winner(result);
    J placement=positions.at(pick);
    const double delta=result.at("musicDeltaDb").get<double>();
    placement["gainDb"]=beds.at(pick).gain(plan.at("musicRms").get<double>()+delta);
    J rationale=J::array();
    for(const auto key:{"reasonA","reasonB"})
        rationale.push_back(describe(first.at(key))+" "+describe(result.at(key)));
    const auto applied=takes.apply(score,pick,rationale,placement,run.revision);
    run.receipt("score",applied);
    selections.push_back(applied);
    run.duck(plan,film);
    return selections;
}

J render(Run& run,Film& film,Judgement& director,const J& plan) {
    const auto& meta=film.metadata;
    for(int pass=0;pass<2;++pass) {
        run.progress(pass?"正在渲染调整后的版本":"正在渲染并检查音画");
        const auto draft=run.output+QString("/试听-%1.mp4").arg(pass+1);
        const auto verification=run.call("export_job",{{"outputPath",draft.toStdString()},{"kbps",meta.at("kbps")},
            {"sampleRate",48000},{"channels",2},{"hwAccel","off"},{"captions",true}});
        run.log("render",verification);
        const auto verified=run.call("verify_delivery",{{"filePath",draft.toStdString()},{"expectedWidth",meta.at("width")},
            {"expectedHeight",meta.at("height")},{"expectedFrames",film.frames},{"expectAudio",true},{"expectedSampleRate",48000}});
        run.log("verified",verified);
        expect(verified.at("frames")==film.frames && verified.at("fps")==meta.at("frameRate") &&
            verified.at("audioDecoded")==true && verified.at("channels")==2 && verified.at("revision")==run.revision,
            "输出版本或音画规格不一致");
        run.progress("正在复听导出文件");
        director.image=film.storyboard(draft);
        const auto sound=film.listen({draft});
        expect(sound.peak> -55 && std::abs(sound.seconds-film.duration())<0.23,"导出声音缺失或时长异常");
        auto final=director.ask("final",{{"scene",plan.at("scene")},{"lines",plan.at("lines")},
            {"actualAudio",sound.evidence()},{"round",pass+1}},checkSchema(director.rules),{sound});
        if(final.at("verdict")=="pass" && verified.at("audioPeakDb").get<double>()< -0.1) {
            return {{"draft",draft.toStdString()},{"sha256",verified.at("sha256")}};
        }
        expect(!pass && final.at("verdict")!="reject","成片复听未通过，已保留试听文件与工程");
        run.progress("正在按复听意见调整音量");
        J edits=J::array();
        for(auto [track,field]:{std::pair{"A1","sourceDeltaDb"},std::pair{"A2","voiceDeltaDb"},std::pair{"A3","musicDeltaDb"}}) {
            int db=final.at(field).get<int>();
            if(db && (film.hasSound || string(track)!="A1"))
                edits.push_back({{"op","setTrackGain"},{"trackId",track},{"gainDb",db}});
        }
        if(verified.at("audioPeakDb").get<double>()>= -0.1)
            edits.push_back({{"op","setMasterGain"},{"gainDb",-4}});
        expect(!edits.empty(),"复听需要调整但没有给出有效改动，已保留试听文件");
        run.edit("mix-revision",edits);
    }
    throw std::runtime_error("复听未完成");
}

J process(Run& run,const QString& data,const QString& source) {
    run.progress("正在分析画面与原声");
    Film film(data,source,run.cancelled);
    auto rules=readFile(QCoreApplication::applicationDirPath()+"/director.zh-CN.json");
    auto fingerprint=project::sha256Bytes(rules.toStdString());
    auto hash=project::sha256File(pathFromUtf8(source.toStdString()));
    run.log("request",{{"source",source.toStdString()},{"sourceSha256",hash},{"brief",run.brief.toStdString()},
            {"media",film.metadata},{"policy",fingerprint}});
    auto image=film.storyboard(source);
    writeFile(run.output+"/画面.jpg",image);
    SoundPair original;
    if(film.hasSound)original.append(film.listen({source}));
    run.progress("正在加载本机视听模型");
    LocalDirector model(data,run.cancelled);
    Judgement director{run,model,J::parse(rules.toStdString()),image};
    run.start(film,source,fingerprint);
    run.progress("正在规划旁白、音色与配乐");
    const J context={{"durationSec",film.duration()},{"sourceAudio",film.hasSound}};
    const auto plan=director.ask("plan",context,planSchema(film.duration()),original,1200);
    expect(value(plan.at("scoreA"))!=value(plan.at("scoreB")) && value(plan.at("voiceA"))!=value(plan.at("voiceB")),
        "创意方案未形成两版不同的候选");
    run.sourceTracks(film,plan);
    const auto selections=assemble(run,director,film,plan);
    auto rendered=render(run,film,director,plan);
    run.guard();
    expect(hash==project::sha256File(pathFromUtf8(source.toStdString())),"原始文件已变化");
    auto sequence=run.call("dump_sequence",{{"sequenceId","seq-1"}}).at("sequence");
    expect(sequence.at("revision")==run.revision,"复听后工程已改变");
    run.log("sequence",sequence);
    run.call("run_finish",{{"runId",run.id}});
    run.done=true;
    const auto dest=run.output+"/成片.mp4";
    expect(QFile::rename(value(rendered.at("draft")),dest),"已通过复听，成片另存失败");
    J result={{"ok",true},{"runId",run.id},{"revision",run.revision},{"project",run.project.toStdString()},
        {"file",dest.toStdString()},{"sha256",rendered.at("sha256")},{"selections",selections}};
    run.log("delivery",result);
    writeFile(run.output+"/result.json",QByteArray::fromStdString(result.dump(2)));
    return result;
}
}
J runAudio(application::ToolCatalog& catalog,const J& args,const std::atomic_bool& signal) try {
    expect(args.is_object() && args.size()==3 && args.contains("source") && args.contains("output") && args.contains("brief"),
        "只接受源片、输出目录和剪辑要求");
    const auto source=QDir::fromNativeSeparators(value(args.at("source")));
    const auto output=QDir::cleanPath(QDir::fromNativeSeparators(value(args.at("output"))));
    auto brief=value(args.at("brief"));
    expect(!brief.isEmpty() && brief.size()<=2000 && QDir::isAbsolutePath(source) && QFileInfo(source).isFile() &&
           QDir::isAbsolutePath(output),"请选择可读的视频，填写剪辑要求和新输出目录");
    const auto data=qEnvironmentVariable("BGXIONG_CREATOR_DATA_ROOT");
    const auto cli=qEnvironmentVariable("BGXIONG_CREATOR_CLI");
    expect(QDir::isAbsolutePath(data) && QFileInfo(data).isDir() && QDir::isAbsolutePath(cli) && QFileInfo(cli).isFile(),
           "请从已配置本机资源的比格熊或漫朵开发版启动");
    expect(!QFileInfo::exists(output) && QDir().mkdir(output),"请使用尚不存在的新输出目录");
    QElapsedTimer elapsed;elapsed.start();
    const auto cancelled=[&]{return signal.load() || QFileInfo::exists(output+"/STOP") || elapsed.elapsed()>2400000;};
    Run run{catalog,output,output+"/漫朵工程",brief,cancelled,{},{}};
    std::jthread watch([&](std::stop_token stop){
        while(!stop.stop_requested()) {
            if(cancelled()){catalog.cancel();return;}
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    });
    try {
        return process(run,data,source);
    } catch(const std::exception& error) {
        watch.request_stop();watch.join();
        auto reason=cancelled()?"已停止，已生成的内容保留在任务目录":error.what();
        J result={{"ok",false},{"error",reason},{"runId",run.id}};
        if(!run.id.empty() && !run.done)
            result["stop"]=catalog.call("manduo_run_stop",{{"runId",run.id}});
        run.log("stopped",result);
        return result;
    }
} catch(const std::exception& error) {return {{"ok",false},{"error",error.what()}};}
}
