#include "Agent.h"
#include "LocalDirector.h"
#include "Film.h"
#include "Voice.h"
#include "Plot.h"
#include "Grounding.h"
#include "DeliveryAudit.h"
#include <array>
#include "Balance.h"
#include "application/CreatorAudio.h"
#include <optional>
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
J speeches(const J& plan,const J& line,const J& reference,const J& prior) {
    J list=J::array();
    for(int i=0;i<2;++i) {
        J input={{"target",{{"kind","artifact"}}},{"seed",std::to_string(seed())}};
        if(reference.is_object()) {
            input["mode"]="reference_clone";
            input["reference"]=reference;
        } else {
            const bool designB=prior.empty()?i==1:prior.front().at("winner")=="B";
            input["mode"]="voice_design";
            input["voiceDesign"]={{"controlPrompt",plan.at(designB?"voiceB":"voiceA")}};
        }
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
        auto result=catalog.single(action,args);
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
        auto preview=call("manduo_preview_edit",{{"batch",batch}});
        receipt(key,call("manduo_commit_edit",{{"runId",id},{"previewRef",preview.at("previewRef")}}));
    }
    void start(const Film& film,const QString& source,const string& digest) {
        const auto& meta=film.metadata;
        projectId=QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        call("manduo_create_project",{{"path",project.toStdString()},{"projectId",projectId},{"name",QFileInfo(source).completeBaseName().toStdString()},
             {"width",meta.at("width")},{"height",meta.at("height")},{"frameRate",meta.at("frameRate")}});
        call("manduo_import_asset",{{"assetVersionId","original"},{"alias","原片"},{"mediaPath",source.toStdString()},{"probeLocal",true}});
        expect(call("manduo_collect",J::object()).at("collected")==1,"原始素材未收集到新工程");
        id=call("manduo_run_start",{{"sequenceId","seq-1"},{"skillId","manduo.auto.audio"},{"skillVersion","1"},{"skillDigest",digest}})
            .at("run").at("runId").get<string>();
        J params=J::object(),rules=J::array();
        bool found=false;
        string ruleRevision;
        for(int i=0;i<50;++i) {
            auto data=call("manduo_music",{{"action","rules"},{"params",params}}).at("data");
            const auto current=data.value("rulesRev",string{});
            expect(!current.empty() && (i==0 || current==ruleRevision),"音频候选规则修订缺失或已变更");
            ruleRevision=current;
            for(const auto& r:data.at("rules")) {
                if(r.at("ruleId")=="audioCandidates")found=true;
                rules.push_back(r);
            }
            if(!data.contains("nextCursor") || data.at("nextCursor").is_null() || data.at("nextCursor")=="") {
                const auto ruleDigest=data.value("materialDigest",string{});
                expect(found && !ruleDigest.empty() && !data.value("hasMore",false),"本机音频候选规则不完整");
                log("rules",{{"rulesRevision",ruleRevision},{"materialDigest",ruleDigest},{"rules",rules}});
                call("manduo_run_observe",{{"runId",id},{"observation",{{"note","audioCandidates "+ruleRevision+" "+ruleDigest}}}});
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
        auto preview=call("manduo_duck_audio",args);
        args.erase("previewOnly");
        args["previewRef"]=preview.at("previewRef");
        receipt("duck",call("manduo_duck_audio",args));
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
            QString::fromStdString(LocalDirector::promptSchema(schema).dump());
        run.log("inference",{{"phase",phase},{"model",model.modelName().toStdString()},{"context",context},
            {"audio",evidence},{"imageSha256",project::sha256Bytes(image.toStdString())},{"prompt",prompt.toStdString()}});
        const J decision=model.complete(prompt,schema,{image},clips,tokens,{},[&](J metric){
            metric["phase"]=phase;
            run.log("modelCall",metric);
        });
        run.guard();
        run.log("decision",{{"phase",phase},{"result",decision}});
        return decision;
    }
};

// Only the accepted, newly synthesized first line can become a reference.
// The handle belongs to the current Creator identity and is never persisted here.
J prepareAnchor(Run& run,const J& ref,const J& line,const ListeningClip& recording) {
    J params={{"localOnly",true},{"mode","reference_clone"}};
    bool supported=false;
    for(int page=0;page<50;++page) {
        const auto result=run.call("manduo_speech",{{"action","models"},{"params",params}}).at("data");
        for(const auto& row:result.at("items")) {
            const auto& caps=row.at("capabilities");
            const auto state=row.value("readiness","");
            if((state=="installed" || state=="environmentPresent") && row.at("billingClass")=="localFree" &&
                caps.value("supportsReferenceClone",false) && caps.value("supportsSeed",false))supported=true;
        }
        if(supported || result.value("nextCursor",J()).is_null() || result.at("nextCursor")=="")break;
        params["cursor"]=result.at("nextCursor");
    }
    if(!supported || recording.seconds<1 || recording.seconds>60) {
        run.log("anchor",{{"source",ref},{"mode","voice_design"},{"supportsClone",supported}});
        return nullptr;
    }
    run.guard();
    const auto response=application::audio::call("speech.reference.prepare",
        {{"taskId",ref.at("taskId")},{"promptText",line.at("text")},{"allowDiarizationDownload",false}});
    run.guard();
    if(!response.value("ok",false)) {
        run.log("anchorError",{{"code",response.value("code","")},{"detail",response.value("error",J::object()).value("code","")}});
        throw std::runtime_error("未能准备首句的本机合成音色");
    }
    const auto& prepared=response.at("data");
    expect(prepared.at("sourceSha256")==ref.at("sha256") && prepared.at("hasTranscript")==true &&
           !value(prepared.at("referenceRef")).isEmpty() && value(prepared.at("sha256")).size()==64,
           "首句合成音色校验失败");
    run.log("anchor",{{"source",ref},{"mode","reference_clone"},{"preparedSha256",prepared.at("sha256")},
        {"durationMs",prepared.at("durationMs")},{"warnings",prepared.at("qualityWarnings")}});
    return {{"ref",prepared.at("referenceRef")},{"promptText",line.at("text")}};
}

void narrate(Run& run,Judgement& director,Takes& takes,Film& film,const J& plan,const J& context,
             const QString& data,J& selections,QList<Stem>& speech) {
    int cursor=0;
    J prior=J::array(),reference;
    for(const auto& line:plan.at("lines")) {
        const auto number=prior.size()+1;
        const auto key=QString("voice%1").arg(number);
        J cue,notes=J::array();
        for(int attempt=0;attempt<2;++attempt) {
            run.progress(attempt?"正在重新合成并核对音色":"正在合成第 "+QString::number(number)+" 句旁白");
            auto batch=takes.generate("speech",key,speeches(plan,line,reference,prior),attempt);
            cue=takes.review(batch,cue);
            J fresh=cue;
            if(attempt)fresh["items"].erase(fresh["items"].begin(),fresh["items"].begin()+2);
            auto voices=listen(film,fresh);
            run.progress(prior.empty()?"正在比较两种音色和吐字":"正在比对首句声纹并复听");
            J criteria=context;
            criteria.update({{"script",line.at("text")},{"previous",prior},{"attempt",attempt+1}});
            J match={{"eligible",J::array({true,true})}};
            auto sounds=voices;
            const string phase=prior.empty()?"voice":"follow";
            if(prior.empty()) {
                criteria.update({{"A",plan.at("voiceA")},{"B",plan.at("voiceB")}});
            } else {
                const auto& anchor=speech.front().clip;
                match=compareVoices(data,anchor,voices,director.rules.at("voiceMatch"),run.cancelled);
                run.log("speaker",{{"cue",key.toStdString()},{"attempt",attempt+1},{"anchor",anchor.evidence()},
                    {"candidates",J::array({voices[0].evidence(),voices[1].evidence()})},{"match",match}});
                criteria["match"]=match;
                sounds.prepend(anchor);
            }
            J allowed=J::array(),starts=J::array();
            std::array<std::optional<int>,2> aligned;
            // Do not commit a long first take that already covers the next
            // required action. Reserve the existing inter-cue pause as well.
            const int deadline=number<plan.at("lines").size()?
                plan.at("lines").at(number).at("frame").get<int>()-film.at(.2):film.frames;
            for(int i=0;i<2;++i) {
                aligned[i]=timedStart(line,voices[i],cursor,deadline,film.frames/film.duration());
                starts.push_back(aligned[i]?J(*aligned[i]):J(nullptr));
                if(aligned[i] && match.at("eligible").at(i)==true)allowed.push_back(i?"B":"A");
            }
            auto schema=choiceSchema(director.rules,phase);
            const auto excluded=restrictNarration(voices,allowed,schema);
            if(!excluded.empty())criteria["nonSpeech"]=excluded;
            run.log("timing",{{"cue",key.toStdString()},{"attempt",attempt+1},{"line",line},
                {"cursor",cursor},{"starts",starts},{"allowed",allowed}});
            allowed.push_back("reject");
            criteria["allowed"]=allowed;
            schema["properties"]["winner"]=oneOf(allowed);
            const auto verdict=director.ask(phase,criteria,schema,sounds);
            for(const auto& reason:reasons(verdict))notes.push_back(reason);
            const auto& opinion=verdict.at(verdict.at("winner")=="A"?"reasonA":"reasonB");
            if(verdict.at("winner")=="reject" || opinion.at("发音")=="明显漏字或错读" ||
               opinion.at("发音")=="无法辨清" || (!prior.empty() && opinion.at("同一说话人")!="一致")) {
                run.log("voiceRejected",{{"cue",key.toStdString()},{"attempt",attempt+1},
                    {"allowed",allowed},{"verdict",verdict}});
                expect(!attempt,"返修后的旁白仍不满足声线、吐字或时长要求");
                continue;
            }
            const int pick=winner(verdict);
            const auto& voice=voices.at(pick);
            const auto& ref=fresh.at("items").at(pick).at("ref");
            expect(!excluded.contains(pick?"B":"A") && aligned.at(pick).has_value() && match.at("eligible").at(pick)==true,"未通过人声或时序复核");
            const int begin=*aligned.at(pick);
            const double gain=voice.gain(plan.at("voiceRms").get<double>());
            const J placement={{"trackId","A2"},{"begin",begin},{"gainDb",gain}};
            const auto placed=takes.apply(cue,attempt*2+pick,notes,placement,run.revision);
            run.receipt("voice",placed);
            expect(placed.at("begin")==begin && coversEvent(line,begin,placed.at("end"),film.frames) &&
                   placed.at("sha256")==ref.at("sha256"),"旁白入轨时间或音频不符");
            run.log("alignment",{{"cue",key.toStdString()},{"line",line},{"receipt",placed}});
            cursor=placed.at("end").get<int>()+film.at(.2);
            selections.push_back(placed);
            speech.append(Stem{voice,begin*film.duration()/film.frames,gain});
            if(prior.empty() && plan.at("lines").size()>1)reference=prepareAnchor(run,ref,line,voice);
            prior.push_back({{"text",line.at("text")},{"winner",verdict.at("winner")}});
            break;
        }
    }
}

struct Mix {
    QList<Stem> speech;
    std::optional<Stem> original;
    Stem bed{};
    J rules;

    J measure(const Stem& music) const {
        return balance(speech,original?&*original:nullptr,music,rules);
    }

    // Both previews must use the same original. Never make an already quiet
    // source louder just because one of the beds has spare headroom.
    void preview(Run& run,QList<Stem>& beds) {
        double delta=0;
        for(int i=0;i<beds.size();++i) {
            auto report=measure(beds[i]);
            run.log("balance",{{"phase","beforePreview"},{"index",i},{"report",report}});
            delta=std::min(delta,report.at("sourceDeltaDb").get<double>());
            beds[i].gainDb+=report.at("musicDeltaDb").get<double>();
        }
        if(original && delta<0) {
            run.progress("正在降低原声以避让旁白和配乐");
            run.edit("protect-original",J::array({{{"op","setTrackGain"},{"trackId","A1"},{"gainDb",delta}}}));
            original->gainDb+=delta;
        }
        for(int i=0;i<beds.size();++i) {
            auto report=measure(beds[i]);
            run.log("balance",{{"phase","preview"},{"index",i},{"report",report}});
            expect(report.at("ok")==true,"预演前仍有声音遮蔽");
        }
    }

    // Rebuild the effective gains from the committed sequence. Measure the
    // un-ducked bed as an upper bound so even short gaps cannot mask a line.
    J check(Run& run,const Film& film,const J& selections,const J& lines) {
        for(int pass=0;pass<2;++pass) {
            const auto seq=run.call("manduo_dump_sequence",{{"sequenceId","seq-1"}}).at("sequence");
            expect(seq.at("revision")==run.revision,"混音复查前工程已变化");
            J gains=J::object();
            auto read=[&](const string& id,Stem& stem,const J& receipt) {
                for(const auto& track:seq.at("audioTracks"))if(track.at("trackId")==id) {
                    gains[id]=track.at("gainDb");
                    for(const auto& clip:track.at("clips"))if(clip.at("clipId")==receipt.at("clipId")) {
                        const auto& audio=clip.at("audio");
                        expect(track.at("muted")==false && track.at("solo")==false && clip.at("enabled")==true &&
                            audio.at("muted")==false && clip.at("assetVersionId")==receipt.at("assetVersionId") &&
                            clip.at("timeline").at("begin")==receipt.at("begin") && clip.at("timeline").at("end")==receipt.at("end") &&
                            clip.at("sourceStart").at("pts")==0,"待复听音轨已变化");
                        if(id=="A3") {
                            expect(!audio.at("duck").empty(),"配乐未执行自动避让");
                            for(const auto& point:audio.at("duck"))expect(point.at("db")<=0,"无效的配乐避让电平");
                        }
                        stem.gainDb=audio.at("gainDb").get<double>()+gains.at(id).get<double>();
                        stem.startSec=receipt.at("begin").get<int>()*film.duration()/film.frames;
                        return;
                    }
                }
                throw std::runtime_error("未找到待复听音轨");
            };
            if(original)read("A1",*original,{{"clipId","original-sound"},{"assetVersionId","original"},{"begin",0},{"end",film.frames}});
            for(int i=0;i<speech.size();++i) {
                const auto& receipt=selections.at(i);
                read("A2",speech[i],receipt);
                expect(coversEvent(lines.at(i),receipt.at("begin"),receipt.at("end"),film.frames),"旁白没有覆盖核实的画面");
            }
            read("A3",bed,selections.back());
            auto report=measure(bed);
            run.log("balance",{{"phase","timeline"},{"trackGainDb",gains},{"report",report}});
            if(report.at("ok")==true)return gains;
            expect(!pass,"实际音轨返修后仍有遮蔽");
            run.progress("正在按实际轨道音量修正遮蔽");
            J edits=J::array();
            for(auto [id,field]:{std::pair{"A1","sourceDeltaDb"},std::pair{"A3","musicDeltaDb"}}) {
                const double delta=report.at(field).get<double>();
                if(delta<0)edits.push_back({{"op","setTrackGain"},{"trackId",id},{"gainDb",gains.at(id).get<double>()+delta}});
            }
            run.edit("protect-"+std::to_string(run.revision),edits);
        }
        throw std::runtime_error("音轨复查未完成");
    }
};

J assemble(Run& run,Judgement& director,Film& film,const J& plan,const QString& data,Mix& mix) {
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

    narrate(run,director,takes,film,plan,context,data,selections,mix.speech);
    QList<Stem> bedsForMix;
    for(const auto& bed:beds) {
        Stem stem{bed,0.,bed.gain(plan.at("musicRms").get<double>())};
        stem.clip.seconds=std::min(stem.clip.seconds,film.duration());
        bedsForMix.append(stem);
    }
    run.progress("正在检测原声和配乐是否盖住旁白");
    mix.preview(run,bedsForMix);
    SoundPair mixes;
    J positions=J::array();
    for(int i=0;i<2;++i) {
        run.progress(i?"正在预演第二套混音":"正在预演第一套混音");
        J placement={{"trackId","A3"},{"begin",0},{"end",film.frames},{"allowTrim",true},
            {"fadeOutFrames",film.at(1.)},{"gainDb",bedsForMix.at(i).gainDb}};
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
    mix.bed=bedsForMix.at(pick);
    mix.bed.gainDb+=delta;
    placement["gainDb"]=mix.bed.gainDb;
    J rationale=J::array();
    for(const auto key:{"reasonA","reasonB"})
        rationale.push_back(describe(first.at(key))+" "+describe(result.at(key)));
    const auto applied=takes.apply(score,pick,rationale,placement,run.revision);
    run.receipt("score",applied);
    selections.push_back(applied);
    run.duck(plan,film);
    return selections;
}

J render(Run& run,Film& film,const QString& source,Judgement& director,const J& plan,Mix& mix,const J& selections) {
    const auto& meta=film.metadata;
    for(int pass=0;pass<2;++pass) {
        const auto gains=mix.check(run,film,selections,plan.at("lines"));
        run.progress(pass?"正在渲染调整后的版本":"正在渲染并检查音画");
        const auto draft=run.output+QString("/试听-%1.mp4").arg(pass+1);
        const auto verification=run.call("manduo_export_job",{{"outputPath",draft.toStdString()},{"kbps",meta.at("kbps")},
            {"sampleRate",48000},{"channels",2},{"hwAccel","off"},{"captions",true}});
        run.log("render",verification);
        const auto verified=run.call("manduo_verify_delivery",{{"filePath",draft.toStdString()},{"expectedWidth",meta.at("width")},
            {"expectedHeight",meta.at("height")},{"expectedFrames",film.frames},{"expectAudio",true},{"expectedSampleRate",48000}});
        run.log("verified",verified);
        expect(verified.at("frames")==film.frames && verified.at("fps")==meta.at("frameRate") &&
            verified.at("audioDecoded")==true && verified.at("channels")==2 && verified.at("revision")==run.revision,
            "输出版本或音画规格不一致");
        run.progress("正在复听导出文件");
        director.image=film.storyboard(draft);
        const auto sound=film.listen({draft});
        expect(sound.peak> -55 && std::abs(sound.seconds-film.duration())<0.23,"导出声音缺失或时长异常");
        const auto audit=auditDelivery(film,source,draft,plan.at("lines"),mix.speech,sound);
        run.log("deliveryAudit",audit);
        if(audit.at("ok")!=true) {
            expect(!pass,"重渲染后逐句时序或原画核验仍未通过，已保留试听文件与工程");
            run.progress("正在从工程重新输出并核实错位的片段");
            continue;
        }
        auto final=director.ask("final",{{"scene",plan.at("scene")},{"lines",plan.at("lines")},
            {"actualAudio",sound.evidence()},{"round",pass+1}},checkSchema(director.rules),{sound});
        const auto& note=final.at("note");
        const bool sourceLoud=film.hasSound && note.at("原声")=="过响";
        const bool musicLoud=note.at("音乐")=="压住旁白";
        expect(note.at("人声")!="缺失" && note.at("音乐")!="缺失" && note.at("失真")!="明显" &&
               note.at("结尾")!="缺失","成片声音或结尾不完整，已保留试听文件");
        if(final.at("verdict")=="pass" && !sourceLoud && !musicLoud && verified.at("audioPeakDb").get<double>()< -0.1) {
            return {{"draft",draft.toStdString()},{"sha256",verified.at("sha256")}};
        }
        expect(!pass && final.at("verdict")!="reject","成片复听未通过，已保留试听文件与工程");
        run.progress("正在按复听意见调整音量");
        J edits=J::array();
        for(auto [track,field]:{std::pair{"A1","sourceDeltaDb"},std::pair{"A2","voiceDeltaDb"},std::pair{"A3","musicDeltaDb"}}) {
            int db=final.at(field).get<int>();
            if((sourceLoud && string(track)=="A1") || (musicLoud && string(track)=="A3"))
                db=std::min(db,director.rules.at("maskingRepairDb").get<int>());
            if(db && (film.hasSound || string(track)!="A1"))
                edits.push_back({{"op","setTrackGain"},{"trackId",track},{"gainDb",gains.at(track).get<double>()+db}});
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
    const auto policy=J::parse(rules.toStdString());
    run.start(film,source,fingerprint);
    run.progress("正在规划旁白、音色与配乐");
    const J context={{"durationSec",film.duration()},{"sourceAudio",film.hasSound}};
    const J schema=planSchema(film.duration());
    // Keep only one local vision server resident, including on lower-memory machines.
    J draft;
    {
        LocalDirector planning(data,run.cancelled);
        Judgement author{run,planning,policy,image};
        draft=author.ask("plan",context,schema,original,1200);
    }
    auto plot=policy.at("plot");
    plot["brief"]=run.brief.toStdString();
    const auto plan=reviewPlot(data,film,source,draft,schema,plot,run.cancelled,
        [&](QString m){run.progress(m);},[&](string event,const J& info){run.log(event,info);});
    run.log("approvedPlan",plan);
    expect(value(plan.at("scoreA"))!=value(plan.at("scoreB")) && value(plan.at("voiceA"))!=value(plan.at("voiceB")),
        "创意方案未形成两版不同的候选");
    run.sourceTracks(film,plan);
    run.progress("正在加载本机听评模型");
    LocalDirector model(data,run.cancelled);
    Judgement director{run,model,policy,image};
    Mix mix;
    if(film.hasSound)mix.original=Stem{original.front(),0.,plan.at("sourceDb").get<double>()};
    mix.rules=director.rules.at("balance");
    const auto selections=assemble(run,director,film,plan,data,mix);
    auto rendered=render(run,film,source,director,plan,mix,selections);
    run.guard();
    expect(hash==project::sha256File(pathFromUtf8(source.toStdString())),"原始文件已变化");
    auto sequence=run.call("manduo_dump_sequence",{{"sequenceId","seq-1"}}).at("sequence");
    expect(sequence.at("revision")==run.revision,"复听后工程已改变");
    run.log("sequence",sequence);
    run.call("manduo_run_finish",{{"runId",run.id}});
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
            result["stop"]=catalog.single("manduo_run_stop",{{"runId",run.id}});
        run.log("stopped",result);
        return result;
    }
} catch(const std::exception& error) {return {{"ok",false},{"error",error.what()}};}
}
