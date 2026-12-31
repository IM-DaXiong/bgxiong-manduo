"""End-to-end proof using only the public lite MCP tool surface and installed resources."""
import program_client as pc
from pathlib import Path
import json, sys, time, os, subprocess
from test_external_agent_creative_e2e import post_rpc, call_tool, make_warm_bgm_wav, check_no_black_bars_mp4

class Agent:
    def __init__(self, exe, root, footage):
        self.root = root
        self.id = 1
        root.mkdir(parents=True,exist_ok=True)
        env = {k:v for k,v in os.environ.items() if not k.startswith(("MANDUO_", "BGXIONG_"))}
        self.proc = subprocess.Popen([exe,"--parent-stdio","--http","--port","0","--profile","lite","--allow-dir",footage,"--allow-dir",root],
                                     stdin=subprocess.PIPE,stdout=subprocess.PIPE,encoding="utf-8",cwd=exe.parent,env=env)
        banner=json.loads(self.proc.stdout.readline())
        self.url,self.token=banner["endpoint"],banner["bearerToken"]
        post_rpc(self.url,self.token,"initialize",dict(protocolVersion="2025-06-18",capabilities={},clientInfo=dict(name="style-check",version="1")),1)
        def send(method,params):
            self.id+=1
            return post_rpc(self.url,self.token,method,params,self.id)
        tools=pc.operations(send)
        self.names={t["operationId"] for t in tools}
        assert len(tools)<=24

    def __call__(self, name, /, **args):
        self.id+=1
        assert "manduo_"+name in self.names
        start=time.monotonic()
        r=call_tool(self.url,self.token,"manduo_"+name,args,self.id,timeout=600)
        with (self.root/"calls.jsonl").open("a",encoding="utf-8") as f:
            print(json.dumps(dict(call=name,args=args,result=r,seconds=round(time.monotonic()-start,3)),ensure_ascii=False),file=f)
        if name!="job_status": print(name,round(time.monotonic()-start,2),flush=True)
        assert r.get("ok",True),str(r)[:600]
        return r

    def close(self):
        self.proc.stdin.close()
        try:
            self.proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()

def long_audio(call,folder):
    source=next(folder.rglob("P1000245.MOV" if folder.name.startswith("20231003") else "*典礼*敬酒*.mp4"))
    sc=call("analyze_source_audio",filePath=str(source),topWindows=3,windowSec=15)
    assert len(sc["topWindows"])==3
    print(sc["topWindows"],flush=True)
    model=next(m for m in call("asr_models")["models"] if m["installed"] and m["isDefault"])
    project=call.root/"long"
    if not project.exists():
        call("create_project",path=str(project),projectId="audio",name="Local windows",fpsNum=25,fpsDen=1,width=1920,height=1080)
        call("import_assets",items=[dict(assetVersionId="long",alias=source.name,mediaPath=str(source))])
    else:
        call("open_project",path=str(project))
    windows=[dict(startSec=w["startSec"],durationSec=15) for w in sc["topWindows"]]
    transcript=call("transcribe_source",assetVersionId="long",modelId=model["id"],windows=windows,language="zh")
    assert transcript["succeededCount"]==3
    extra=call("transcribe_source",assetVersionId="long",modelId=model["id"],startSec=windows[0]["startSec"]+1,durationSec=5)
    assert extra["ok"]
    print("PASS",source.name,model["name"],"45s + 5s",flush=True)

