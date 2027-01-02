#include "domain/CommandApply.h"
#include "domain/RateMap.h"
#include "domain/SpeedMap.h"
#include <cmath>
#include <fstream>
#include "common/PathUtf8.h"
#include "domain/RippleDelete.h"
#include "project/ProjectStore.h"
#include "project/Schema.h"
#include "application/RoughCutPlanner.h"
#include "project/SearchNormalize.h"
#include "application/MusicBudget.h"
#include <algorithm>
#include <cassert>
#include <ctime>
#include <filesystem>
#include <iostream>

using namespace manduo;

#define CHECK(cond) do { if (!(cond)) { std::cerr << "CHECK failed: " #cond << "\n"; return 1; } } while (0)

static Sequence demoSequence() {
    Sequence s;
    s.sequenceId = "seq-1";
    s.frameRate = {24, 1};
    Track v;
    v.trackId = "V1";
    v.kind = TrackKind::Video;
    Track a;
    a.trackId = "A1";
    a.kind = TrackKind::Audio;
    s.videoTracks.push_back(v);
    s.audioTracks.push_back(a);
    return s;
}

static InsertClip insert(const Id& clip, const Id& track, int64_t b, int64_t e) {
    InsertClip c;
    c.clipId = clip;
    c.trackId = track;
    c.assetVersionId = "av-1";
    c.timeline = {b, e};
    c.sourceStart = {b * 1001, {1, 24}};
    c.sourceEnd = {e * 1001, {1, 24}};
    return c;
}

