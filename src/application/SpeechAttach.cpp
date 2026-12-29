#include "SpeechAttach.h"
#include "AudioChoice.h"
#include "common/PathUtf8.h"
#include "media/MediaProbe.h"
#include "project/JsonCodec.h"
#include "project/Sha256.h"
#include <QTemporaryFile>
#include <map>
#include <set>

namespace manduo::application::audio {
using namespace project;
namespace fs=std::filesystem;
namespace {
J replay(Scope& s,const std::string& request,const std::string& proof) {
    auto q=prepare(s.db,"SELECT receipt,payload FROM edit_batch WHERE request_id=? AND status='committed'");
    bindText(q.get(),1,request);
    if(sqlite3_step(q.get())!=SQLITE_ROW)return nullptr;
    const auto payload=J::parse(columnText(q.get(),1));
    if(payload.value("sfxProof","")!=proof)return fail("request_payload_conflict");
    auto result=J::parse(columnText(q.get(),0));
    result["ok"]=true;
    result["replayed"]=true;
    for(auto& op:payload.at("operations"))if(op.at("op")=="insertClip"){
        for(const char* key:{"assetVersionId","clipId","trackId"})result[key]=op.at(key);
        result["begin"]=op.at("timeline").at("begin");
        result["end"]=op.at("timeline").at("end");
    }
    return result;
}
}

J place(Scope& s,const J& args,const J& ref,const std::atomic<bool>& cancel) {
    auto& store=s.store;
    const auto mode=args.at("action").get<std::string>();
    const auto sha=ref.at("sha256").get<std::string>();
    const auto root=fs::canonical(store.root());
    const auto revision=args.value("choiceRevision",int64_t{-1});
    J identity=args;
    identity.erase("previewRef");identity.erase("action");
    const auto proof=sha256Bytes(J::array({pathToUtf8(root),store.projectId(),s.runs.workspaceId(s.run),
        s.run,s.seq,s.kind,identity}).dump());
    if(mode=="commit") {
        if(args.value("previewRef","")!=proof)return fail("preview_mismatch");
        auto r=replay(s,args.at("requestId").get<std::string>(),proof);
        if(!r.is_null())return r;
        if(s.managed() && s.session.audioPreview!=proof)return fail("stale_preview");
    }
    if(mode=="release") {
        const auto dir=root/".speech-preview";
        if(fs::weakly_canonical(dir)!=dir)return fail("unsafe_media_path");
        if(fs::is_directory(dir))for(auto& file:fs::directory_iterator(dir)) {
            const auto prefix=(s.kind=="music"?"music-":"tts-")+sha+".";
            if(fs::is_regular_file(file.symlink_status()) && pathToUtf8(file.path().filename()).starts_with(prefix) &&
               sha256File(file.path())==sha)fs::remove(file.path());
        }
        return {{"ok",true},{"timelineChanged",false}};
    }
    if(mode!="audition" && mode!="mix" && !s.selected(ref,revision))return fail("audio_choice_stale");
    QTemporaryFile temp;
    auto downloaded=readArtifact(s,args,ref,temp,cancel);
    if(!downloaded.value("ok",false) || downloaded.contains("_resource"))return downloaded;
    const auto src=pathFromUtf8(temp.fileName().toStdString());
    if(!s.live() || cancel)return fail("managed_write_refused");
    const auto seq=store.loadSequence(store.resolveSequence(s.seq));
    auto info=media::probeLocal(src,seq.frameRate);
    if(!info.audio || info.video || info.duration<=0 || info.sampleRate<=0)return fail("invalid_audio_media");
    static const std::map<std::string,std::string> formats={{"audio/wav","wav"},{"audio/x-wav","wav"},
        {"audio/mpeg","mp3"},{"audio/mp3","mp3"},{"audio/flac","flac"},{"audio/ogg","ogg"},
        {"audio/mp4","m4a"},{"audio/aac","aac"},{"audio/opus","opus"},{"audio/x-flac","flac"}};
    auto format=formats.find(downloaded.at("mime").get<std::string>());
    if(format==formats.end())return fail("unsupported_audio_format");
    const bool music=s.kind=="music";
    const auto asset=(music?"music-":"tts-")+sha;
    const auto filename=asset+"."+format->second;
    // Retain this link until the database commits. On interrupted writes the next
    // open can recognize the exact file without deleting unrelated project media.
    QTemporaryFile journal(QString::fromStdString(pathToUtf8(root/".audio-stage"/("XXXXXX-"+filename))));
    auto persist=[&](const fs::path& path) {
        if(fs::weakly_canonical(path)!=path)throw std::runtime_error("unsafe_media_path");
        fs::create_directories(path.parent_path());
        if(fs::exists(path)) {
            if(!fs::is_regular_file(path) || sha256File(path)!=sha)throw std::runtime_error("media_changed");
            return false;
        }
        if(mode=="commit") {
            auto dir=root/".audio-stage";
            if(fs::weakly_canonical(dir)!=dir)throw std::runtime_error("unsafe_media_path");
            fs::create_directories(dir);
            if(!journal.open())throw std::runtime_error("copy_failed");
            journal.close();
            auto pending=pathFromUtf8(journal.fileName().toStdString());
            if(!fs::copy_file(src,pending,fs::copy_options::overwrite_existing) || sha256File(pending)!=sha)
                throw std::runtime_error("copy_failed");
            std::error_code ec;
            fs::create_hard_link(pending,path,ec);
            if(ec && !fs::copy_file(pending,path))throw std::runtime_error("audio_collision");
            return true;
        }
        QTemporaryFile staged(QString::fromStdString(pathToUtf8(path.parent_path()/".audio-XXXXXX.part")));
        if(!staged.open())throw std::runtime_error("copy_failed");
        staged.close();
        auto staging=pathFromUtf8(staged.fileName().toStdString());
        if(!fs::copy_file(src,staging,fs::copy_options::overwrite_existing) || sha256File(staging)!=sha)
            throw std::runtime_error("copy_failed");
        if(!staged.rename(QString::fromStdString(pathToUtf8(path))))throw std::runtime_error("audio_collision");
        staged.setAutoRemove(false);
        return true;
    };
    if(mode=="audition") {
        auto path=root/".speech-preview"/filename;
        persist(path);
        return {{"ok",true},{"outputPath",pathToUtf8(path)},{"sha256",sha},{"timelineChanged",false}};
    }
    const auto track=args.value("trackId","");
    const auto tid=findTrack(seq,track);
    if(mode!="mix" && (track.empty() || (!tid && !args.value("createTrack",false)) || (tid && (tid->kind!=TrackKind::Audio || tid->locked))))
        return fail("audio_track_unavailable");
    SoundInsertion sound;
    sound.proof=proof;
    auto& a=sound.asset;
    a.assetVersionId=asset; a.mediaObjectId="media-"+asset; a.alias=(music?"配乐 ":"配音 ")+sha.substr(0,8);
    a.relativePath="media/"+filename; a.sha256=sha; a.byteSize=fs::file_size(src);
    a.kind=MediaKind::Audio; a.hasAudio=true; a.sampleRate=info.sampleRate; a.channels=info.channels;
    a.timeBase=info.timeBase; a.durationTicks=info.duration;
    if(mode=="mix")return mix(s,args,src,seq,a.frames(seq.frameRate),cancel);
    const int64_t begin=args.at("begin").get<int64_t>(),offset=args.value("sourceIn",int64_t{0});
    const auto length=a.frames(seq.frameRate);
    if(begin<0 || offset<0 || offset>=length || begin>INT64_MAX-length)return fail("invalid_audio_range");
    const auto end=args.value("end",begin+length-offset);
    if(end<=begin || end-begin>length-offset || (s.managed() && (offset || end-begin!=length) && !args.value("allowTrim",false))) {
        auto e=fail("audio_duration_mismatch");e["availableFrames"]=length-offset;e["requestedFrames"]=end-begin;return e;
    }
    const auto clip=(music?"score-":"voice-")+proof.substr(0,32);
    const J tb={{"num",seq.frameRate.den},{"den",seq.frameRate.num}};
    J ops=J::array();
    if(!tid)ops.push_back({{"op","addTrack"},{"kind","audio"},{"trackId",track}});
    if(args.contains("replaceClipId")) {
        const auto target=args.at("replaceClipId").get<std::string>();
        if(!tid || std::none_of(tid->clips.begin(),tid->clips.end(),[&](const auto& c){return c.clipId==target;}))
            return fail("replace_target_missing");
        if(s.managed()) {
            auto q=prepare(s.db,"SELECT 1 FROM roughcut_audio_link WHERE run_id=? AND cue_id=? AND kind=? AND json_extract(placement,'$.clipId')=?");
            bindText(q.get(),1,s.run);bindText(q.get(),2,s.cue);bindText(q.get(),3,s.kind);bindText(q.get(),4,target);
            if(sqlite3_step(q.get())!=SQLITE_ROW)return fail("replace_target_mismatch");
        }
        ops.push_back({{"op","deleteClip"},{"clipId",target}});
    }
    ops.push_back({{"op","insertClip"},{"clipId",clip},{"trackId",track},{"assetVersionId",asset},
          {"timeline",{{"begin",begin},{"end",end}}},{"sourceStart",{{"pts",offset},{"timeBase",tb}}},
          {"sourceEnd",{{"pts",offset+end-begin},{"timeBase",tb}}}});
    if(args.contains("gainDb") || args.contains("fadeInFrames") || args.contains("fadeOutFrames"))
        ops.push_back({{"op","setAudioParams"},{"clipId",clip},{"audio",{{"gainDb",args.value("gainDb",0.0)},
            {"fadeInFrames",args.value("fadeInFrames",0)},{"fadeOutFrames",args.value("fadeOutFrames",0)},{"muted",false}}}});
    J raw={{"requestId",args.at("requestId")},{"projectId",store.projectId()},{"sequenceId",seq.sequenceId},
           {"expectedRevision",args.at("expectedRevision")},{"operations",ops}};
    if(s.managed()) raw["runId"]=s.run;
    auto batch=batchFromJson(raw);
    if(batch.requestId.empty()) return fail("request_required");
    J result={{"ok",true},{"assetVersionId",asset},{"clipId",clip},{"trackId",track},{"begin",begin},{"end",end},
              {"previewRef",proof},{"revision",seq.revision},{"sha256",sha}};
    if(mode=="preview") {
        J changes=J::array();
        auto r=store.preview(batch,&sound,nullptr,&changes);
        if(!r.ok)return fail(r.error?r.error->code:"preview_failed");
        if(s.managed()) {
            auto watched=s.runs.preview(s.run,batch.requestId,seq.revision,changes,true);
            if(!watched.value("ok",false))return fail("managed_write_refused");
            s.session.audioPreview=proof;
        }
        return result;
    }
    const auto dest=root/"media"/filename;
    bool created=false;
    sound.discardNewMedia=[&]() noexcept {if(created){std::error_code ec;fs::remove(dest,ec);}};
    sound.stage=[&](sqlite3* db) {
        if(cancel || !s.selected(ref,revision))throw std::runtime_error("audio_choice_stale");
        created=persist(dest);
        if(s.managed()) {
            auto q=prepare(db,"UPDATE roughcut_audio_link SET placement=?5,state='committed',updated_at=CURRENT_TIMESTAMP "
                "WHERE run_id=?1 AND cue_id=?2 AND kind=?3 AND attempt_id=?4");
            const J receipt={{"requestId",batch.requestId},{"receiptId","rcpt-"+batch.requestId},{"clipId",clip},{"assetVersionId",asset},
                {"trackId",track},{"begin",begin},{"end",end},{"revision",batch.expectedRevision+1},{"source",ref}};
            s.bind(q.get());bindText(q.get(),5,receipt.dump());check(sqlite3_step(q.get()),db,"record audio receipt");
            if(sqlite3_changes(db)!=1)throw std::runtime_error("audio_link_missing");
        }
    };
    sound.checkBeforeCommit=[&]{
        if(cancel || fs::canonical(dest)!=dest || sha256File(dest)!=sha)throw std::runtime_error("audio_changed");
    };
    auto r=store.commit(batch,&sound);
    if(!r.ok)return fail(r.error?r.error->code:r.conflictCode.value_or("commit_failed"));
    result["revision"]=r.newRevision;result["receiptId"]=r.receiptId;result["undoToken"]=r.undoToken;
    s.session.audioPreview.clear();
    return result;
}
} // namespace manduo::application::audio
