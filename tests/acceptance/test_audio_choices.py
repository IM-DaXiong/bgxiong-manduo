"""Offline transport fixture plus real Manduo CLI/MCP, SQLite, media probing and edit commands."""
from __future__ import annotations
import program_client as pc
import base64, hashlib, io, json, math, os, sqlite3, struct, subprocess, sys, tempfile, time, wave
from contextlib import closing
from pathlib import Path

def digest(data):
    return hashlib.sha256(data).hexdigest()

def fixtures(root):
    answers = {}
    def audio(task, pitch, output=None):
        buf=io.BytesIO()
        with wave.open(buf,"wb") as f:
            f.setparams((1,2,16000,0,"NONE",""))
            f.writeframes(b"".join(struct.pack("<h",round(3000*math.sin(2*math.pi*pitch*i/16000))) for i in range(8000)))
        data=buf.getvalue()
        sha=digest(data)
        ref=dict(taskId=task,sha256=sha)
        if output:
            ref["outputId"]=output
        def resource(b, d):
            return dict(structuredContent=dict(ok=True,data=d),content=[dict(type="resource",resource=dict(
                mimeType="audio/wav",uri="fixture://audio/"+sha,blob=base64.b64encode(b).decode("ascii")))])
        for i in (0,1):
            start=i*(len(data)//2)
            chunk=data[start:start+len(data)//2]
            d=dict(ref,mime="audio/wav",bytes=len(data),byteRange=dict(start=start,endExclusive=start+len(chunk)),
                   nextCursor="page2" if i==0 else None,chunkSha256=digest(chunk))
            answers[("music" if output else "speech")+".audio.read:"+sha+(":page2" if i else "")]=resource(chunk,d)
        measurement=dict(sha256=sha,source=ref,startMs=0,endMs=500,durationMs=500,analysis={"fixture":True})
        answers["audio.candidate.inspect:"+sha]=dict(ok=True,data=measurement)
        answers["audio.candidate.review:"+sha]=resource(data,dict(measurement,evidenceRef="receipt-"+sha,
            previewBytes=len(data),previewSha256=sha,reviewState="awaitingListener"))
        return ref
    a=audio("score",330,"A")
    b=audio("score",550,"B")
    c=audio("voice",220)
    answers.update({
        "rules":dict(rules=[dict(ruleId="audioCandidates")],rulesRevision="1",materialDigest="test"),
        "music.preflight":dict(ok=True,data=dict(ready=True)),
        "speech.preflight":dict(ok=True,data=dict(ready=True)),
        "generation.quote":dict(ok=True,data=dict(billingClass="localFree",estimatedTotal=0)),
        "audio.change.prepare":dict(ok=True,data=dict(changeSetId="cs")),
        "change.apply":dict(ok=True,data=dict(receipt=dict(resultByActionId=dict(music=dict(jobId="score"))))),
        "change.status":dict(ok=True,data=dict(status="preparing")),
        "generation.submit":dict(ok=True,data=dict(aiTaskId="voice")),
        "task.get:score":dict(ok=True,data=dict(taskId="score",status="succeeded",aiTask=dict(kind="adapter_audio_operation"),
            musicResult=dict(outputs=[a,b],primaryOutputId="A"))),
        "task.get:voice":dict(ok=True,data=dict(taskId="voice",status="succeeded",aiTask=dict(kind="tts_studio_synthesis_local"),
            audioResult=c)),
    })
    (root/"answers.json").write_text(json.dumps(answers),encoding="utf8")
    return a,b,c

def test_pair(build,root):
    cli=build/"manduo-cli.exe"
    mcp=build/"manduo-mcp.exe"
    fixture=build/"manduo-audio-fixture.exe"
    assert fixture.is_file(), "Build manduo-audio-fixture first"
    a,b,c=fixtures(root)
    env=dict(os.environ,BGXIONG_CREATOR_CLI=str(fixture),BGXIONG_CREATOR_DATA_ROOT=str(root))
    project=root/"project"
    def execute(*cmd,data=None,ok=True):
        p=subprocess.run([str(cli),*map(str,cmd)],env=env,capture_output=True,
                         input=json.dumps(data).encode(),timeout=45)
        r=json.loads(p.stdout)
        assert (p.returncode==0)==ok and r["ok"]==ok,(cmd,p.returncode,str(r)[:500])
        return r
    execute("create",project,"film","Test","30000","1001","640","360")
    db=project/"project.manduo"
    with closing(sqlite3.connect(db)) as con:
        con.execute("insert into sequence select 'seq-2','second',frame_rate_num,frame_rate_den,width,height,audio_sample_rate,audio_channels,color_space from sequence where sequence_id='seq-1'")
        con.commit()
    seq="seq-2"
    rid=pc.cli(cli, 'manduo_run_start', project, data=dict(sequenceId=seq,skillId="a",skillDigest="d",skillVersion="1"), env=env)["run"]["runId"]
    bind=dict(name="manduo_run_status",arguments=dict(runId=rid,bind=True))
    def step(kind,action,**kw):
        return dict(name="manduo_"+kind,arguments=dict(action=action,runId=rid,sequenceId=seq,cueId="cue",attemptId="1",**kw))
    def batch(*items,ok=True):
        media=[]
        out=pc.cli_many(cli,project,*pc.sequence([bind,*items]),env=env,ok=ok,media=media)
        if media:
            assert ok and len(items)==len(media)==1 and media[0]["type"]=="resource"
            out[1]["resource"]=media[0]["resource"]
        return out[1:] if ok else [out]
    music=step("music","generate",requestKey="mk",params=dict(input=dict(prompt="fixture"),selection={},sources=[]))
    speech=step("speech","generate",requestKey="sk",params=dict(kind="tts",input=dict(target=dict(kind="artifact")),billingClass="localFree"))
    created=batch(music,speech,music)
    assert created[0]["data"]["taskId"]=="score" and created[1]["data"]["taskId"]=="voice" and created[2]["replayed"]
    bad=step("music","generate",requestKey="mk",params=dict(input=dict(prompt="changed"),selection={},sources=[]))
    assert batch(bad,ok=False)[-1]["code"]=="request_payload_conflict"
    reports=batch(step("music","status"),step("speech","status"))
    assert len(reports[0]["data"]["musicResult"]["outputs"])==2
    mc=reports[0]["choiceRevision"]
    sc=reports[1]["choiceRevision"]
    def review(ref):
        return dict(ref,reason="deterministic transport fixture only",heardRangesMs=[dict(startMs=0,endMs=500,
                    evidenceRef="receipt-"+ref["sha256"])])
    def choose(kind,ref,rev,options):
        return step(kind,"select",**ref,choiceRevision=rev,reviews=[review(x) for x in options])
    choose_b=choose("music",b,mc,[a,b])
    assert batch(choose_b,ok=False)[-1]["code"]=="awaitingChoice"
    for kind,ref in [("music",a),("music",b),("speech",c)]:
        delivered=batch(step(kind,"review",**ref))[0]
        assert digest(base64.b64decode(delivered["resource"]["blob"]))==ref["sha256"]
    # An excerpt has offset 0 and no next page. Neither is evidence that it
    # covered the entire original. Test the short narrations and music alike.
    saved=(root/"answers.json").read_text(encoding="utf8")
    answers=json.loads(saved)
    def window(kind,ref,token,start,end,offset,*,total=500,more=False,params=None):
        key="audio.candidate.review:"+ref["sha256"]
        original=json.loads(saved)[key]
        if params and "cursor" in params:key+=":"+params["cursor"]
        row=json.loads(json.dumps(original))
        answers[key]=row
        blob=base64.b64decode(original["content"][0]["resource"]["blob"])
        buf=io.BytesIO()
        with wave.open(buf,"wb") as f:
            f.setparams((1,2,16000,0,"NONE",""))
            f.writeframes(blob[44+start*32:44+end*32])
        preview=buf.getvalue()
        row["content"][0]["resource"]["blob"]=base64.b64encode(preview).decode()
        row["structuredContent"]["data"].update(startMs=start,endMs=end,durationMs=total,evidenceRef=token,
            previewSha256=digest(preview),previewBytes=len(preview),nextCursor="next" if more else None,
            coverage=dict(offsetMs=offset,windowMs=end-start))
        (root/"answers.json").write_text(json.dumps(answers),encoding="utf8")
        delivery=batch(step(kind,"review",**ref,params=params or {}))[0]
        assert delivery["data"]["evidenceRef"]==token
        return dict(startMs=start,endMs=end,evidenceRef=token)
    def reviews_with(ranges):
        return step("music","select",**b,choiceRevision=mc,reviews=[dict(review(a),heardRangesMs=ranges),review(b)])
    excerpt=window("music",a,"excerpt",1,100,0,params=dict(startMs=1,endMs=100))
    assert batch(reviews_with([excerpt]),ok=False)[-1]["code"]=="awaitingChoice"
    short=window("speech",c,"prefix",0,100,0,params=dict(endMs=100))
    bad_voice=step("speech","select",**c,choiceRevision=sc,reviews=[dict(review(c),heardRangesMs=[short])])
    assert batch(bad_voice,ok=False)[-1]["code"]=="awaitingChoice"
    head=window("music",a,"head",0,250,0,more=True)
    tail=window("music",a,"tail",250,500,250,params=dict(cursor="next"))
    for invalid in ([head],[tail],[tail,head],[head,head,tail],
                    [head,window("music",a,"drift",250,500,250,total=501)],
                    [head,window("music",a,"gap",251,500,250)],
                    [head,window("music",a,"series",250,500,250,params=dict(brief="changed"))]):
        assert batch(reviews_with(invalid),ok=False)[-1]["code"]=="awaitingChoice"
    choose_b=reviews_with([head,tail])
    (root/"answers.json").write_text(saved,encoding="utf8")
    mixed=batch(step("music","mix",**b,begin=1,expectedRevision=0))[0]
    assert mixed["timelineChanged"] is False and mixed["mixEnd"]==16 and mixed["nextMixBegin"] is None
    wav=base64.b64decode(mixed["resource"]["blob"])
    assert digest(wav)==mixed["previewSha256"] and max(wav[44:])>0
    incomplete=dict(name="manduo_run_finish",arguments=dict(runId=rid))
    assert batch(incomplete,ok=False)[-1]["error"]["code"]=="audio_incomplete"
    selected=batch(choose_b,choose("speech",c,sc,[c]))
    music_placement=dict(b,choiceRevision=selected[0]["choiceRevision"],trackId="score-track",createTrack=True,begin=2,
                         expectedRevision=0,requestId="bed1",gainDb=-4,fadeOutFrames=2)
    speech_placement=dict(c,choiceRevision=selected[1]["choiceRevision"],trackId="voice-track",createTrack=True,begin=10,
                          expectedRevision=1,requestId="narration1")
    rejected=dict(music_placement,**a)
    assert batch(step("music","preview",**rejected),ok=False)[-1]["code"]=="audio_choice_stale"
    first=batch(step("music","preview",**music_placement))[0]
    assert batch(step("music","commit",**music_placement,previewRef=first["previewRef"]),ok=False)[-1]["code"]=="stale_preview"
    pair=[step("music","preview",**music_placement),step("music","commit",**music_placement,previewRef={"$ref":"s1#/previewRef"})]
    argv,data=pc.cli_program(cli,project,*pc.sequence([bind,*pair]),env=env)
    interrupted=subprocess.run(argv,input=data,
                               env=dict(env,MANDUO_TEST_CRASH="before_commit"),capture_output=True,timeout=30)
    assert interrupted.returncode==99,(interrupted.returncode,interrupted.stdout[:400])
    assert list((project/".audio-stage").iterdir())
    execute("open",project)
    assert not list((project/"media").glob("*.wav")) and not list((project/".audio-stage").iterdir())
    with closing(sqlite3.connect(db)) as con:
        assert not con.execute("select 1 from media_object").fetchone()
        assert not con.execute("select 1 from roughcut_audio_link where placement is not null").fetchone()
    committed=batch(*pair)
    assert committed[-1]["revision"]==1 and committed[-1]["end"]==17,committed
    replay=batch(step("music","commit",**music_placement,previewRef=committed[0]["previewRef"]))[0]
    assert replay["receiptId"]==committed[-1]["receiptId"] and replay["replayed"]
    proc=subprocess.Popen([str(mcp)],env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE)
    def rpc(method,args):
        req=dict(id=20,method=method,jsonrpc="2.0",params=args)
        proc.stdin.write(json.dumps(req).encode()+b"\n")
        proc.stdin.flush()
        r=json.loads(proc.stdout.readline())["result"]
        return r
    def tool(item):
        r=pc.dispatch(rpc,item["name"],item["arguments"])
        out=pc.native(r)
        for part in pc.content(r):
            if part["type"]=="resource":out["resource"]=part["resource"]
        return out
    try:
        rpc("initialize",dict(protocolVersion="2025-11-25",capabilities={},clientInfo=dict(name="test",version="1")))
        assert tool(dict(name="manduo_open_project",arguments=dict(path=str(project))))["ok"]
        assert tool(step("speech","preview",**speech_placement))["code"]=="managed_write_refused"
        assert tool(bind)["ok"]
        preview=tool(step("speech","preview",**speech_placement))
        assert preview["ok"],preview
        # A v9 edit must not erase a valid audio route if an older writer
        # reintroduces its legacy link table after the preview.
        bed_id=committed[-1]["clipId"]
        route=json.dumps(dict(channel="left",gainDb=-4,fadeInFrames=0,fadeOutFrames=2,muted=False,pan=0))
        with closing(sqlite3.connect(db)) as con:
            con.execute("insert into clip_routing(clip_id,params) values(?,?)",(bed_id,route))
            con.execute("create table roughcut_music_link(run_id text primary key,request_key text,"
                        "host_task_id text,state text,updated_at text)")
            con.commit()
        blocked=tool(step("speech","commit",**speech_placement,previewRef=preview["previewRef"]))
        assert not blocked["ok"],blocked
        with closing(sqlite3.connect(db)) as con:
            assert con.execute("select clip_id,params from clip_routing").fetchall()==[(bed_id,route)]
            assert con.execute("select max(revision) from revision").fetchone()[0]==1
            con.execute("drop table roughcut_music_link")
            con.execute("delete from clip_routing where clip_id=? and params=?",(bed_id,route))
            con.commit()
        preview=tool(step("speech","preview",**speech_placement))
        result=tool(step("speech","commit",**speech_placement,previewRef=preview["previewRef"]))
        assert result["revision"]==2,result
        duck=dict(runId=rid,sequenceId=seq,expectedRevision=2,requestId="duck",musicTrackId="score-track",
                  dialogueTrackId="voice-track",duckGainDb=-9,fadeFrames=2)
        def reduce(**kw):
            return tool(dict(name="manduo_duck_audio",arguments={**duck,**kw}))
        assert not reduce()["ok"]
        assert not reduce(musicTrackId="voice-track",dialogueTrackId="score-track",previewOnly=True)["ok"]
        dp=reduce(previewOnly=True)
        assert dp["ok"] and dp["regions"]==[dict(clipId=bed_id,begin=10,end=17)],dp
        expected=[dict(frame=0,db=0),dict(frame=6,db=0),dict(frame=8,db=-9),dict(frame=15,db=-9)]
        assert dp["envelopes"]=={bed_id:expected} and dp["unchangedRevision"]==2,dp
        assert not reduce(previewRef=dp["previewRef"],duckGainDb=-8)["ok"]
        assert not reduce(previewRef=dp["previewRef"])["ok"]
        dp=reduce(previewOnly=True)
        assert not reduce(previewRef=dp["previewRef"],expectedRevision=1)["ok"]
        dp=reduce(previewOnly=True)
        applied=reduce(previewRef=dp["previewRef"])
        assert applied["revision"]==3 and applied["envelopes"]=={bed_id:expected},applied
        dump=tool(dict(name="manduo_dump_sequence",arguments=dict(sequenceId=seq)))["sequence"]
        bed=next(t for t in dump["audioTracks"] if t["trackId"]=="score-track")["clips"][0]
        assert bed["audio"]["gainDb"]==-4 and bed["audio"]["fadeOutFrames"]==2
        assert bed["audio"]["duck"]==expected and not bed["transform"]["keys"],bed
        voice=next(t for t in dump["audioTracks"] if t["trackId"]=="voice-track")["clips"][0]
        assert not voice["audio"].get("duck"),voice
        status=tool(dict(name="manduo_run_status",arguments=dict(runId=rid,audioLimit=1)))
        assert status["audioLinks"]["nextOffset"]==1
        assert tool(dict(name="manduo_run_stop",arguments=dict(runId=rid)))["ok"]
        assert not tool(step("speech","preview",**speech_placement))["ok"]
    finally:
        proc.stdin.close()
        proc.wait(timeout=10)
    with closing(sqlite3.connect(db)) as con:
        assert sorted(x[0] for x in con.execute("select sha256 from media_object"))==sorted([b["sha256"],c["sha256"]])
        assert con.execute("select count(*) from roughcut_audio_link where placement is not null").fetchone()[0]==2
    files=list((project/"media").glob("*.wav"))
    assert {digest(path.read_bytes()) for path in files}=={b["sha256"],c["sha256"]}
    calls=[json.loads(line) for line in (root/"calls.jsonl").read_text(encoding="utf8").splitlines()]
    assert len([entry for entry in calls if entry[0]=="change.apply"])==1
    assert len([entry for entry in calls if entry[0]=="generation.submit"])==1
    assert calls[0][1]["actions"][0]["manduoRunId"]==rid
    print("PASS simulated host, real CLI + MCP, second sequence, non-primary selection, crash recovery, chunks, replay, session, scoped duck, stop")

def test_stop_race(build,root):
    env=dict(os.environ,BGXIONG_CREATOR_CLI=str(build/"manduo-audio-fixture.exe"),BGXIONG_CREATOR_DATA_ROOT=str(root))
    cli=build/"manduo-cli.exe"
    project=root/"race"
    def invoke(*cmd,data=None):
        p=subprocess.run([cli,*cmd],input=json.dumps(data).encode(),env=env,capture_output=True,timeout=20)
        return json.loads(p.stdout)
    assert invoke("create",project,"stop")["ok"]
    rid=pc.cli(cli, 'manduo_run_start', project, data=dict(sequenceId="seq-1",skillId="fixture",
                    skillVersion="1",skillDigest="test"), env=env)["run"]["runId"]
    bind=dict(name="manduo_run_status",arguments=dict(runId=rid,bind=True))
    music=dict(name="manduo_music",arguments=dict(runId=rid,sequenceId="seq-1",cueId="bed",attemptId="1",
               action="generate",requestKey="score",params=dict(selection={},input={},sources=[])))
    pause=root/"pause-change.apply"
    pause.touch()
    argv,payload=pc.cli_program(cli,project,*pc.sequence([bind,music]),env=env)
    pending=subprocess.Popen(argv,env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
    pending.stdin.write(payload)
    pending.stdin.close()
    try:
        deadline=time.monotonic()+8
        while not (root/"entered-change.apply").exists() and time.monotonic()<deadline:time.sleep(.02)
        assert (root/"entered-change.apply").exists()
        duplicate=pc.cli_many(cli,project,*pc.sequence([bind,music]),env=env,ok=False)
        assert duplicate["code"]=="audio_submission_unknown",duplicate
        stopped=pc.cli(cli, 'manduo_run_stop', project, data=dict(runId=rid), env=env)
        assert stopped["ok"] and stopped["run"]["status"]=="stopped",stopped
    finally:
        pause.unlink()
        pending.wait(timeout=15)
    late=pc.cli(cli, 'manduo_run_status', project, data=dict(runId=rid), env=env)
    link=late["audioLinks"]["items"][0]
    assert link["taskId"]=="score" and link["state"]=="late" and "placement" not in link,link
    assert invoke("status",project)["revision"]==0
    records=[json.loads(line) for line in (root/"calls.jsonl").read_text(encoding="utf8").splitlines()]
    assert sum(x[0]=="change.apply" for x in records)==2 # once per project
    assert sum(x[0]=="change.status" for x in records)==1
    print("PASS concurrent replay consults original change, late accepted task recorded after stop, no placement")

def test_live_driver(build,root):
    # The real acceptance driver runs once with an isolated transport before
    # any external provider is authorized. In particular, the CLI copy reuses
    # the two task references and cannot send a second generation request.
    source=root/"silence.mp4"
    subprocess.run(["ffmpeg","-loglevel","error","-f","lavfi","-i","color=gray:s=320x180:r=25:d=2",
                    "-f","lavfi","-i","anullsrc=channel_layout=stereo:sample_rate=48000:d=2",
                    "-c:v","libx264","-c:a","aac",source],check=True)
    env=dict(os.environ,BGXIONG_CREATOR_CLI=str(build/"manduo-audio-fixture.exe"),BGXIONG_CREATOR_DATA_ROOT=str(root))
    config=root/"config.json"
    config.write_text(json.dumps([dict(cueId="score",kind="music",requests=[dict(input={},selection={},sources=[])]),
            dict(cueId="voice1",kind="speech",requests=[dict(kind="tts",billingClass="localFree",input=dict(target=dict(kind="artifact")))])]))
    choose=root/"choose.json"
    choose.write_text(json.dumps([dict(cueId="score",chosen=1,reasons=["fixture-A","fixture-B"],placement=dict(trackId="bed",begin=1)),
        dict(cueId="voice1",chosen=0,reasons=["fixture-C"],placement=dict(trackId="voice",begin=5))]))
    duck=root/"duck.json"
    duck.write_text(json.dumps(dict(musicTrackId="bed",dialogueTrackId="voice",duckGainDb=-5,fadeFrames=2)))
    def submits():
        return sum(json.loads(line)[0] in ("generation.submit","change.apply") for line in (root/"calls.jsonl").read_text("utf8").splitlines())
    before=submits()
    for mode in ("mcp","cli"):
        work=root/mode
        def stage(name,*args):
            cmd=[sys.executable,Path(__file__).with_name("test_audio_roughcut_live.py"),build/("manduo-"+mode+".exe"),work,name,*args]
            if mode=="cli":cmd.append("--cli")
            out=subprocess.run(cmd,env=env,capture_output=True,timeout=60)
            assert out.returncode==0,(mode,name,out.stderr.decode("utf8","replace")[-900:])
        stage("init","--source",source,"--source-gain-db","-20")
        stage("rules")
        if mode=="mcp":
            stage("generate","--config",config)
            stage("status","--config",config)
            stage("review","--config",config)
        else:stage("review","--reuse-state",root/"mcp"/"state.json")
        stage("mix","--config",choose)
        stage("apply","--config",choose)
        stage("duck","--config",duck)
        stage("finish")
        stage("verify")
    assert submits()==before+2
    assert {p.name:digest(p.read_bytes()) for p in (root/"mcp"/"reviews").glob("*.wav")}=={
        p.name:digest(p.read_bytes()) for p in (root/"cli"/"reviews").glob("*.wav")}
    print("PASS isolated driver, MCP first, CLI reuses identical reviewed versions, mix, placement, duck, finish and reopen")

if __name__=="__main__":
    with tempfile.TemporaryDirectory() as directory:
        test_pair(Path(sys.argv[1]).resolve(),Path(directory))
        test_stop_race(Path(sys.argv[1]).resolve(),Path(directory))
        test_live_driver(Path(sys.argv[1]).resolve(),Path(directory))
