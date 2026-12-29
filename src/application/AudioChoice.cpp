#include "AudioChoice.h"
#include "agent/audio/Takes.h"
#include "project/Sha256.h"
#include <algorithm>
#include <QByteArray>
#include <QDataStream>
#include <QIODevice>
#include "common/PathUtf8.h"
#include "media/Engine.h"
#include <set>

namespace manduo::application::audio {
using namespace project;

Scope::Scope(Session& s,const J& a,bool music)
    :session(s),store(s.store()),db(store.raw()),runs(store),kind(music?"music":"speech"),
    run(a.value("runId",s.boundRunId().value_or(""))),
    seq(a.value("sequenceId",s.boundSequenceId().value_or(""))),
    cue(a.value("cueId","")),attempt(a.value("attemptId","")) {}

bool Scope::live() const {
    if(!managed()) return !session.boundRunId() && !runs.activeForSequence(seq);
    if(session.boundRunId()!=run || session.boundSequenceId()!=seq) return false;
    auto r=runs.load(run);
    return r && r->sequenceId==seq && r->projectId==store.projectId() &&
        (r->status=="running" || r->status=="waiting") &&
        r->revision==store.currentRevision() && (runs.workspaceId(run).empty() || runs.confirmed(run));
}
void Scope::bind(sqlite3_stmt* q) const {
    bindText(q,1,run); bindText(q,2,cue); bindText(q,3,kind); bindText(q,4,attempt);
}
J Scope::link() const {
    auto s=prepare(db,"SELECT request_key,fingerprint,host_task_id,change_set_id,plan_ref,state,outputs,evidence,"
        "choice_revision,selection,placement,origin FROM roughcut_audio_link WHERE run_id=?1 AND cue_id=?2 AND kind=?3 AND attempt_id=?4");
    bind(s.get());
    auto rc=sqlite3_step(s.get());
    check(rc,db,"read audio intent");
    if(rc!=SQLITE_ROW) return nullptr;
    J o;
    int i=0;
    for(const char* name:{"requestKey","fingerprint","taskId","changeSetId","planRef","state","outputs","evidence",
                          "choiceRevision","selection","placement","origin"}) {
        if(i==8) o[name]=sqlite3_column_int64(s.get(),i);
        else if(sqlite3_column_type(s.get(),i)!=SQLITE_NULL) {
            auto text=columnText(s.get(),i);
            o[name]=i==6||i==7||i==9||i==10?J::parse(text):J(text);
        }
        ++i;
    }
    return o;
}
J Scope::candidates() const {
    auto s=prepare(db,"SELECT outputs,evidence,attempt_id FROM roughcut_audio_link "
        "WHERE run_id=? AND cue_id=? AND kind=? AND origin!='legacy' ORDER BY rowid");
    bindText(s.get(),1,run); bindText(s.get(),2,cue); bindText(s.get(),3,kind);
    J all=J::array();
    while(sqlite3_step(s.get())==SQLITE_ROW) {
        J evidence=J::parse(columnText(s.get(),1));
        for(auto& ref:J::parse(columnText(s.get(),0))) {
            J received=J::array();
            for(auto& ev:evidence) if(ev.at("source")==ref) received.push_back(ev);
            all.push_back({{"source",ref},{"attemptId",columnText(s.get(),2)},{"delivered",received}});
        }
    }
    return all;
}
int64_t Scope::revision() const {
    auto q=prepare(db,"SELECT coalesce(max(choice_revision),0) FROM roughcut_audio_link WHERE run_id=? AND cue_id=? AND kind=?");
    bindText(q.get(),1,run);bindText(q.get(),2,cue);bindText(q.get(),3,kind);
    check(sqlite3_step(q.get()),db,"choice revision");
    return sqlite3_column_int64(q.get(),0);
}

namespace {
void invalidate(Scope& s) {
    const auto next=s.revision()+1;
    auto q=prepare(s.db,"UPDATE roughcut_audio_link SET choice_revision=?, selection=NULL,"
        "state=CASE WHEN state IN ('selected','previewed') THEN 'awaitingChoice' ELSE state END "
        "WHERE run_id=? AND cue_id=? AND kind=?");
    bindInt64(q.get(),1,next);bindText(q.get(),2,s.run);bindText(q.get(),3,s.cue);bindText(q.get(),4,s.kind);
    check(sqlite3_step(q.get()),s.db,"invalidate audio choice");
}
}
J Scope::begin(const std::string& key,const std::string& digest,const std::string& origin) {
    Transaction tx(db);
    if(!live()) return fail("managed_write_refused");
    auto prev=link();
    if(prev.is_object()) {
        if(prev["requestKey"]!=key || prev["fingerprint"]!=digest || prev["origin"]!=origin) return fail("request_payload_conflict");
        if(prev.contains("taskId") || prev.contains("planRef")) {
            prev.erase("fingerprint"); prev.erase("evidence");
            return {{"ok",true},{"replayed",true},{"data",prev}};
        }
        if(prev.contains("changeSetId")) return {{"recover",prev.at("changeSetId")}};
        if(prev.at("state")=="failed") {
            auto denied=fail("audio_submission_refused");
            denied.update({{"replayed",true},{"submitted",false},{"requestKey",key}});
            return denied;
        }
        return fail("audio_submission_unknown");
    }
    auto q=prepare(db,"INSERT OR IGNORE INTO roughcut_audio_link(run_id,cue_id,kind,attempt_id,request_key,fingerprint,origin,state)"
        " VALUES(?,?,?,?,?,?,?,'intent')");
    bind(q.get());bindText(q.get(),5,key);bindText(q.get(),6,digest);bindText(q.get(),7,origin);
    check(sqlite3_step(q.get()),db,"reserve audio request");
    if(sqlite3_changes(db)!=1) return fail("request_key_conflict");
    invalidate(*this);
    tx.commit();
    return nullptr;
}

// Settle only our unsubmitted reservation. Never erase a racing receipt or
// reuse its key. A corrected request must have a new attempt and key.
J Scope::refuse(J response) {
    if(!managed()) return response;
    auto q=prepare(db,"UPDATE roughcut_audio_link SET state='failed',updated_at=CURRENT_TIMESTAMP "
        "WHERE run_id=?1 AND cue_id=?2 AND kind=?3 AND attempt_id=?4 AND state='intent' "
        "AND host_task_id IS NULL AND change_set_id IS NULL AND plan_ref IS NULL");
    bind(q.get());
    check(sqlite3_step(q.get()),db,"record refused audio submission");
    if(sqlite3_changes(db)!=1) return fail("audio_submission_unknown");
    response["submitted"]=false;
    return response;
}

bool Scope::record(const std::string& state,const std::string& task,const std::string& change,const std::string& plan) {
    if(!managed()) return true;
    Transaction tx(db);
    auto row=link();
    if(!row.is_object() || (!task.empty() && row.value("taskId",task)!=task)) return false;
    if(row.contains("taskId") && row.at("taskId")==task) return true;
    auto q=prepare(db,"UPDATE roughcut_audio_link SET state=?5,host_task_id=nullif(?6,''),change_set_id=nullif(?7,''),"
        "plan_ref=nullif(?8,''),updated_at=CURRENT_TIMESTAMP WHERE run_id=?1 AND cue_id=?2 AND kind=?3 AND attempt_id=?4");
    bind(q.get());bindText(q.get(),5,live()?state:"late");bindText(q.get(),6,task);
    bindText(q.get(),7,change);bindText(q.get(),8,plan);
    check(sqlite3_step(q.get()),db,"save audio task");
    tx.commit();
    return true;
}

J Scope::capture(const J& response) {
    if(!managed() || !response.value("ok",false)) return response;
    const auto& data=response.at("data");
    Transaction tx(db);
    if(!live()) return fail("managed_write_refused");
    auto row=link();
    if(!row.is_object() || row.value("origin","")=="legacy" || !row.contains("taskId") ||
        row.at("taskId")!=data.at("taskId")) return fail("audio_task_mismatch");
    auto out=J::array();
    auto found=data.value("status","");
    if(found=="succeeded") {
        if(kind=="music" && data.contains("musicResult")) {
            for(auto& o:data.at("musicResult").at("outputs"))
                out.push_back({{"taskId",data.at("taskId")},{"outputId",o.at("outputId")},{"sha256",o.at("sha256")}});
        } else if(kind=="speech" && data.contains("audioResult")) {
            out.push_back({{"taskId",data.at("taskId")},{"sha256",data.at("audioResult").at("sha256")}});
        }
    }
    if(!out.empty() && row.at("outputs")!=out) {
        invalidate(*this);
        auto q=prepare(db,"UPDATE roughcut_audio_link SET outputs=?5,evidence='[]',state='awaitingChoice',updated_at=CURRENT_TIMESTAMP"
            " WHERE run_id=?1 AND cue_id=?2 AND kind=?3 AND attempt_id=?4");
        bind(q.get());bindText(q.get(),5,out.dump());check(sqlite3_step(q.get()),db,"save candidates");
    } else if((found=="cancelled" || found=="failed" || found=="canceled") && row.at("outputs").empty()) {
        auto q=prepare(db,"UPDATE roughcut_audio_link SET state=?5,updated_at=CURRENT_TIMESTAMP "
            "WHERE run_id=?1 AND cue_id=?2 AND kind=?3 AND attempt_id=?4");
        bind(q.get());bindText(q.get(),5,found);check(sqlite3_step(q.get()),db,"save failed task");
    }
    J result=response;
    result["choiceRevision"]=revision();
    tx.commit();
    return result;
}

J Scope::adoptPlan(const std::string& key,const J& ref) {
    Transaction tx(db);
    if(!live())return fail("managed_write_refused");
    const auto existing=link();
    const auto digest=sha256Bytes(ref.dump());
    if(existing.is_object()) {
        if(existing.at("requestKey")!=key || existing.at("fingerprint")!=digest)return fail("request_payload_conflict");
        return {{"ok",true},{"replayed",true},{"choiceRevision",revision()},{"data",ref}};
    }
    auto q=prepare(db,"INSERT OR IGNORE INTO roughcut_audio_link(run_id,cue_id,kind,attempt_id,request_key,fingerprint,"
        "origin,state,plan_ref,outputs) VALUES(?,?,?,?,?,?,'adopted','awaitingChoice',?,?)");
    bind(q.get());bindText(q.get(),5,key);bindText(q.get(),6,digest);
    bindText(q.get(),7,ref.at("planRef").get<std::string>());bindText(q.get(),8,J::array({ref}).dump());
    check(sqlite3_step(q.get()),db,"adopt audio plan");
    if(sqlite3_changes(db)!=1)return fail("request_key_conflict");
    invalidate(*this);
    const auto rev=revision();
    tx.commit();
    return {{"ok",true},{"choiceRevision",rev},{"data",ref}};
}

bool Scope::selected(const J& ref,int64_t rev) const {
    if(!managed()) return true;
    auto row=link();
    return row.is_object() && row.contains("selection") && row.at("selection").at("source")==ref &&
        row.at("choiceRevision")==rev;
}

namespace {
bool reviewed(const J& record,const J& review) {
    if(review.value("reason","").find_first_not_of(" \n\r\t")==std::string::npos ||
        !review.contains("heardRangesMs") || !review.at("heardRangesMs").is_array() || review.at("heardRangesMs").empty()) return false;
    const auto& delivered=record.at("delivered");
    bool last=false;
    std::string series;
    int64_t offset=0,duration=0;
    for(auto& range:review.at("heardRangesMs")) {
        const auto start=range.is_array()?range.at(0):range.at("startMs");
        const auto end=range.is_array()?range.at(1):range.at("endMs");
        const auto token=range.is_object()?range.value("evidenceRef",review.value("evidenceRef","")):review.value("evidenceRef","");
        auto hit=std::find_if(delivered.begin(),delivered.end(),[&](const auto& v){
            return v.at("evidenceRef")==token && v.at("startMs")==start && v.at("endMs")==end;
        });
        // offsetMs is relative to the requested window. It cannot prove that
        // the delivered windows span the original. Require absolute continuity.
        if(hit==delivered.end() || last || hit->value("offsetMs",int64_t{-1})!=offset ||
           !start.is_number_integer() || !end.is_number_integer() || start!=offset || end<=start)return false;
        if(!offset) {
            series=hit->value("series","");
            duration=hit->value("durationMs",int64_t{0});
        }
        if(duration<=0 || series.empty() || hit->value("series","")!=series ||
           hit->value("durationMs",int64_t{0})!=duration || end>duration)return false;
        offset=end.get<int64_t>();
        last=hit->value("last",false);
    }
    return last && offset==duration;
}
}
J choice(Scope& s,const J& args,const J& ref,const std::atomic<bool>& cancel) {
    const auto action=args.at("action").get<std::string>();
    if(s.managed()) {
        auto row=s.link();
        if(!row.is_object() || std::find(row["outputs"].begin(),row["outputs"].end(),ref)==row["outputs"].end())
            return fail("audio_candidate_mismatch");
    }
    if(action=="inspect" || action=="review") {
        auto p=args.value("params",J::object());
        if(!p.is_object() || p.contains("source")) return fail("invalid_review");
        p["source"]=ref;
        if(action=="inspect") return call("audio.candidate.inspect",p);
        auto reply=call("audio.candidate.review",p,true);
        if(!reply.contains("structuredContent")) return reply.value("ok",false)?fail("audio_review_unavailable"):reply;
        auto result=reply.at("structuredContent");
        if(!result.value("ok",false)) return result;
        const auto& d=result.at("data");
        if(!d.contains("evidenceRef") || d.at("evidenceRef").empty()) return fail("audio_review_unavailable");
        for(auto& part:reply.at("content")) if(part.value("type","")=="resource" && part.at("resource").contains("blob")) {
            if(result.contains("_resource")) return fail("invalid_review");
            result["_resource"]=part.at("resource");
        }
        if(!result.contains("_resource") || result.at("_resource").at("blob").empty()) return fail("audio_review_unavailable");
        const auto bytes=QByteArray::fromBase64(QByteArray::fromStdString(result.at("_resource").at("blob").get<std::string>()),
                                                QByteArray::AbortOnBase64DecodingErrors);
        if(bytes.size()<44 || !bytes.startsWith("RIFF") || d.at("sha256")!=ref.at("sha256") ||
           d.at("previewBytes")!=bytes.size() || d.at("previewSha256")!=sha256Bytes(bytes.toStdString()) ||
           d.value("reviewState","")!="awaitingListener" || d.at("source")!=ref ||
           !d.at("durationMs").is_number_integer() || !d.at("startMs").is_number_integer() ||
           !d.at("endMs").is_number_integer() || d.at("startMs")<0 || d.at("startMs")>=d.at("endMs") ||
           d.at("endMs")>d.at("durationMs"))
            return fail("invalid_review");
        if(s.managed()) {
            Transaction tx(s.db);
            if(!s.live() || cancel) return fail("managed_write_refused");
            auto row=s.link();
            if(std::find(row["outputs"].begin(),row["outputs"].end(),ref)==row["outputs"].end()) return fail("audio_choice_stale");
            J evidence={{"source",ref},{"startMs",d.at("startMs")},{"endMs",d.at("endMs")},{"evidenceRef",d.at("evidenceRef")},
                {"last",!d.contains("nextCursor") || d.at("nextCursor").is_null() || d.at("nextCursor")==""}};
            p.erase("cursor");
            evidence["series"]=sha256Bytes(p.dump());
            evidence["durationMs"]=d.at("durationMs");
            evidence["offsetMs"]=d.value("coverage",J::object()).value("offsetMs",int64_t{0});
            J& received=row.at("evidence");
            if(std::find(received.begin(),received.end(),evidence)==received.end()) received.push_back(evidence);
            auto q=prepare(s.db,"UPDATE roughcut_audio_link SET evidence=?5,updated_at=CURRENT_TIMESTAMP "
                "WHERE run_id=?1 AND cue_id=?2 AND kind=?3 AND attempt_id=?4");
            s.bind(q.get());bindText(q.get(),5,received.dump());check(sqlite3_step(q.get()),s.db,"record delivered range");
            result["choiceRevision"]=s.revision();
            tx.commit();
        }
        return result;
    }
    if(action!="select") return place(s,args,ref,cancel);
    if(!s.managed()) return fail("audio_selection_requires_run");
    Transaction tx(s.db);
    if(cancel || !s.live()) return fail("managed_write_refused");
    if(args.at("choiceRevision")!=s.revision()) return fail("audio_choice_stale");
    auto pending=prepare(s.db,"SELECT 1 FROM roughcut_audio_link WHERE run_id=? AND cue_id=? AND kind=? "
                        "AND state IN ('intent','prepared','accepted') LIMIT 1");
    bindText(pending.get(),1,s.run);bindText(pending.get(),2,s.cue);bindText(pending.get(),3,s.kind);
    if(sqlite3_step(pending.get())==SQLITE_ROW) return fail("awaitingChoice");
    auto all=s.candidates();
    if(!args.contains("reviews") || !args.at("reviews").is_array() || args.at("reviews").size()!=all.size() || all.empty())
        return fail("awaitingChoice");
    J decisions=J::array();
    for(auto& candidate:all) {
        const auto& reviews=args.at("reviews");
        auto review=std::find_if(reviews.begin(),reviews.end(),[&](auto& item){return refOf(item,s.kind=="music")==candidate.at("source");});
        if(review==reviews.end() || !reviewed(candidate,*review)) return fail("awaitingChoice");
        auto reason=review->at("reason").get<std::string>();
        if(reason.size()>2048) return fail("review_reason_too_long");
        decisions.push_back({{"source",candidate.at("source")},{"heardRangesMs",review->at("heardRangesMs")},
            {"evidenceRef",review->value("evidenceRef","")},{"reason",reason}});
    }
    invalidate(s);
    const auto revision=s.revision();
    const auto reviewer=agent::Takes::internalSelection(args)?"internalAgent":"externalListener";
    J selected={{"source",ref},{"reviews",decisions},{"reviewer",reviewer}};
    auto q=prepare(s.db,"UPDATE roughcut_audio_link SET selection=?5,state='selected',updated_at=CURRENT_TIMESTAMP"
        " WHERE run_id=?1 AND cue_id=?2 AND kind=?3 AND attempt_id=?4");
    s.bind(q.get());bindText(q.get(),5,selected.dump());check(sqlite3_step(q.get()),s.db,"select audio");
    tx.commit();
    return {{"ok",true},{"choiceRevision",revision},{"selected",ref},{"reviewer",reviewer}};
}

// Build an ephemeral copy of the actual program graph, with an extra sound
// track. The mix is a listening aid and cannot attest to a candidate review.
J mix(Scope& s,const J& args,const std::filesystem::path& src,Sequence seq,int64_t frames,const std::atomic<bool>& cancel) {
    namespace fs=std::filesystem;
    const int64_t begin=args.at("begin"), offset=args.value("sourceIn",int64_t{0});
    if(begin<0 || offset<0 || offset>=frames || begin>INT64_MAX-frames)return fail("invalid_audio_range");
    const int64_t end=args.value("end",begin+frames-offset);
    const int64_t limit=std::max<int64_t>(1,7*int64_t(seq.frameRate.num)/seq.frameRate.den);
    const auto left=args.value("mixBegin",begin);
    const auto right=args.value("mixEnd",std::min(end,left+std::min(limit,INT64_MAX-std::max<int64_t>(0,left))));
    if(end<=begin || end-begin>frames-offset || left<begin || right>end || right<=left || right-left>limit)
        return fail("invalid_mix_range");
    if(args.contains("expectedRevision") && args.at("expectedRevision")!=seq.revision)return fail("revision_conflict");
    media::MediaInputs inputs;
    for(const auto* tracks:{&seq.videoTracks,&seq.audioTracks})for(const auto& t:*tracks)for(const auto& c:t.clips) {
        if(!c.enabled || inputs.contains(c.assetVersionId))continue;
        auto a=s.store.getAsset(c.assetVersionId);
        if(!a)return fail("mix_media_missing");
        auto file=s.store.root()/pathFromUtf8(a->relativePath.value_or(""));
        if(!fs::is_regular_file(file))file=pathFromUtf8(a->originalPath.value_or(""));
        if(!fs::is_regular_file(file))return fail("mix_media_missing");
        inputs[c.assetVersionId]={file,a->kindName(),a->hasAudio || !a->kind};
    }
    Track t;
    t.kind=TrackKind::Audio;t.index=int(seq.audioTracks.size());t.trackId="candidate-"+args.at("sha256").get<std::string>();
    if(findTrack(seq,t.trackId) || inputs.contains(t.trackId))return fail("mix_id_collision");
    Clip c;
    c.clipId=c.assetVersionId=c.trackId=t.trackId;
    c.timeline={begin,end};
    const Rational tb{seq.frameRate.den,seq.frameRate.num};
    c.sourceStart={offset,tb};c.sourceEnd={offset+end-begin,tb};
    c.audio.gainDb=args.value("gainDb",0.0);
    c.audio.fadeInFrames=args.value("fadeInFrames",0);
    c.audio.fadeOutFrames=args.value("fadeOutFrames",0);
    if(c.audio.gainDb< -96 || c.audio.gainDb>24 || c.audio.fadeInFrames<0 || c.audio.fadeOutFrames<0)return fail("invalid_mix_gain");
    t.clips.push_back(c);seq.audioTracks.push_back(t);
    inputs[t.trackId]={src,"audio",true};
    media::Engine engine;
    engine.setMediaInputs(std::move(inputs));
    if(!engine.ok() || !engine.buildGraph(seq))return fail("mix_unavailable");
    QByteArray audio;
    QDataStream pcm(&audio,QIODevice::WriteOnly);
    pcm.setByteOrder(QDataStream::LittleEndian);
    for(auto frame=left;frame<right;++frame) {
        int rate=0,ch=0;
        std::vector<int16_t> data;
        if(cancel || ((frame-left)%16==0 && !s.live()))return fail("managed_write_refused");
        if(!engine.getAudioS16(frame,rate,ch,data,16000) || rate!=16000 || ch<1 || data.empty() || data.size()%ch)
            return fail("mix_decode_failed");
        for(size_t i=0;i<data.size();i+=ch) {
            int total=0;
            for(int n=0;n<ch;++n)total+=data[i+n];
            pcm<<qint16(total/ch);
        }
    }
    if(!s.live() || seq.revision!=s.store.currentRevision())return fail("revision_conflict");
    QByteArray wav;
    QDataStream out(&wav,QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF",4);out<<quint32(audio.size()+36);
    out.writeRawData("WAVEfmt ",8);out<<quint32(16)<<quint16(1)<<quint16(1)<<quint32(16000)<<quint32(32000)<<quint16(2)<<quint16(16);
    out.writeRawData("data",4);out<<quint32(audio.size());wav.append(audio);
    const auto digest=sha256Bytes(wav.toStdString());
    return {{"ok",true},{"timelineChanged",false},{"revision",seq.revision},{"mixBegin",left},{"mixEnd",right},
            {"nextMixBegin",right<end?J(right):J(nullptr)},{"previewSha256",digest},{"sourceSha256",args.at("sha256")},
            {"_resource",{{"mimeType","audio/wav"},{"uri","manduo://audio/mix/"+digest},{"blob",wav.toBase64().toStdString()}}}};
}

}  // namespace manduo::application::audio