def style_case(call, folder, style, seconds=15, full_hd=False):
    sk=dict(skillId=style) if style else {}
    info=call("get_skill",**sk,targetDurationSec=seconds)
    assert info["isNeutralDefault"] == (not style)
    profile=info["profile"]
    tr=call("triage_folder",folderPath=str(folder),targetDurationSec=seconds,**sk)
    budget=tr["budgetPlan"]
    if style:
        assert budget["recommendedShots"]==info["durationPreset"]["shotCount"]
        assert info["skillMarkdown"] and info["version"]=="1.0.2"
    fps=profile.get("defaultFps",25)
    portrait=budget.get("targetAspect")=="9:16"
    width,height=(360,640) if portrait else (640,360)
    if full_hd:
        width,height=width*3,height*3
    # The test agent follows the published pacing and audio priorities, not a table of style IDs.
    n=round(sum(info["durationPreset"]["shotCount"])/2) if style else max(5,seconds//4)
    audio=profile["audio"]
    speech=round(n*budget.get("speechWeight",0.4))
    pool=sorted([c for c in tr["candidates"] if c["role"]=="raw_clip" and c.get("durationSec",0)>=7],key=lambda c:c["bytes"])[:10]
    board=call("read_source_frames",view="board",paths=[c["path"] for c in pool],maxTiles=10,
               samplesPerClip=1,maxDimension=256,**sk)
    tiles=board["tiles"]
    assert len(tiles)>=n or seconds>15
    if style: assert board["samplingStrategy"]==budget["preferredSamplingStrategy"]
    voices=sorted((t for t in tiles if t["hasAudio"]),key=lambda t:(t["activeSpeech"],t["audioRmsDb"]),reverse=True)
    images=sorted(tiles,key=lambda t:(t["fps"],t["timeSec"]),reverse=True)
    if not style: images=tiles
    picks=[]
    for i in range(n):
        voiced=round((i+1)*speech/n)>round(i*speech/n)
        group=voices if voiced else images
        t=group.pop(0)
        group.append(t)
        picks.append((t,voiced))
    paths=list(dict.fromkeys(t["path"] for t,v in picks))
    project=call.root/"edit"
    seq=call("create_project",path=str(project),projectId="style",name=style or "Free",fpsNum=fps,fpsDen=1,width=width,height=height)["sequences"][0]
    items=[dict(assetVersionId=f"src{i}",alias=Path(path).name,mediaPath=path) for i,path in enumerate(paths)]
    call("import_assets",items=items)
    decisions=[]
    frames=seconds*fps
    for i,(t,voiced) in enumerate(picks):
        rate=1
        if not voiced and profile["camera"]["highFpsSlowMo"]=="auto":
            rate=0.4 if t["fps"]>=90 else 0.5 if t["fps"]>=47 else 1
        length=round((i+1)*frames/n)-round(i*frames/n)
        dur=length/fps*rate
        begin=max(0.6,min(t["timeSec"]-dur/2,t["durationSec"]-dur-0.1))
        decisions.append(dict(decisionId=f"d{i}",assetVersionId=items[paths.index(t["path"])]["assetVersionId"],
                              sourceInPts=round(begin*fps*100),sourceOutPts=round(begin*fps*100)+round(length*rate*100),
                              timeBase=dict(num=1,den=fps*100),pictureOnly=not voiced,order=i))
    plan=call("plan_decisions",requestId="plan",decisionsDoc=dict(decisions=decisions,**sk))
    preview=call("preview_edit",planRef=plan["planRef"])
    rev=call("commit_edit",previewRef=preview["previewRef"])["revision"]
    # Vary the existing test music fixture's pulse according to the requested pacing.
    wav=call.root/"bed.wav"
    make_warm_bgm_wav(wav,seconds+1,pulse_hz=(n/seconds*3 if audio.get("preferBeatSync") else 1.0))
    gain=audio.get("targetLufs",-15)+9
    music=call("attach_music",sequenceId=seq,expectedRevision=rev,mediaPath=str(wav),requestId="bed",
               gainDb=gain,duckDialogueTrackId="A1",**sk)
    assert music["revision"]==rev+1 and music["coveredFrames"]==frames and music["ducking"]["ok"],music
    rev=music["revision"]
    cues=call("patch_captions",sequenceId=seq,expectedRevision=rev,requestId="title",
              patches=[dict(action="insert",begin=fps,end=fps*4,text="沿途",visible=True)],**sk)
    edited=call("patch_captions",sequenceId=seq,expectedRevision=cues["revision"],requestId="adjust",
                patches=[dict(index=0,text="老电车 · 沿途")],**sk)
    assert edited["revision"]==rev+2
    review=call("review_program_frames",sequenceId=seq,frames=[fps*2,frames//2,frames-2],maxDimension=320,contactSheet=True)
    movie=call.root/"final.mp4"
    call("export_job",sequenceId=seq,outputPath=str(movie),codec="h264",captions=True)
    verify=call("verify_delivery",filePath=str(movie))
    qc=call("quality_check",sequenceId=seq,renderedMediaPath=str(movie),view="full")
    assert verify["activeAudioRatio"]>0.8 and qc["ok"]
    probe=json.loads(subprocess.check_output(["ffprobe","-v","error","-show_streams","-of","json",movie]))
    video=next(s for s in probe["streams"] if s["codec_type"]=="video")
    assert int(video["nb_frames"])==frames and video["width"]==width and video["height"]==height
    summary=dict(style=style,version=info.get("version"),frames=frames,fps=fps,shots=n,strategy=board["samplingStrategy"],
                 sources=[t["name"] for t,v in picks],speech=speech,duck=music["ducking"]["activeRanges"],captions=profile.get("captions"),
                 grade=[t.get("lutApplied") for t,v in picks],review=review.get("contactSheetPath"),verify=verify)
    (call.root/"style.json").write_text(json.dumps(summary,indent=2,ensure_ascii=False),encoding="utf-8")
    print("PASS",style,n,frames,flush=True)

if __name__=="__main__":
    exe,root,folder=map(lambda arg:Path(arg).resolve(),sys.argv[1:4])
    call=Agent(exe,root,folder)
    try:
        if len(sys.argv)>4: style_case(call,folder,sys.argv[4] if sys.argv[4]!="free" else "",int(sys.argv[5]) if len(sys.argv)>5 else 15)
        else: long_audio(call,folder)
    finally:
        call.close()