int main() {
    try {
        {
            auto seeded=applyBatch(demoSequence(),{insert("voice","A1",0,24),insert("image","V1",0,24)});
            CHECK(seeded.ok);
            auto original=sequenceFromJson(toJson(seeded.sequence));
            CHECK(findClip(original,"voice")->labelColor.empty());
            CHECK(!toJson(*findClip(original,"voice")).contains("labelColor"));
            for (const auto* color:{"red","orange","yellow","green","teal","blue","purple","pink"}) {
                const auto encoded=commandToJson(SetClipColor{"voice",color});
                CHECK(encoded.at("op")=="setClipColor" && encoded.at("labelColor")==color);
                auto colored=applyBatch(original,{commandFromJson(encoded),SetClipColor{"image",color}});
                CHECK(colored.ok);
                auto snapshot=sequenceFromJson(toJson(colored.sequence));
                CHECK(findClip(snapshot,"voice")->labelColor==color && findClip(snapshot,"image")->labelColor==color);
                auto cleared=applyBatch(snapshot,{SetClipColor{"voice",""},SetClipColor{"image",""}});
                CHECK(cleared.ok && cleared.sequence.audioTracks==original.audioTracks &&
                      cleared.sequence.videoTracks==original.videoTracks);
            }
            CHECK(!applyBatch(original,{SetClipColor{"voice","#123456"}}).ok);
            CHECK(!applyBatch(original,{SetClipColor{"missing","blue"}}).ok);
            original.audioTracks[0].locked=true;
            CHECK(!applyBatch(original,{SetClipColor{"voice","green"}}).ok);
        }
        CHECK(ticksToProjectFrame(2500, {1, 24000}, {24, 1}) == 3);
        CHECK(ticksToProjectFrame(3750, {1, 90000}, {24, 1}) == 1);
        auto seq = demoSequence();
        {
            auto base=seq;
            base.videoTracks.push_back({"V2",TrackKind::Video,1});
            base.audioTracks.push_back({"A2",TrackKind::Audio,1});
            base.audioTracks.push_back({"A3",TrackKind::Audio,2});
            auto scene=insert("scene","V1",0,100), linked=insert("linked","A2",0,100);
            scene.linkGroupId=linked.linkGroupId="sync";
            auto fixture=applyBatch(base,{scene,linked,insert("music","A3",0,96),
                insert("left","V2",0,22),insert("middle","V2",22,26),insert("right","V2",26,100),
                insert("one","A1",10,30),insert("two","A1",50,60),insert("last","A1",70,90)});
            CHECK(fixture.ok);
            auto& timeline=fixture.sequence;
            timeline.markers={{70,"tail"}};
            const std::vector<Clip> chosen{*findClip(timeline,"one"),*findClip(timeline,"two")};
            auto plan=planRippleDelete(timeline,chosen,"test");
            CHECK(plan.error.empty() && plan.ops.size()==2);
            auto edited=applyBatch(timeline,plan.ops);
            CHECK(edited.ok);
            const auto& out=edited.sequence;
            CHECK(!findClip(out,"middle") && !findClip(out,"one") && !findClip(out,"two"));
            CHECK(findClip(out,"left")->timeline.end==10 && findClip(out,"right")->timeline.begin==10);
            CHECK(findClip(out,"last")->timeline.begin==40 && out.markers.front().frame==40);
            CHECK(out.audioTracks[2]==timeline.audioTracks[2]);
            CHECK(out.videoTracks[0].clips.size()==3 && out.audioTracks[1].clips.size()==3);
            for (int j=0;j<3;++j) {
                const auto& v=out.videoTracks[0].clips[j];
                const auto& a=out.audioTracks[1].clips[j];
                CHECK(v.timeline==a.timeline && v.linkGroupId==a.linkGroupId && v.sourceStart==a.sourceStart);
            }
            CHECK(out.videoTracks[0].clips[2].sourceStart.pts==60);
            auto overlap=planRippleDelete(timeline,{chosen.front(),*findClip(timeline,"music")},"overlap");
            auto combined=applyBatch(timeline,overlap.ops);
            CHECK(overlap.error.empty() && combined.ok && combined.sequence.videoTracks[0].clips.size()==1);
            CHECK(combined.sequence.videoTracks[0].clips.front().sourceStart.pts==96);
            CHECK(findClip(combined.sequence,"two")->timeline.begin==30);
            auto adjacent=applyBatch(timeline,{insert("next","A1",30,43)});
            CHECK(adjacent.ok);
            auto joined=planRippleDelete(adjacent.sequence,{chosen.front(),*findClip(adjacent.sequence,"next")},"joined");
            CHECK(joined.error.empty() && joined.ops.size()==1 && std::get<SpliceRange>(joined.ops[0]).timeline.duration()==33);
            // The original sound for a later picture needs to move, but its
            // track also has an unrelated independent recording under the cut.
            auto conflict=timeline;
            auto* v=findClip(conflict,"scene");
            auto* a=findClip(conflict,"linked");
            v->timeline.begin=a->timeline.begin=40;
            v->sourceStart.pts=a->sourceStart.pts=40;
            auto blockedFixture=applyBatch(conflict,{insert("voice","A2",0,40)});
            CHECK(blockedFixture.ok);
            auto protect=planRippleDelete(blockedFixture.sequence,chosen,"test");
            CHECK(!protect.error.empty() && protect.ops.empty());
            // The linked soundtrack is quiet on [12,23), but an overlapping
            // second recording has speech until 18 and again from 21.
            std::vector<Clip> voices{*findClip(timeline,"linked"),chosen.front()};
            const auto silence=commonSilenceRanges(voices,{{{12,23},{70,80}},{{18,21}}});
            CHECK(silence.size()==2 && silence[0].begin==18 && silence[0].end==21);
            CHECK(silence[1].begin==70 && silence[1].end==80);
            auto strip=planRippleDelete(timeline,voices,"strip",&silence);
            // A second, unselected recording occupies A1 at [70,90).
            CHECK(!strip.error.empty() && strip.ops.empty());
            const auto clean=commonSilenceRanges(voices,{{{12,23},{35,45}},{{18,21}}});
            strip=planRippleDelete(timeline,voices,"strip",&clean);
            CHECK(strip.error.empty() && strip.ops.size()==2);
            auto silenced=applyBatch(timeline,strip.ops);
            CHECK(silenced.ok && silenced.sequence.audioTracks[2]==timeline.audioTracks[2]);
            CHECK(silenced.sequence.videoTracks[0].clips.size()==3);
            CHECK(silenced.sequence.videoTracks[0].clips.back().timeline.end==87);
            CHECK(silenced.sequence.audioTracks[1].clips.back().timeline.end==87);
            CHECK(silenced.sequence.videoTracks[1].clips.back().timeline.end==87);
            const std::vector<Clip> linkedOnly{voices[0]};
            const auto single=commonSilenceRanges(linkedOnly,{{{12,18}}});
            auto oneCut=planRippleDelete(timeline,linkedOnly,"single",&single);
            auto singleEdit=applyBatch(timeline,oneCut.ops);
            CHECK(singleEdit.ok && singleEdit.sequence.videoTracks[1].clips.back().timeline.end==94);
            CHECK(singleEdit.sequence.audioTracks[0]==timeline.audioTracks[0]);
            CHECK(commonSilenceRanges(voices,{{{12,23}}, {}}).empty());
            timeline.videoTracks[1].locked=true;
            auto blocked=planRippleDelete(timeline,chosen,"test");
            CHECK(!blocked.error.empty() && blocked.ops.empty());
            timeline.videoTracks[1].locked=false;
            timeline.audioTracks[1].locked=true;
            CHECK(!planRippleDelete(timeline,chosen,"test").error.empty());
        }
        {
            auto pair=insert("pic","V1",0,100);
            pair.linkSourceAudio=true;
            auto base=applyBatch(seq,{pair}).sequence;
            OverwriteClip silent{"V1","still","image",{20,50},{0,{1,24}},{30,{1,24}}};
            auto replaced=applyBatch(base,{silent});
            CHECK(replaced.ok && replaced.sequence.audioTracks[0].clips==base.audioTracks[0].clips);
            auto mix=insert("music","A1",0,100);
            auto occupied=applyBatch(seq,{mix}).sequence;
            silent.assetVersionId="video";
            silent.linkSourceAudio=true;
            CHECK(!applyBatch(occupied,{silent}).ok);
            occupied.audioTracks.push_back({"A2",TrackKind::Audio,1});
            replaced=applyBatch(occupied,{silent});
            CHECK(replaced.ok && replaced.sequence.audioTracks[0].clips==occupied.audioTracks[0].clips);
            CHECK(replaced.sequence.audioTracks[1].clips.size()==1);
        }
        {
            auto base=applyBatch(seq,{insert("v","V1",10,20),insert("a","A1",10,20),
                insert("v2","V1",30,40),insert("late","V1",50,80)}).sequence;
            base.captions={{0,15,"left"},{15,25,"right"},{9,42,"span"},{10,20,"gone"},{50,55,"follow"}};
            base.captions.back().binding="clip";
            base.captions.back().clipId="late";
            base.markers={{10,"gone"},{20,"edge"},{19,"stay","fixed-id","fixed"},{50,"tail"}};
            auto result=applyBatch(base,{RippleDeleteClip{"v2"},RippleDeleteClip{"a"},RippleDeleteClip{"v"}});
            CHECK(result.ok);
            auto& out=result.sequence;
            CHECK(out.markers.size()==3 && out.markers[0].frame==10 && out.markers[1].frame==19 && out.markers[2].frame==30);
            CHECK(out.captions.size()==4 && out.captions[0].end==10 && out.captions[1].begin==10 &&
                  out.captions[1].end==15 && out.captions[2].end==22 && out.captions[3].begin==30);
            base.markers[2].frame=10;
            CHECK(!applyBatch(base,{RippleDeleteClip{"v"}}).ok);
            CHECK(applyBatch(seq,{SetMarker{10,"fixed","a","clip","missing"}}).ok==false);
        }
        {
            auto source=applyBatch(seq,{insert("a","V1",0,96)}).sequence;
            auto& clip=source.videoTracks[0].clips[0];
            auto& k=clip.transform.keys.emplace_back();
            k.frame=12;
            k.inHandle.du=-2;
            auto& gain=k.propCurves["volume"];
            gain.gainRangeBegin=1; gain.gainRangeEnd=24; gain.outHandle.du=3;
            clip.speed=SpeedCurve{{SpeedKey{0,1},SpeedKey{24,0,"hold","hold",{},{},12}},"keep",true,96};
            convertRate(source,{48,1});
            CHECK(k.frame==24 && k.inHandle.du==-4 && gain.gainRangeBegin==2 && gain.gainRangeEnd==48 && gain.outHandle.du==6);
            CHECK(clip.speed->fixedDuration==192 && clip.speed->keys[1].source==48 && clip.speed->keys[1].holdFrames==24);
            CHECK(clip.sourceEnd.pts==96*1001);
            clip.transform.keys.push_back(MotionKey{25});
            bool rejected=false;
            try {convertRate(source,{12,1});} catch (const RateError& e) {rejected=std::string(e.code)=="short_keys";}
            CHECK(rejected);
        }
        {
            auto v=insert("v","V1",0,96), a=insert("a","A1",0,96);
            v.linkGroupId=a.linkGroupId="sync";
            v.sourceStart.pts=a.sourceStart.pts=12;
            v.sourceEnd.pts=a.sourceEnd.pts=108;
            auto pair=applyBatch(seq,{v,a}).sequence;
            SpliceRange shift{{24,48},{},"push",true};
            const auto pushed=applyCommand(pair,shift,0);
            CHECK(pushed.ok && pushed.newClipIds.size()==2);
            CHECK(findClip(pushed.sequence,"push-v")->sourceStart.pts==36);
            CHECK(findClip(pushed.sequence,"push-v")->timeline.begin==48);
            CHECK(findClip(pushed.sequence,"push-a")->linkGroupId==findClip(pushed.sequence,"push-v")->linkGroupId);
            CHECK(applyCommand(pushed.sequence,SpliceRange{{24,48},{},"gap",false,true},0).ok);
            CHECK(!applyCommand(pair,SpliceRange{{24,48},{},"gap",false,true},0).ok);
            auto extracted=applyCommand(pair,SpliceRange{{24,48},{},"cut"},0);
            CHECK(extracted.ok && findClip(extracted.sequence,"cut-a")->sourceStart.pts==60);
            CHECK(findClip(extracted.sequence,"cut-v")->timeline.end==72);
            CHECK(!applyCommand(pair,SpliceRange{{24,48},{"V1"},"partial"},0).ok);
            pair.markers={{0,"a"},{23,"b"},{24,"c"},{49,"d"}};
            pair.captions={{0,18,"gone"},{18,52,"keep"},{50,60,"tail"}};
            pair.audioTracks.front().clips[0].audio.fadeInFrames=6;
            CHECK(planRipple(pair,0,true,{},"head").ops.empty());
            auto plan=planRipple(pair,24,true,{},"head");
            CHECK(plan.confirm && plan.markers==4 && plan.captions==3);
            auto head=applyBatch(pair,plan.ops);
            CHECK(head.ok && findClip(head.sequence,"a")->audio.fadeInFrames==0);
            CHECK(findClip(head.sequence,"v")->sourceStart.pts==36 && findClip(head.sequence,"v")->timeline.end==72);
            CHECK(head.sequence.markers.size()==2 && head.sequence.markers.front().name=="c" && head.sequence.markers[1].frame==25);
            CHECK(head.sequence.captions.size()==2 && head.sequence.captions.front().begin==0 && head.sequence.captions.back().begin==26);
            auto tail=applyBatch(pair,planRipple(pair,24,false,{},"tail").ops);
            CHECK(tail.ok && findClip(tail.sequence,"v")->sourceEnd.pts==36 && findClip(tail.sequence,"a")->timeline.end==24);
            pair.audioTracks.front().locked=true;
            CHECK(planRipple(pair,24,true,{},"head").ops.empty());
            auto refused=applyCommand(pair,shift,0);
            CHECK(!refused.ok && refused.sequence.videoTracks==pair.videoTracks && refused.changes.empty());
        }
        {
            auto v=insert("derived","V1",100,180), a=insert("voice","A1",100,180);
            v.sourceStart.pts=a.sourceStart.pts=7;
            v.sourceEnd.pts=a.sourceEnd.pts=87;
            v.linkGroupId=a.linkGroupId="sync";
            auto pair=applyBatch(seq,{v,a}).sequence;
            CHECK(planRipple(pair,99,true,{},"p").ops.empty());
            CHECK(planRipple(pair,100,false,{},"p").ops.empty());
            CHECK(planRipple(pair,180,true,{},"p").ops.empty());
            for (const auto p:{101,132,179}) for (bool left:{true,false}) {
                auto plan=planRipple(pair,p,left,{},"p");
                CHECK(!plan.confirm && !plan.ops.empty());
                auto out=applyBatch(pair,plan.ops);
                CHECK(out.ok);
                for (const auto id:{"derived","voice"}) {
                    const auto* c=findClip(out.sequence,id);
                    CHECK(c && c->timeline.begin==100 && c->timeline.end==(left?280-p:p));
                    CHECK(c->sourceStart.pts==(left?p-93:7) && c->sourceEnd.pts==(left?87:p-93));
                }
            }
            // A linked peer can be entirely outside the cut and still lose sync.
            auto moved=pair;
            findClip(moved,"voice")->timeline={200,280};
            moved.audioTracks[0].name="VO";
            CHECK(planRipple(moved,132,true,{},"p").error.find("VO")!=std::string::npos);
            auto free=applyCommand(moved,UnlinkClip{"voice"},0).sequence;
            free.audioTracks[0].locked=true;
            CHECK(planRipple(free,132,true,{},"p").ops.empty());
            free.audioTracks[0].locked=false;
            auto shifted=applyBatch(free,planRipple(free,132,true,{},"p").ops);
            CHECK(shifted.ok && findClip(shifted.sequence,"voice")->timeline.begin==168);
            findClip(free,"derived")->groupId=findClip(free,"voice")->groupId="scene";
            CHECK(planRipple(free,132,true,{},"p").ops.empty());

            auto mixed=applyCommand(pair,UnlinkClip{"voice"},0).sequence;
            CHECK(planRipple(mixed,132,true,{},"p").ops.empty());
            mixed.videoTracks[0].target=true;
            auto* voice=findClip(mixed,"voice");
            voice->timeline={90,190};
            voice->sourceEnd.pts=107;
            voice->audio.fadeInFrames=voice->audio.fadeOutFrames=70;
            voice->transform.fadeIn=voice->transform.fadeOut=60;
            voice->transform.keys={{7,1},{107,2}};
            voice->groupId="scene";
            mixed.captions={{90,100,"before"},{90,140,"span"},{101,132,"gone"},{132,150,"next"}};
            mixed.markers={{99,"before"},{100,"gone"},{132,"keep"},{164,"later"}};
            auto plan=planRipple(mixed,132,true,{},"p");
            CHECK(plan.confirm && plan.captions==3 && plan.markers==3);
            auto out=applyBatch(mixed,plan.ops);
            CHECK(out.ok && out.newClipIds.size()==1);
            auto* l=findClip(out.sequence,"voice");
            auto* r=findClip(out.sequence,"p-voice");
            CHECK(l && r && l->sourceEnd.pts==17 && r->sourceStart.pts==49);
            CHECK(l->groupId=="scene" && r->groupId=="p-scene");
            CHECK(l->audio.fadeInFrames==10 && l->audio.fadeOutFrames==0);
            CHECK(r->audio.fadeInFrames==0 && r->audio.fadeOutFrames==58);
            CHECK(l->transform.fadeIn==10 && l->transform.fadeOut==0);
            CHECK(r->transform.fadeIn==0 && r->transform.fadeOut==58);
            CHECK(r->transform.keys==voice->transform.keys && l->transform.keys==voice->transform.keys);
            const auto& cues=out.sequence.captions;
            CHECK(cues.size()==3 && cues[0].end==100 && cues[1].begin==90 && cues[1].end==108);
            CHECK(cues[2].begin==100 && cues[2].end==118);
            const auto& marks=out.sequence.markers;
            CHECK(marks.size()==3 && marks[0].frame==99 && marks[1].name=="keep" && marks[1].frame==100);
            CHECK(marks[2].name=="later" && marks[2].frame==132);
            CHECK(planRipple(mixed,99,true,{},"p").ops.empty());
            auto preferred=planRipple(mixed,132,true,{"voice"},"p");
            CHECK(!preferred.ops.empty() && std::get<SpliceRange>(preferred.ops.front()).timeline.begin==90);
            findClip(mixed,"derived")->groupId="p-scene";
            CHECK(planRipple(mixed,132,true,{},"p").ops.empty());
        }
        {
            auto samples=demoSequence();
            samples.frameRate={30000,1001};
            auto a=insert("bed","A1",0,100);
            a.sourceStart={0,{1,48000}};
            a.sourceEnd={160160,{1,48000}};
            samples=applyBatch(samples,{a}).sequence;
            for (int n=1;n<=50;++n) {
                auto plan=planRipple(samples,1,true,{},"sample");
                CHECK(!plan.ops.empty());
                auto out=applyBatch(samples,plan.ops);
                CHECK(out.ok);
                samples=std::move(out.sequence);
                const auto* bed=findClip(samples,"bed");
                CHECK(bed && bed->sourceStart.pts==(8008*n+2)/5 && bed->sourceEnd.pts==160160);
                CHECK(bed->timeline.duration()==100-n);
            }
        }
        auto r1 = applyCommand(seq, insert("clip-7", "V1", 192, 288), 0);
        CHECK(r1.ok);
        auto split = applyCommand(r1.sequence, SplitClip{"clip-7", 240, "clip-7b"}, 0);
        CHECK(split.ok);
        const auto* left = findClip(split.sequence, "clip-7");
        const auto* right = findClip(split.sequence, "clip-7b");
        CHECK(left && right);
        CHECK((left->timeline == HalfOpenRange{192, 240}));
        CHECK((right->timeline == HalfOpenRange{240, 288}));

        auto collide = applyCommand(r1.sequence, insert("clip-x", "V1", 200, 220), 0);
        CHECK(!collide.ok);
        CHECK(collide.error.code == "collision");

        std::vector<Command> ops;
        ops.push_back(insert("clip-a", "V1", 0, 24));
        ops.push_back(insert("clip-b", "V1", 12, 36));
        auto batch = applyBatch(demoSequence(), ops);
        CHECK(!batch.ok);
        CHECK(batch.error.index == 1);

        auto locked = r1.sequence;
        locked.videoTracks[0].locked = true;
        auto splitLocked = applyCommand(locked, SplitClip{"clip-7", 240, "clip-7b"}, 0);
        CHECK(!splitLocked.ok);
        CHECK(splitLocked.error.code == "track_locked");

        auto seq2 = demoSequence();
        seq2 = applyCommand(seq2, insert("c1", "V1", 0, 10), 0).sequence;
        seq2 = applyCommand(seq2, insert("c2", "V1", 10, 20), 0).sequence;
        seq2 = applyCommand(seq2, insert("c3", "V1", 20, 30), 0).sequence;
        auto rip = applyCommand(seq2, RippleDeleteClip{"c2"}, 0);
        CHECK(rip.ok);
        const auto* c3 = findClip(rip.sequence, "c3");
        CHECK(c3 && c3->timeline.begin == 10 && c3->timeline.end == 20);
        CHECK(!findClip(rip.sequence, "c2"));

        CHECK(isSupportedProjectRate(Rational{24000, 1001}));

        using manduo::application::authorizeMusic;
        using manduo::application::MusicRequest;
        CHECK(authorizeMusic(MusicRequest{"local", false, 0, 0}).ok);
        CHECK(authorizeMusic(MusicRequest{"paid", true, 0, 100}).code == "no_budget");
        CHECK(!authorizeMusic(MusicRequest{"paid", true, 0, 100}).ok);
        CHECK(authorizeMusic(MusicRequest{"paid", true, 50, 100}).code == "budget_exceeded");
        CHECK(authorizeMusic(MusicRequest{"paid", true, 200, 100}).ok);

        const auto tokens = project::shortTokens(project::normalizeText("压抑"));
        CHECK(std::find(tokens.begin(), tokens.end(), project::normalizeText("压抑")) != tokens.end() || tokens.size() >= 2);

        const auto dir = std::filesystem::temp_directory_path() / ("manduo-domain-test-" + std::to_string(std::time(nullptr)));
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        {
            auto store = project::ProjectStore::create(dir, "demo", "Demo", {24, 1});
            project::AssetVersionRecord asset;
            asset.assetVersionId = "av-1";
            asset.alias = "fixture";
            asset.mediaObjectId = "media-av-1";
            asset.sha256 = std::string(64, 'a');
            asset.byteSize = 1;
            store.upsertAsset(asset);
            {
                auto file=dir/"take.mov", folder=dir/"candidates", backup=folder/"original.mov";
                std::filesystem::create_directory(folder);
                std::ofstream(file)<<"original";
                auto test=asset;
                test.assetVersionId="take";
                test.mediaObjectId="take-media";
                test.sha256.reset();
                test.originalPath=pathToUtf8(file);
                test.byteSize=8;
                store.upsertAsset(test);
                std::filesystem::copy_file(file,backup);
                std::ofstream(file)<<"replaced";
                CHECK(store.relinkByHash(folder,[]{return true;})==0);
                CHECK(store.getAsset("take")->originalPath==test.originalPath);
                CHECK(store.relinkByHash(folder)==1);
                CHECK(store.getAsset("take")->originalPath==pathToUtf8(backup));
            }
            EditBatch eb;
            eb.projectId = "demo";
            eb.sequenceId = "seq-1";
            eb.expectedRevision = 0;
            eb.requestId = "roughcut-07";
            eb.operations.push_back(insert("clip-7", "V1", 192, 288));
            const auto preview = store.preview(eb);
            CHECK(preview.ok);
            CHECK(store.currentRevision() == 0);
            const auto committed = store.commit(eb);
            CHECK(committed.ok);
            CHECK(committed.newRevision == 1);
            const auto again = store.commit(eb);
            CHECK(again.ok && again.newRevision == 1);
            EditBatch splitBatch = eb;
            splitBatch.requestId = "roughcut-07-split";
            splitBatch.expectedRevision = 1;
            splitBatch.operations = {SetClipColor{"clip-7","purple"},SplitClip{"clip-7", 240, "clip-7b"}};
            const auto splitCommit = store.commit(splitBatch);
            CHECK(splitCommit.ok);
            CHECK(splitCommit.newRevision == 2);
            auto reopened = project::ProjectStore::open(dir);
            const auto loaded = reopened.loadSequence("seq-1");
            const auto* l = findClip(loaded, "clip-7");
            const auto* rgt = findClip(loaded, "clip-7b");
            CHECK(l && rgt);
            CHECK(l->labelColor=="purple" && rgt->labelColor=="purple");
            CHECK((l->timeline == HalfOpenRange{192, 240}));
            CHECK((rgt->timeline == HalfOpenRange{240, 288}));
            auto ripple=splitBatch;
            ripple.requestId="roughcut-07-ripple";
            ripple.expectedRevision=2;
            ripple.operations=planRipple(loaded,212,true,{"clip-7"},"join").ops;
            CHECK(!ripple.operations.empty() && reopened.preview(ripple).ok && reopened.currentRevision()==2);
            const auto edited=reopened.commit(ripple);
            CHECK(edited.ok);
            auto historyBase=[&] {
                auto first=project::prepare(reopened.raw(),"SELECT MIN(id) FROM history_stack WHERE kind='undo'");
                project::check(sqlite3_step(first.get()),reopened.raw(),"read history base");
                return sqlite3_column_int64(first.get(),0);
            };
            const auto firstHistoryId=historyBase();
            const auto undone=reopened.undo(edited.undoToken,"undo-join");
            CHECK(undone.ok && reopened.loadSequence("seq-1").videoTracks==loaded.videoTracks);
            CHECK(historyBase()==firstHistoryId);
            CHECK(project::ProjectStore::open(dir).redo(undone.undoToken,"redo-join").ok);
            CHECK(historyBase()==firstHistoryId);
            // Reopen between stack transfers. Both inverse entries must survive.
            CHECK(reopened.undo({},"undo-join-again").ok);
            CHECK(project::ProjectStore::open(dir).undo({},"undo-split").ok);
            CHECK(!findClip(reopened.loadSequence("seq-1"),"clip-7b"));
            CHECK(project::ProjectStore::open(dir).redo({},"redo-split").ok);
            CHECK(reopened.loadSequence("seq-1").videoTracks==loaded.videoTracks);
            CHECK(reopened.redo({},"redo-join-again").ok);
            CHECK(historyBase()==firstHistoryId);
            auto restored=project::ProjectStore::open(dir).loadSequence("seq-1");
            CHECK(restored.videoTracks==applyBatch(loaded,ripple.operations).sequence.videoTracks);
            CHECK(findClip(restored,"clip-7b")->timeline.begin==220);
            EditBatch clear=eb;
            clear.requestId="clear-clip-color";
            clear.expectedRevision=restored.revision;
            clear.operations={SetClipColor{"clip-7b",""}};
            auto cleared=reopened.commit(clear);
            CHECK(cleared.ok);
            auto readback=project::ProjectStore::open(dir).loadSequence("seq-1");
            CHECK(findClip(readback,"clip-7b")->labelColor.empty());
            CHECK(reopened.undo(cleared.undoToken,"restore-color").ok);
            auto recovered=reopened.loadSequence("seq-1");
            CHECK(findClip(recovered,"clip-7b")->labelColor=="purple");
        }
        std::filesystem::remove_all(dir, ec);

        // AddTrack, UnlinkClip, and alias undo stack.
        {
            auto seq = demoSequence();
            auto added = applyCommand(seq, AddTrack{"V2", TrackKind::Video, -1}, 0);
            CHECK(added.ok);
            CHECK(added.sequence.videoTracks.size() == 2);
            CHECK(added.sequence.videoTracks.back().trackId == "V2");
            auto dup = applyCommand(added.sequence, AddTrack{"V2", TrackKind::Video, -1}, 0);
            CHECK(!dup.ok);

            InsertClip v = insert("v-link", "V1", 0, 24);
            v.linkGroupId = std::string{"lnk-1"};
            InsertClip a = insert("a-link", "A1", 0, 24);
            a.linkGroupId = std::string{"lnk-1"};
            seq = applyCommand(demoSequence(), v, 0).sequence;
            seq = applyCommand(seq, a, 0).sequence;
            CHECK(findClip(seq, "v-link")->linkGroupId);
            CHECK(findClip(seq, "a-link")->linkGroupId);
            auto un = applyCommand(seq, UnlinkClip{"v-link"}, 0);
            CHECK(un.ok);
            CHECK(!findClip(un.sequence, "v-link")->linkGroupId);
            CHECK(!findClip(un.sequence, "a-link")->linkGroupId);
        }
        {
            const auto aliasDir = std::filesystem::temp_directory_path() / "manduo-alias-undo";
            std::filesystem::remove_all(aliasDir, ec);
            auto store = project::ProjectStore::create(aliasDir, "alias-demo", "Alias");
            project::AssetVersionRecord asset;
            asset.assetVersionId = "av-alias";
            asset.alias = "before";
            asset.sourceNodeId = "av-alias";
            asset.mediaObjectId = "media-av-alias";
            asset.sha256 = std::string(64, 'b');
            asset.byteSize = 1;
            store.upsertAsset(asset);
            const auto renamed = store.commitAlias("av-alias", "after", "alias-1");
            CHECK(renamed.ok);
            CHECK(store.getAsset("av-alias")->alias == "after");
            // Force a real SQLITE_FULL specifically during history persistence.
            auto fullDuringHistory = [&](auto action) {
                auto db = store.raw();
                auto sql = [&](const char* s) {
                    project::check(sqlite3_exec(db, s, nullptr, nullptr, nullptr), db, "capacity fixture");
                };
                auto revision = store.currentRevision();
                sql("CREATE TABLE qa_growth(data BLOB);"
                    "CREATE TEMP TRIGGER limited BEFORE INSERT ON main.history_stack BEGIN "
                    "INSERT INTO qa_growth VALUES(zeroblob(1048576)); END;"
                    "PRAGMA max_page_count=1;");
                bool full = false;
                try { action(); }
                catch (const project::SqliteError& e) {
                    full = e.code == SQLITE_FULL && std::string(e.what()).find("insert history") != std::string::npos;
                }
                sql("PRAGMA max_page_count=1073741823; DROP TRIGGER limited; DROP TABLE qa_growth;");
                return full && store.currentRevision() == revision;
            };
            CHECK(fullDuringHistory([&] { store.undo({}, "fail-undo"); }));
            CHECK(store.getAsset("av-alias")->alias == "after");
            const auto undone = store.undo(renamed.undoToken, "alias-undo");
            CHECK(undone.ok);
            CHECK(store.getAsset("av-alias")->alias == "before");
            CHECK(fullDuringHistory([&] { store.redo({}, "fail-redo"); }));
            CHECK(fullDuringHistory([&] { store.commitAlias("av-alias", "bad", "fail-alias"); }));
            EditBatch failed;
            failed.projectId = "alias-demo";
            failed.sequenceId = "seq-1";
            failed.expectedRevision = store.currentRevision();
            failed.requestId = "fail-edit";
            failed.operations = {SetMarker{0, "full"}};
            CHECK(fullDuringHistory([&] { store.commit(failed); }));
            CHECK(store.getAsset("av-alias")->alias == "before");
            const auto redone = store.redo(undone.undoToken, "alias-redo");
            CHECK(redone.ok);
            CHECK(store.getAsset("av-alias")->alias == "after");
            std::filesystem::remove_all(aliasDir, ec);
        }

        
        // K0: SpeedMap & Curve unit tests
        {
            // 1. Constant speed exactness (< 1e-6)
            SpeedCurve cHalf;
            cHalf.keys = {{0.0, 0.5, "linear", "linear"}};
            SpeedMap mHalf(cHalf, 10.0, 110.0);
            CHECK(!mHalf.isIdentity());
            CHECK(std::abs(mHalf.timelineAtSource(110.0) - 200.0) < 1e-6);
            CHECK(std::abs(mHalf.timelineAtSource(60.0) - 100.0) < 1e-6);
            CHECK(std::abs(mHalf.sourceAtTimeline(100.0) - 60.0) < 1e-6);
            CHECK(mHalf.roundedDuration() == 200);

            // 2. Linear ramp vs exact analytical integral: int_0^100 du / (1 + u/100) = 100 * ln(2)
            SpeedCurve cLin;
            cLin.keys = {{0.0, 1.0, "linear", "linear"}, {100.0, 2.0, "linear", "linear"}};
            applySegmentPreset(cLin, 0, "linear");
            SpeedMap mLin(cLin, 0.0, 100.0);
            const double exactLin = 100.0 * std::log(2.0);
            CHECK(std::abs(mLin.totalTimelineFrames() - exactLin) < 0.01);
            CHECK(std::abs(mLin.sourceAtTimeline(mLin.timelineAtSource(42.5)) - 42.5) < 1e-3);

            // 3. Four easing presets + hold vs 4096-point reference integral (< 0.01)
            for (const std::string preset : {"linear", "easeIn", "easeOut", "easeInOut", "hold"}) {
                SpeedCurve c;
                c.keys = {{0.0, 1.0, preset, preset}, {120.0, 0.25, "linear", "linear"}};
                applySegmentPreset(c, 0, preset);
                SpeedMap sm(c, 0.0, 120.0);
                // 4096-point midpoint reference integral
                const int N = 4096;
                double refT = 0.0;
                const double h = 120.0 / N;
                for (int i = 0; i < N; ++i) {
                    const double u = (i + 0.5) * h;
                    refT += h / evalSpeedCurveAtSource(c, u);
                }
                CHECK(std::abs(sm.totalTimelineFrames() - refT) < 0.01);
                if (preset == "hold") {
                    CHECK(std::abs(sm.totalTimelineFrames() - 120.0) < 1e-6);
                }
                // Check shape semantics at midpoint u=60
                const double vMid = evalSpeedCurveAtSource(c, 60.0);
                if (preset == "easeIn") CHECK(vMid > 0.625);   // starts slow (stays near 1.0 longer)
                if (preset == "easeOut") CHECK(vMid < 0.625);  // starts fast (drops toward 0.25 earlier)
                if (preset == "easeInOut") CHECK(std::abs(vMid - 0.625) < 1e-3);
            }

            // 4. Custom handle drag + restoreSegmentPreset preserves key positions & speeds
            SpeedCurve cRes;
            cRes.keys = {{10.0, 1.0, "easeInOut", "easeInOut"}, {90.0, 0.25, "linear", "linear"}};
            applySegmentPreset(cRes, 0, "easeInOut");
            const auto origOut = cRes.keys[0].outHandle;
            const auto origIn = cRes.keys[1].inHandle;
            cRes.keys[0].preset = "custom";
            cRes.keys[0].outHandle = {50.0, 0.3};
            cRes.keys[1].inHandle = {-10.0, -0.1};
            CHECK(restoreSegmentPreset(cRes, 0));
            CHECK(cRes.keys[0].preset == "easeInOut");
            CHECK(cRes.keys[0].source == 10.0 && cRes.keys[0].speed == 1.0);
            CHECK(cRes.keys[1].source == 90.0 && cRes.keys[1].speed == 0.25);
            CHECK(cRes.keys[0].outHandle == origOut && cRes.keys[1].inHandle == origIn);

            // 5. De Casteljau split preserves curve shape identically on both halves
            SpeedCurve cSplit;
            cSplit.keys = {{0.0, 1.0, "easeInOut", "easeInOut"}, {100.0, 0.25, "linear", "linear"}};
            applySegmentPreset(cSplit, 0, "easeInOut");
            const auto [leftC, rightC] = splitSpeedCurveAtSource(cSplit, 37.0);
            for (double u = 0.0; u <= 37.0; u += 3.7) {
                CHECK(std::abs(evalSpeedCurveAtSource(cSplit, u) - evalSpeedCurveAtSource(leftC, u)) < 1e-4);
            }
            for (double u = 37.0; u <= 100.0; u += 6.3) {
                CHECK(std::abs(evalSpeedCurveAtSource(cSplit, u) - evalSpeedCurveAtSource(rightC, u)) < 1e-4);
            }

            // 6. Keep duration mode solver & insufficient asset rejection
            const auto uEnd = SpeedMap::solveSourceEndForDuration(cHalf, 10.0, 100.0, 200.0);
            CHECK(uEnd.has_value() && std::abs(*uEnd - 60.0) < 1e-4);
            const auto uFail = SpeedMap::solveSourceEndForDuration(cHalf, 10.0, 1000.0, 200.0);
            CHECK(!uFail.has_value());

            // 7. Validation: reject 0% speed, >200%, non-monotonic
            SpeedCurve cZero;
            cZero.keys = {{0.0, 0.0, "linear", "linear"}};
            CHECK(!validateSpeedCurve(cZero).ok && validateSpeedCurve(cZero).code == "ZERO_SPEED_UNSUPPORTED");
            SpeedCurve cFast;
            cFast.keys = {{0.0, 2.5, "linear", "linear"}};
            CHECK(!validateSpeedCurve(cFast).ok && validateSpeedCurve(cFast).code == "SPEED_OUT_OF_RANGE");
            SpeedCurve cBadOrder;
            cBadOrder.keys = {{50.0, 1.0, "linear", "linear"}, {50.0, 0.5, "linear", "linear"}};
            CHECK(!validateSpeedCurve(cBadOrder).ok && validateSpeedCurve(cBadOrder).code == "NON_MONOTONIC_SPEED_KEYS");

            // 8. Slow-mo templates
            for (const std::string kind : {"middle", "start", "end"}) {
                const auto tmpl = makeSlowMoTemplate(0.0, 200.0, 0.25, kind);
                CHECK(validateSpeedCurve(tmpl).ok);
                CHECK(tmpl.keys.size() >= 3);
                SpeedMap sm(tmpl, 0.0, 200.0);
                CHECK(sm.totalTimelineFrames() > 200.0);
            }
        }

        
        // K1: Model, SetSpeedCurve, Ripple/Keep, MotionKey Bezier, Persistence, Schema v4->v5 Upgrade, Framerate Copy, Split
        {
            // 1. MotionKey Bezier presets & legacy smooth compatibility
            Transform tr;
            MotionKey mk0; mk0.frame = 0; mk0.scale = 1.0; mk0.easing = "smooth";
            MotionKey mk1; mk1.frame = 100; mk1.scale = 2.0; mk1.easing = "linear";
            tr.keys = {mk0, mk1};
            CHECK(std::abs(motionAt(tr, 50.0).scale - 1.5) < 1e-6); // legacy smoothstep at 0.5 is 0.5
            CHECK(std::abs(motionAt(tr, 25.0).scale - (1.0 + 0.25 * 0.25 * (3.0 - 0.5))) < 1e-6);
            tr.keys[0].curve = "easeIn";
            CHECK(motionAt(tr, 50.0).scale < 1.5); // starts slow
            tr.keys[0].curve = "easeOut";
            CHECK(motionAt(tr, 50.0).scale > 1.5); // starts fast
            tr.keys[0].curve = "hold";
            CHECK(std::abs(motionAt(tr, 99.0).scale - 1.0) < 1e-6);

            // 2. SetSpeedCurve ripple mode (pushes subsequent clips, linked clips, markers, captions) + shrinking leaves gap
            Sequence spSeq = demoSequence();
            auto c1 = insert("c1", "V1", 0, 100);
            c1.sourceStart = {0, {1, 24}}; c1.sourceEnd = {100, {1, 24}};
            c1.linkGroupId = "lg1";
            auto a1 = insert("a1", "A1", 0, 100);
            a1.sourceStart = {0, {1, 24}}; a1.sourceEnd = {100, {1, 24}};
            a1.linkGroupId = "lg1";
            auto c2 = insert("c2", "V1", 100, 150);
            c2.sourceStart = {0, {1, 24}}; c2.sourceEnd = {50, {1, 24}};
            spSeq = applyBatch(spSeq, {c1, a1, c2}).sequence;
            spSeq.markers = {{110, "m1"}};
            spSeq.captions = {{105, 120, "cap1"}};

            SpeedCurve slowHalf;
            slowHalf.durationMode = "ripple";
            slowHalf.keys = {{0.0, 0.5, "linear", "linear"}};
            auto slowed = applyCommand(spSeq, SetSpeedCurve{"c1", slowHalf, "ripple"}, 0);
            CHECK(slowed.ok);
            CHECK(findClip(slowed.sequence, "c1")->timeline == (HalfOpenRange{0, 200}));
            CHECK(findClip(slowed.sequence, "a1")->timeline == (HalfOpenRange{0, 200}));
            CHECK(findClip(slowed.sequence, "c2")->timeline == (HalfOpenRange{200, 250}));
            CHECK(slowed.sequence.markers[0].frame == 210);
            CHECK(slowed.sequence.captions[0].begin == 205 && slowed.sequence.captions[0].end == 220);

            // Shrinking clip leaves gap open
            SpeedCurve fast2x;
            fast2x.durationMode = "ripple";
            fast2x.keys = {{0.0, 2.0, "linear", "linear"}};
            auto sped = applyCommand(slowed.sequence, SetSpeedCurve{"c1", fast2x, "ripple"}, 0);
            CHECK(sped.ok);
            CHECK(findClip(sped.sequence, "c1")->timeline == (HalfOpenRange{0, 50}));
            CHECK(findClip(sped.sequence, "c2")->timeline == (HalfOpenRange{200, 250})); // gap preserved

            // 3. Keep mode keeps timeline length and adjusts sourceEnd
            auto kept = applyCommand(spSeq, SetSpeedCurve{"c1", slowHalf, "keep"}, 0);
            CHECK(kept.ok);
            CHECK(findClip(kept.sequence, "c1")->timeline == (HalfOpenRange{0, 100}));
            CHECK(findClip(kept.sequence, "c1")->sourceEnd.pts == 50);
            CHECK(findClip(kept.sequence, "c2")->timeline == (HalfOpenRange{100, 150}));

            // 4. SplitClip on speed-ramped clip
            SpeedCurve ramp;
            ramp.durationMode = "ripple";
            ramp.keys = {{0.0, 1.0, "easeInOut", "easeInOut"}, {100.0, 0.25, "linear", "linear"}};
            applySegmentPreset(ramp, 0, "easeInOut");
            auto ramped = applyCommand(spSeq, SetSpeedCurve{"c1", ramp, "ripple"}, 0);
            CHECK(ramped.ok);
            const int64_t midT = findClip(ramped.sequence, "c1")->timeline.duration() / 2;
            auto splitRes = applyCommand(ramped.sequence, SplitClip{"c1", midT, "c1-r"}, 0);
            CHECK(splitRes.ok);
            const auto* leftC = findClip(splitRes.sequence, "c1");
            const auto* rightC = findClip(splitRes.sequence, "c1-r");
            CHECK(leftC && rightC && leftC->speed && rightC->speed);
            CHECK(leftC->sourceEnd.pts == rightC->sourceStart.pts);

            // 5. Persistence, Undo/Redo, Schema v4->v5 upgrade & backup, Framerate copy
            const auto k1Dir = std::filesystem::temp_directory_path() / ("manduo-k1-test-" + std::to_string(std::time(nullptr)));
            std::error_code ec;
            std::filesystem::remove_all(k1Dir, ec);
            {
                auto store = project::ProjectStore::create(k1Dir, "k1-proj", "K1 Test", {25, 1});
                project::AssetVersionRecord asset;
                asset.assetVersionId = "av-k1";
                asset.alias = "clip.mp4";
                asset.durationTicks = 250;
                asset.timeBase = {1, 25};
                asset.kind = project::MediaKind::Video;
                asset.hasAudio = true;
                store.upsertAsset(asset);
                const auto seqId = store.sequenceIds().front();

                EditBatch bIns;
                bIns.projectId = "k1-proj"; bIns.sequenceId = seqId;
                bIns.expectedRevision = store.currentRevision(); bIns.requestId = "k1-ins";
                InsertClip ic; ic.trackId = "V1"; ic.clipId = "vc1"; ic.assetVersionId = "av-k1";
                ic.timeline = {0, 100}; ic.sourceStart = {0, {1, 25}}; ic.sourceEnd = {100, {1, 25}};
                bIns.operations = {ic};
                CHECK(store.commit(bIns).ok);

                // Commit speed curve + Bezier motion key
                EditBatch bSpd;
                bSpd.projectId = "k1-proj"; bSpd.sequenceId = seqId;
                bSpd.expectedRevision = store.currentRevision(); bSpd.requestId = "k1-spd";
                SpeedCurve sc = makeSlowMoTemplate(0.0, 100.0, 0.25, "middle");
                Transform tr2;
                MotionKey kA; kA.frame = 0; kA.scale = 1.0; kA.curve = "easeInOut"; kA.lastPreset = "easeInOut";
                computePresetHandles(50.0, 1.0, "easeInOut", kA.outHandle, kA.inHandle);
                MotionKey kB; kB.frame = 50; kB.scale = 1.5; kB.curve = "linear"; kB.lastPreset = "linear";
                kB.inHandle = {-50.0 / 3.0, 0.0};
                tr2.keys = {kA, kB};
                bSpd.operations = {SetSpeedCurve{"vc1", sc, "ripple"}, SetTransform{"vc1", tr2}};
                const auto cr = store.commit(bSpd);
                CHECK(cr.ok);

                // Keep mode exceeding asset duration must be rejected by validateEdits
                EditBatch bKeepFail;
                bKeepFail.projectId = "k1-proj"; bKeepFail.sequenceId = seqId;
                bKeepFail.expectedRevision = store.currentRevision(); bKeepFail.requestId = "k1-keep-fail";
                SpeedCurve fastKeep;
                fastKeep.durationMode = "keep";
                fastKeep.keys = {{0.0, 2.0, "linear", "linear"}};
                bKeepFail.operations = {SetSpeedCurve{"vc1", fastKeep, "keep"}};
                // Clip is currently >170 frames long; at 2.0x speed it needs >340 source frames > 250 asset limit!
                CHECK(!store.commit(bKeepFail).ok);

                // Framerate copy 25 -> 30 scales speed key sources & handles
                const auto rated = store.previewRate({30, 1});
                const auto* rc = findClip(rated, "vc1");
                CHECK(rc && rc->speed && rc->speed->keys.size() == sc.keys.size());
                CHECK(std::abs(rc->speed->keys[0].source - sc.keys[0].source * 1.2) < 1e-6);

                // Undo & Redo
                const auto uRes = store.undo(cr.undoToken, "k1-undo");
                CHECK(uRes.ok);
                CHECK(!findClip(store.loadSequence(seqId), "vc1")->speed.has_value());
                const auto rRes = store.redo(uRes.undoToken, "k1-redo");
                CHECK(rRes.ok);
                CHECK(findClip(store.loadSequence(seqId), "vc1")->speed.has_value());
            }
            // Reopen and verify persistence
            {
                auto reopened = project::ProjectStore::open(k1Dir);
                const auto seqId = reopened.sequenceIds().front();
                const auto loaded = reopened.loadSequence(seqId);
                const auto* lc = findClip(loaded, "vc1");
                CHECK(lc && lc->speed && lc->speed->keys.size() == 4);
                CHECK(lc->transform.keys.size() == 2 && lc->transform.keys[0].curve == "easeInOut");
            }
            // Simulate schema v4 project -> reopen creates a backup before migrating to the current schema
            {
                sqlite3* raw = nullptr;
                CHECK(sqlite3_open((k1Dir / "project.manduo").string().c_str(), &raw) == SQLITE_OK);
                CHECK(sqlite3_exec(raw, "UPDATE project SET schema_version=4; UPDATE schema_version SET version=4; DROP TABLE clip_speed;", nullptr, nullptr, nullptr) == SQLITE_OK);
                sqlite3_close(raw);

                auto migrated = project::ProjectStore::open(k1Dir);
                bool foundBackup = false;
                for (const auto& entry : std::filesystem::directory_iterator(k1Dir)) {
                    if (entry.path().filename().string().rfind("pre-v" + std::to_string(project::kSchemaVersion) + "-", 0) == 0) foundBackup = true;
                }
                CHECK(foundBackup);
            }
            // Simulate a future schema -> open must refuse
            {
                sqlite3* raw = nullptr;
                CHECK(sqlite3_open((k1Dir / "project.manduo").string().c_str(), &raw) == SQLITE_OK);
                const auto future = std::to_string(project::kSchemaVersion + 1);
                const auto upgrade = "UPDATE project SET schema_version=" + future +
                                     "; UPDATE schema_version SET version=" + future + ";";
                CHECK(sqlite3_exec(raw, upgrade.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
                sqlite3_close(raw);

                bool refusedFuture = false;
                try { (void)project::ProjectStore::open(k1Dir); }
                catch (const std::exception& e) {
                    refusedFuture = std::string(e.what()).find("unsupported schema_version") != std::string::npos;
                }
                CHECK(refusedFuture);
            }
            std::filesystem::remove_all(k1Dir, ec);
        }

        // D2 + D4 #3 + D4 #4 unit tests
        {
            // D2: 0% hold segment validation & SpeedMap mapping
            SpeedCurve badNeg;
            badNeg.keys = {{0.0, -0.5, "linear", "linear", {}, {}, 0.0}};
            CHECK(!validateSpeedCurve(badNeg).ok);

            SpeedCurve badZeroNoDur;
            badZeroNoDur.keys = {{0.0, 1.0, "linear", "linear", {}, {}, 0.0},
                                 {50.0, 0.0, "linear", "linear", {}, {}, 0.0}};
            CHECK(!validateSpeedCurve(badZeroNoDur).ok && validateSpeedCurve(badZeroNoDur).code == "ZERO_SPEED_UNSUPPORTED");

            SpeedCurve validHold;
            validHold.preservePitch = true;
            validHold.keys = {{0.0, 1.0, "linear", "linear", {}, {}, 0.0},
                              {50.0, 0.0, "linear", "linear", {}, {}, 25.0},
                              {100.0, 1.0, "linear", "linear", {}, {}, 0.0}};
            CHECK(validateSpeedCurve(validHold).ok);

            SpeedMap holdMap(validHold, 0.0, 100.0);
            CHECK(std::abs(holdMap.totalTimelineFrames() - 125.0) < 1e-6);
            CHECK(holdMap.roundedDuration() == 125);
            CHECK(!holdMap.isHoldAtTimeline(25.0));
            CHECK(holdMap.isHoldAtTimeline(50.5));
            CHECK(holdMap.isHoldAtTimeline(62.0));
            CHECK(holdMap.isHoldAtTimeline(74.5));
            CHECK(!holdMap.isHoldAtTimeline(75.5));
            CHECK(std::abs(holdMap.speedAtTimeline(62.0) - 0.0) < 1e-9);
            CHECK(std::abs(holdMap.sourceAtTimeline(50.0) - 50.0) < 1e-6);
            CHECK(std::abs(holdMap.sourceAtTimeline(62.5) - 50.0) < 1e-6);
            CHECK(std::abs(holdMap.sourceAtTimeline(75.0) - 50.0) < 1e-6);
            CHECK(std::abs(holdMap.sourceAtTimeline(100.0) - 75.0) < 1e-6);
            CHECK(std::abs(holdMap.sourceAtTimeline(125.0) - 100.0) < 1e-6);

            // D4 #3: Independent per-property MotionKey curves + legacy fallback
            Transform trIndep;
            MotionKey mk0;
            mk0.frame = 0; mk0.scale = 1.0; mk0.x = 0.0; mk0.opacity = 0.0;
            mk0.curve = "linear"; // legacy fallback
            mk0.propCurves["scale"] = {"hold", "hold", {}, {}};
            mk0.propCurves["opacity"] = {"easeIn", "easeIn", {}, {}};
            MotionKey mk1;
            mk1.frame = 100; mk1.scale = 2.0; mk1.x = 100.0; mk1.opacity = 1.0;
            trIndep.keys = {mk0, mk1};
            const auto midIndep = motionAt(trIndep, 50.0);
            CHECK(std::abs(midIndep.scale - 1.0) < 1e-6);        // scale uses hold -> stays 1.0
            CHECK(std::abs(midIndep.x - 50.0) < 1e-6);           // position falls back to linear -> 50.0
            CHECK(midIndep.opacity > 0.05 && midIndep.opacity < 0.45); // opacity uses easeIn -> < 0.5 at mid

            // Legacy MotionKey without propCurves still evaluates identically
            Transform trLegacy;
            MotionKey lk0; lk0.frame = 0; lk0.scale = 1.0; lk0.x = 0.0; lk0.easing = "smooth";
            MotionKey lk1; lk1.frame = 100; lk1.scale = 2.0; lk1.x = 100.0;
            trLegacy.keys = {lk0, lk1};
            const auto midLegacy = motionAt(trLegacy, 50.0);
            CHECK(std::abs(midLegacy.scale - 1.5) < 1e-6 && std::abs(midLegacy.x - 50.0) < 1e-6);

            // D4 #4: Ripple markers & captions follow + undo/redo + locked track protection
            const auto d4Dir = std::filesystem::temp_directory_path() / "manduo_d4_test";
            std::error_code d4Ec;
            std::filesystem::remove_all(d4Dir, d4Ec);
            {
                auto st = project::ProjectStore::create(d4Dir, "d4-proj", "D4 Test", Rational{25, 1});
                project::AssetVersionRecord asset;
                asset.assetVersionId = "av1";
                asset.alias = "av1.mp4";
                asset.durationTicks = 250;
                asset.timeBase = {1, 25};
                asset.kind = project::MediaKind::Video;
                asset.hasAudio = true;
                st.upsertAsset(asset);
                const auto seqId = st.sequenceIds().front();
                EditBatch bInit{"d4-proj", seqId, st.currentRevision(), "d4-init", std::nullopt, {
                    InsertClip{"V1", "c1", "av1", {0, 100}, {0, {1, 25}}, {100, {1, 25}}},
                    InsertClip{"V1", "c2", "av1", {100, 200}, {0, {1, 25}}, {100, {1, 25}}},
                    SetCaptions{{{10, 40, "early"}, {110, 150, "late"}}},
                    SetMarker{120, "m-late"}
                }};
                auto rInit = st.commit(bInit);
                CHECK(rInit.ok);

                // Speed ramp ripple pushes c2, late caption, late marker by +25 (via 0% hold segment!)
                EditBatch bHold{"d4-proj", seqId, rInit.newRevision, "d4-hold", std::nullopt, {
                    SetSpeedCurve{"c1", validHold, "ripple"},
                    SetTransform{"c1", trIndep}
                }};
                auto rHold = st.commit(bHold);
                CHECK(rHold.ok);
                auto sAfterHold = st.loadSequence(seqId);
                CHECK(sAfterHold.markers.size() == 1 && sAfterHold.markers[0].frame == 145);
                CHECK(sAfterHold.captions.size() == 2 && sAfterHold.captions[0].begin == 10 && sAfterHold.captions[1].begin == 135 && sAfterHold.captions[1].end == 175);
                // Verify propCurves survived SQLite persistence
                const auto* vc1 = findClip(sAfterHold, "c1");
                CHECK(vc1 && vc1->transform.keys.size() == 2 && vc1->transform.keys[0].propCurves.count("scale") == 1);

                // Undo must restore markers, captions, and clips identically
                auto rUndo = st.undo(rHold.undoToken, "d4-undo");
                CHECK(rUndo.ok);
                auto sUndone = st.loadSequence(seqId);
                CHECK(sUndone.markers.size() == 1 && sUndone.markers[0].frame == 120);
                CHECK(sUndone.captions[1].begin == 110 && sUndone.captions[1].end == 150);

                // Redo must re-apply identically
                auto rRedo = st.redo(rHold.undoToken, "d4-redo");
                CHECK(rRedo.ok);
                auto sRedone = st.loadSequence(seqId);
                CHECK(sRedone.markers[0].frame == 145 && sRedone.captions[1].begin == 135);

                // RippleDeleteClip on c1 (duration 125) pulls late marker & caption left by -125
                EditBatch bRipDel{"d4-proj", seqId, rRedo.newRevision, "d4-ripdel", std::nullopt, {
                    RippleDeleteClip{"c1"}
                }};
                auto rRipDel = st.commit(bRipDel);
                CHECK(rRipDel.ok);
                auto sAfterDel = st.loadSequence(seqId);
                CHECK(sAfterDel.markers[0].frame == 20);
                CHECK(sAfterDel.captions.size()==1 && sAfterDel.captions.front().text=="late" &&
                      sAfterDel.captions.front().begin==10 && sAfterDel.captions.front().end==50 &&
                      sAfterDel.captions.front().id==sRedone.captions[1].id);

                // Undo RippleDeleteClip restores markers & captions
                auto rUndoDel = st.undo(rRipDel.undoToken, "d4-undo-del");
                CHECK(rUndoDel.ok);
                auto sRestored = st.loadSequence(seqId);
                CHECK(sRestored.markers[0].frame == 145 && sRestored.captions[1].begin == 135);
            }
            std::filesystem::remove_all(d4Dir, d4Ec);
        }

    
    // PLAN-20261225 P1: §3.1 cumulative boundary, canonical metadataDigest, layered intent/editorNotes, episode_context pagination
    {
        // 1. 24 x 0.5s (12 ticks @ 1/24) at 25 fps -> 300 frames (alternating 13/12), at 30 fps -> 360 frames
        std::vector<std::pair<int64_t, Rational>> segs(24, {12, Rational{1, 24}});
        const auto len25 = cumulativeSegmentFrames(segs, Rational{25, 1});
        CHECK(len25.size() == 24);
        int64_t sum25 = 0;
        for (size_t i = 0; i < len25.size(); ++i) {
            CHECK(len25[i] == (i % 2 == 0 ? 13 : 12));
            sum25 += len25[i];
        }
        CHECK(sum25 == 300);
        const auto len30 = cumulativeSegmentFrames(segs, Rational{30, 1});
        int64_t sum30 = 0;
        for (auto v : len30) sum30 += v;
        CHECK(sum30 == 360);

        bool threwZero = false;
        try {
            cumulativeSegmentFrames({{1, Rational{1, 1000}}}, Rational{25, 1});
        } catch (const std::invalid_argument&) {
            threwZero = true;
        }
        CHECK(threwZero);

        // 2. RoughCutPlanner::planDecisions cumulative 24 x 0.5s @ 25 fps == 300
        nlohmann::json decs = nlohmann::json::array();
        for (int i = 0; i < 24; ++i) {
            decs.push_back({
                {"decisionId", "d-" + std::to_string(i)},
                {"order", i},
                {"assetVersionId", "av-1"},
                {"sourceInPts", 0},
                {"sourceOutPts", 12},
                {"timeBase", {{"num", 1}, {"den", 24}}}
            });
        }
        const auto planned = application::RoughCutPlanner::planDecisions(
            {{"decisions", decs}}, "p-rc", "seq-1", 0, "req-rc", "v1", Rational{25, 1}, {}, true);
        CHECK(planned.value("ok", false));
        CHECK(planned.value("timelineEnd", int64_t{0}) == 300);

        // 3. Default ProjectStore::create rate is 25/1; layered intent, editor notes lock, episode_context pagination
        const auto p1Dir = std::filesystem::temp_directory_path() / "manduo-p1-metadata-test";
        std::filesystem::remove_all(p1Dir);
        {
        auto st = project::ProjectStore::create(p1Dir, "p1-meta", "P1 Meta");
        CHECK(st.frameRateNum() == 25 && st.frameRateDen() == 1);

        project::EpisodeContextRecord ctx;
        ctx.sourceProjectId = "p1-meta";
        ctx.canvasKind = "segment";
        ctx.canvasId = "ws-1";
        ctx.episodeId = "ep-1";
        ctx.storyId = "story-1";
        ctx.storyName = "寻迹渔阳";
        ctx.episodeTitle = "第一集";
        ctx.episodeOrder = 1;
        ctx.episodeScript = "第一行：渡船靠岸。\n第二行：那是父亲的笔迹。\n";
        ctx.metadataDigest = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
        const auto cid = st.upsertEpisodeContext(ctx);
        CHECK(!cid.empty());

        const auto pList = st.readEpisodeContextSection("-", "list");
        CHECK(pList.value("ok", false) && pList["items"].size() == 1);
        const auto pSum = st.readEpisodeContextSection(cid, "summary");
        CHECK(pSum.value("ok", false) && pSum["summary"]["storyName"] == "寻迹渔阳");

        std::string reassembled;
        std::string cursor;
        int pages = 0;
        do {
            const auto pg = st.readEpisodeContextSection(cid, "script", cursor, 256);
            CHECK(pg.value("ok", false));
            reassembled += pg["text"].get<std::string>();
            cursor = pg["nextCursor"].is_string() ? pg["nextCursor"].get<std::string>() : "";
            ++pages;
        } while (!cursor.empty() && pages < 20);
        CHECK(reassembled == *ctx.episodeScript);

        project::AssetVersionRecord av;
        av.assetVersionId = "av-v1";
        av.alias = "渡船靠岸";
        av.isCurrent = true;
        av.contextId = cid;
        av.kind = project::MediaKind::Video;
        av.durationTicks = 24;
        av.timeBase = Rational{1, 24};
        av.intentContextJson = nlohmann::json{{"scene", "渡口"}, {"synopsis", "主角登岸"}, {"dialogueNotes", "那是父亲的笔迹。"}};
        av.generationRecordJson = nlohmann::json{{"taskId", "t-1"}, {"prompt", "晨雾渡口，电影感"}, {"evidenceSource", "verified_task"}};
        st.upsertAsset(av);

        const auto ed1 = st.updateAssetEditorNotes("av-v1", 0, "剪辑备注：保留 2 秒停顿", "editor-a");
        CHECK(ed1.ok && ed1.changed && ed1.revision == 1);
        const auto edConflict = st.updateAssetEditorNotes("av-v1", 0, "冲突写入", "editor-b");
        CHECK(!edConflict.ok && edConflict.conflict && edConflict.revision == 1);

        av.intentContextJson = nlohmann::json{{"scene", "渡口"}, {"synopsis", "主角登岸并拾起信件"}, {"dialogueNotes", "那是父亲的笔迹。"}};
        st.upsertAsset(av);
        const auto detail = st.getAssetDetail("av-v1", false);
        CHECK(detail.value("ok", false));
        CHECK(detail["intentContext"]["revision"] == 2);
        CHECK(detail["intentContext"]["synopsis"] == "主角登岸并拾起信件");
        CHECK(detail["editor"]["revision"] == 1);
        CHECK(detail["editor"]["editorNotes"] == "剪辑备注：保留 2 秒停顿");
        CHECK(detail["generationRecord"]["evidenceSource"] == "verified_task");

        bool threwConflict = false;
        try {
            av.generationRecordJson = nlohmann::json{{"taskId", "t-other"}, {"prompt", "完全不同"}, {"evidenceSource", "verified_task"}};
            st.upsertAsset(av);
        } catch (const std::exception& e) {
            threwConflict = std::string(e.what()).find("generation_conflict") != std::string::npos;
        }
        CHECK(threwConflict);

        const auto vecPath = std::filesystem::path("D:/00Dev/bgxiong-manduo/tests/fixtures/canvas/metadata-digest-vectors.json");
        if (std::filesystem::exists(vecPath)) {
            std::ifstream vf(vecPath);
            const auto vdoc = nlohmann::json::parse(vf);
            for (const auto& v : vdoc["vectors"]) {
                CHECK(project::canonicalJsonString(v["payload"]) == v["canonicalJson"].get<std::string>());
                CHECK(project::computeMetadataDigest(v["payload"]) == v["sha256"].get<std::string>());
            }
        }
        }
        std::filesystem::remove_all(p1Dir);
    }

    // Timeline range notes: domain commands, sorting, validation, SQLite persistence,
    // metadata-only commit, undo/redo, sequence new/copy/delete, RateMap, EditRevert, portable package.
    {
        auto seq = demoSequence();
        // Empty text allowed; sorting by (begin, end, id); overlap allowed; same start allowed.
        auto r1 = applyBatch(seq, {
            AddNote{"n2", 50, 100, ""},
            AddNote{"n1", 50, 80, "先看"},
            AddNote{"n3", 10, 40, "第一段\n第二行"},
            AddNote{"n0", 50, 80, "同区间"}
        });
        CHECK(r1.ok);
        CHECK(r1.sequence.notes.size() == 4);
        CHECK(r1.sequence.notes[0].id == "n3");
        CHECK(r1.sequence.notes[1].id == "n0");
        CHECK(r1.sequence.notes[2].id == "n1");
        CHECK(r1.sequence.notes[3].id == "n2");
        // Duplicate ID rejected.
        CHECK(!applyCommand(r1.sequence, AddNote{"n1", 0, 10, ""}, 0).ok);
        // Invalid range rejected (0 length, negative, > INT32_MAX).
        CHECK(!applyCommand(r1.sequence, AddNote{"nx", 10, 10, ""}, 0).ok);
        CHECK(!applyCommand(r1.sequence, AddNote{"ny", -1, 10, ""}, 0).ok);
        CHECK(!applyCommand(r1.sequence, AddNote{"nz", 10, 2147483648LL, ""}, 0).ok);
        // Update range re-sorts while keeping ID.
        auto r2 = applyCommand(r1.sequence, SetNoteRange{"n2", 5, 25}, 0);
        CHECK(r2.ok && r2.sequence.notes[0].id == "n2");
        // Clearing text sets "" and never deletes.
        auto r3 = applyCommand(r2.sequence, SetNoteText{"n3", ""}, 0);
        CHECK(r3.ok && r3.sequence.notes.size() == 4);
        CHECK(std::find_if(r3.sequence.notes.begin(), r3.sequence.notes.end(),
                           [](const TimelineNote& n){ return n.id == "n3"; })->text.empty());
        // Duplicate setNoteText in same batch rejected.
        CHECK(!applyBatch(r3.sequence, {SetNoteText{"n1", "a"}, SetNoteText{"n1", "b"}}).ok);
        // Delete removes only target.
        auto r4 = applyCommand(r3.sequence, DeleteNote{"n0"}, 0);
        CHECK(r4.ok && r4.sequence.notes.size() == 3);
        CHECK(!applyCommand(r4.sequence, DeleteNote{"n0"}, 0).ok);
        // JsonCodec strict validation: missing/null text & extra keys rejected.
        bool rejected = false;
        try { (void)commandFromJson(nlohmann::json{{"op","setNoteText"},{"id","n1"}}); } catch (...) { rejected = true; }
        CHECK(rejected);
        rejected = false;
        try { (void)commandFromJson(nlohmann::json{{"op","setNoteText"},{"id","n1"},{"text",nullptr}}); } catch (...) { rejected = true; }
        CHECK(rejected);
        rejected = false;
        try { (void)commandFromJson(nlohmann::json{{"op","setNoteText"},{"id","n1"},{"text","ok"},{"begin",0}}); } catch (...) { rejected = true; }
        CHECK(rejected);
        // Old snapshot without notes field loads empty.
        auto snap = toJson(demoSequence());
        snap.erase("notes");
        CHECK(sequenceFromJson(snap).notes.empty());
        // Corrupt note entry rejected.
        auto corrupt = toJson(demoSequence());
        corrupt["notes"] = nlohmann::json::array({{{"id","bad"},{"begin",20},{"end",10},{"text",""}}});
        rejected = false;
        try { (void)sequenceFromJson(corrupt); } catch (...) { rejected = true; }
        CHECK(rejected);
        // RateMap conversion (24 -> 25 and 25 -> 30000/1001, plus 1-frame floor).
        auto rateSeq = r1.sequence;
        rateSeq.notes.push_back({"tiny", 100, 101, "1f"});
        convertRate(rateSeq, Rational{25, 1});
        CHECK(rateSeq.notes.size() == 5);
        for (const auto& n : rateSeq.notes) CHECK(validNoteRange(n.begin, n.end));
        convertRate(rateSeq, Rational{30000, 1001});
        CHECK(rateSeq.notes.size() == 5);
        for (const auto& n : rateSeq.notes) CHECK(validNoteRange(n.begin, n.end));
        // ProjectStore persistence, undo/redo, reopen, sequence new/copy/delete.
        const auto noteDir = std::filesystem::temp_directory_path() / "manduo-domain-notes-test";
        std::filesystem::remove_all(noteDir);
        {
            auto st = project::ProjectStore::create(noteDir, "notes-proj", "Notes", Rational{25, 1}, 640, 360);
            auto c1 = st.commit({"notes-proj", "seq-1", 0, "req-n1", std::nullopt,
                {AddNote{"na", 100, 175, ""}, AddNote{"nb", 200, 225, "保留环境声"}}});
            CHECK(c1.ok);
            CHECK(st.loadSequence("seq-1").notes.size() == 2);
            auto c2 = st.commit({"notes-proj", "seq-1", c1.newRevision, "req-n2", std::nullopt,
                {SetNoteText{"na", "改为远景"}, SetNoteText{"nb", ""}}});
            CHECK(c2.ok);
            auto afterText = st.loadSequence("seq-1").notes;
            CHECK(afterText[0].text == "改为远景" && afterText[1].text.empty());
            // Undo restores both text changes atomically.
            auto u1 = st.undo(c2.undoToken, "undo-n2");
            CHECK(u1.ok);
            auto restored = st.loadSequence("seq-1").notes;
            CHECK(restored[0].text.empty() && restored[1].text == "保留环境声");
            auto re1 = st.redo(c2.undoToken, "redo-n2");
            CHECK(re1.ok);
            // Copy reissues IDs and preserves content; new starts empty.
            auto cp = st.manageSequence({{"action","copy"},{"sequenceId","seq-1"},{"expectedRevision",re1.newRevision},{"requestId","copy-1"},{"name","Copy"}});
            CHECK(cp.value("ok", false));
            const auto copyId = cp.at("sequenceId").get<Id>();
            const auto copyNotes = st.loadSequence(copyId).notes;
            CHECK(copyNotes.size() == 2 && copyNotes[0].id != "na" && copyNotes[0].text == "改为远景");
            auto nw = st.manageSequence({{"action","new"},{"sequenceId","seq-1"},{"expectedRevision",cp.at("revision")},{"requestId","new-1"},{"name","Empty"}});
            CHECK(nw.value("ok", false));
            const auto newId = nw.at("sequenceId").get<Id>();
            CHECK(st.loadSequence(newId).notes.empty());
            // List exposes noteCount.
            auto listed = st.manageSequence({{"action","list"}});
            CHECK(listed["sequences"].size() == 3);
            // Delete sequence with notes reports deletedNoteCount and undo restores notes.
            auto del = st.manageSequence({{"action","delete"},{"sequenceId","seq-1"},{"childId",copyId},{"expectedRevision",nw.at("revision")},{"requestId","del-1"}});
            CHECK(del.value("ok", false) && del.value("deletedNoteCount", 0) == 2);
            CHECK(st.undo(del.at("undoToken").get<Id>(), "undo-del").ok);
            CHECK(st.loadSequence(copyId).notes.size() == 2);
            // Ripple delete does not remove notes.
            st.upsertAsset({"av-note-test", std::nullopt, "shot", true, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                            std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, 640, 360, {1, 25}, 100});
            const auto curRev = st.currentRevision();
            auto ins = st.commit({"notes-proj", "seq-1", curRev, "req-ins", std::nullopt,
                {InsertClip{"V1", "vc1", "av-note-test", {0, 50}, {0, {1, 25}}, {50, {1, 25}}},
                 InsertClip{"V1", "vc2", "av-note-test", {50, 100}, {0, {1, 25}}, {50, {1, 25}}}}});
            CHECK(ins.ok);
            auto rip = st.commit({"notes-proj", "seq-1", ins.newRevision, "req-rip", std::nullopt, {RippleDeleteClip{"vc1"}}});
            CHECK(rip.ok);
            CHECK(st.loadSequence("seq-1").notes.size() == 2);
            CHECK(st.loadSequence("seq-1").notes[0].begin == 100);
        }
        // Reopen DB and verify notes persisted cleanly.
        {
            auto reopened = project::ProjectStore::open(noteDir);
            auto notes = reopened.loadSequence("seq-1").notes;
            CHECK(notes.size() == 2 && notes[0].id == "na" && notes[0].text == "改为远景" && notes[1].text.empty());
        }
        std::filesystem::remove_all(noteDir);
    }

    std::cout << "PASS: domain split fixture, collision, lock, ripple, 23.976, idempotent commit, reopen, music budget gate, add-track, unlink, alias undo, timeline notes\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "EXCEPTION: " << ex.what() << "\n";
        return 2;
    }
}
