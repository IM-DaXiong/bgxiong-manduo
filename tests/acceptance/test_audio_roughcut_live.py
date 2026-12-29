"""Run explicitly selected stages on an isolated project via real Manduo MCP.
No automatic generation. A caller supplies authorized Creator tasks and later
the actual listening decisions. Artifacts never travel through an ad hoc URL.
"""
from pathlib import Path
from fractions import Fraction
import argparse, base64, hashlib, json, os, subprocess, sys

def probe(path):
    return json.loads(subprocess.check_output(["ffprobe","-v","error","-show_streams","-of","json",str(path)]))["streams"]

def save(path,data):
    temp=path.with_suffix(".part")
    temp.write_text(json.dumps(data,ensure_ascii=False,indent=2),encoding="utf8")
    temp.replace(path)

class Client:
    def __init__(self,exe,log):
        self.exe=exe
        self.process=subprocess.Popen([str(exe)],cwd=exe.parent,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=log)
        self.i=0
        self.rpc("initialize",dict(protocolVersion="2025-11-25",capabilities={},clientInfo=dict(name="audio-edit",version="1")))
        self.rpc("notifications/initialized",{},False)
    def rpc(self,method,params,reply=True):
        self.i+=1
        req=dict(jsonrpc="2.0",method=method,params=params)
        if reply:req["id"]=self.i
        self.process.stdin.write(json.dumps(req).encode()+b"\n")
        self.process.stdin.flush()
        if reply:
            result=json.loads(self.process.stdout.readline())
            if "error" in result:raise RuntimeError(result["error"])
            return result["result"]
    def __call__(self,tool,**kw):
        r=self.rpc("tools/call",dict(name="manduo_"+tool,arguments=kw))
        data=json.loads(r["content"][0]["text"])
        if not data.get("ok",False):raise RuntimeError(tool+" "+str(data)[:800])
        if "structuredContent" in r:assert data==r["structuredContent"]
        for part in r["content"]:
            if part["type"]=="resource":data["resource"]=part["resource"]
        return data
    def close(self):
        self.process.stdin.close()
        assert self.process.wait(timeout=15)==0

class Cli:
    """Reopen the copy for each command. Bind, preview and commit in one CLI batch."""
    def __init__(self,exe,log):
        self.exe=exe
        self.log=log
        self.project="-"
        self.run=None
    def batch(self,*steps):
        req=[dict(name="manduo_"+name,arguments=args,usePreviousRef=(i==1)) for i,(name,args) in enumerate(steps)]
        if self.run and steps[0][0] not in ("run_status","open_project"):
            req.insert(0,dict(name="manduo_run_status",arguments=dict(runId=self.run,bind=True)))
        p=subprocess.run([str(self.exe),"batch",str(self.project),"-"],cwd=self.exe.parent,stdout=subprocess.PIPE,
                         stderr=self.log,input=json.dumps(req).encode(),timeout=180)
        out=json.loads(p.stdout)
        if not out["ok"]:
            raise RuntimeError(str(out.get("results",[out])[-1])[:600])
        return out["results"][-1]
    def __call__(self,tool,**kw):
        result=self.batch((tool,kw))
        if tool in ("open_project","create_project"):self.project=kw["path"]
        if tool=="run_start" or (tool=="run_status" and kw.get("bind")):self.run=result["run"]["runId"]
        if tool=="run_finish":self.run=None
        return result
    def close(self):
        pass

def preview_commit(call,preview,params,commit,args):
    if isinstance(call,Cli):return call.batch((preview,params),(commit,args))
    result=call(preview,**params)
    return call(commit,previewRef=result["previewRef"],**args)

def initialize(call,root,source,gain):
    streams=probe(source)
    video=next(s for s in streams if s["codec_type"]=="video")
    assert any(s["codec_type"]=="audio" for s in streams)
    fps=Fraction(video["r_frame_rate"])
    frames=int(video["nb_frames"])
    rate=dict(num=fps.numerator,den=fps.denominator)
    tb=dict(num=rate["den"],den=rate["num"])
    project=root/"工程"
    assert not project.exists(), "Use the existing manifest to resume"
    state=dict(projectId="audio-acceptance",sequenceId="seq-1",frames=frames,width=video["width"],height=video["height"],
               fps=rate,kbps=round(int(video["bit_rate"])/1000),sourceGainDb=gain,
               sourceSha256=hashlib.sha256(source.read_bytes()).hexdigest(),cues={},receipts=[])
    call("create_project",path=str(project),projectId=state["projectId"],name="咖啡",width=state["width"],height=state["height"],frameRate=rate)
    call("import_asset",assetVersionId="original",alias="原片",mediaPath=str(source),probeLocal=True)
    assert call("collect")["collected"]==1
    state["runId"]=call("run_start",sequenceId="seq-1",skillId="audio-acceptance",skillVersion="1",skillDigest="AA29")["run"]["runId"]
    save(root/"state.json",state)
    def insert(track,clip):
        return dict(op="insertClip",assetVersionId="original",trackId=track,clipId=clip,linkGroupId="source-pair",
            timeline=dict(begin=0,end=frames),sourceStart=dict(pts=0,timeBase=tb),sourceEnd=dict(pts=frames,timeBase=tb))
    edit=dict(projectId=state["projectId"],sequenceId="seq-1",runId=state["runId"],expectedRevision=0,requestId="original",
        operations=[insert("V1","picture"),insert("A1","original-sound"),
            dict(op="setAudioParams",clipId="original-sound",audio=dict(gainDb=gain,fadeInFrames=0,fadeOutFrames=0,muted=False))])
    receipt=preview_commit(call,"preview_edit",dict(batch=edit),"commit_edit",dict(runId=state["runId"]))
    assert receipt["revision"]==1
    state["receipts"].append(receipt)
    return state

def rules(call,root,state,unused):
    params={}
    pages=[]
    while True:
        data=call("music",action="rules",params=params)["data"]
        pages.extend(data["rules"])
        if not data.get("nextCursor"):break
        params["cursor"]=data["nextCursor"]
    assert any(item["ruleId"]=="audioCandidates" for item in pages)
    revision=dict(rulesRevision=data["rulesRevision"],materialDigest=data["materialDigest"])
    if revision!=state.get("rules"):
        call("run_observe",runId=state["runId"],observation=dict(note="audioCandidates "+json.dumps(revision)))
        state["rules"]=revision
        save(root/"state.json",state)
    save(root/"audio-rules.json",pages)
    print(revision)

def generate(call,root,state,config):
    # Only explicit generation stages can submit. Never retry a missing receipt.
    for cue in config:
        key=cue["cueId"]
        kind=cue["kind"]
        assert kind in ("speech","music") and key and key==Path(key).name
        info=state["cues"].setdefault(key,dict(kind=kind,options=[],submitted={}))
        for index,params in enumerate(cue["requests"]):
            attempt="source-"+str(index)
            scope=dict(runId=state["runId"],sequenceId=state["sequenceId"],cueId=key,attemptId=attempt)
            digest=hashlib.sha256(json.dumps(params,sort_keys=True).encode()).hexdigest()
            if attempt in info["submitted"]:
                prior=info["submitted"][attempt]
                assert prior["digest"]==digest, "Changed parameters require a separate explicitly authorized attempt"
                if "taskId" not in prior:raise RuntimeError("Check original intent before any further submissions")
                continue
            key_id="audio-"+state["runId"]+"-"+key+"-"+str(index)
            pre=call(kind,action="preflight",params=params,requestKey=key_id,**scope)
            if pre["data"].get("ready") is False or pre["data"].get("blockers"):
                raise RuntimeError("Preflight blocked: "+str(pre["data"].get("blockers"))[:600])
            if kind=="speech":
                assert params.get("billingClass")=="localFree"
                q=call(kind,action="quote",params={k:v for k,v in params.items() if k in ("kind","prompt","durationSeconds","count","input")},**scope)
                assert q["data"]["billingClass"]=="localFree" and q["data"]["estimatedTotal"]==0
            info["submitted"][attempt]=dict(digest=digest,requestKey=key_id)
            save(root/"state.json",state)
            result=call(kind,action="generate",params=params,requestKey=key_id,**scope)
            task=result["data"].get("taskId") or result["data"]["aiTaskId"]
            info["submitted"][attempt]["taskId"]=task
            save(root/"state.json",state)
            print(key,attempt,task,flush=True)

def status(call,root,state,config):
    for cue in config:
        info=state["cues"][cue["cueId"]]
        for attempt,entry in info["submitted"].items():
            scope=dict(runId=state["runId"],sequenceId=state["sequenceId"],cueId=cue["cueId"],attemptId=attempt)
            result=call(info["kind"],action="status",params={"taskId":entry["taskId"]} if "taskId" in entry else {},**scope)
            data=result["data"]
            entry.update(taskId=data["taskId"],status=data.get("status","accepted"))
            save(root/"state.json",state)
            print(cue["cueId"],attempt,entry["status"],data.get("currentStep",""),data.get("failure",""),flush=True)

def review(call,root,state,config):
    output=root/"reviews"
    output.mkdir(exist_ok=True)
    for cue in config:
        key=cue["cueId"]
        assert Path(key).name==key and key not in (".","..")
        kind=cue["kind"]
        assert kind in ("speech","music")
        info=state["cues"].setdefault(key,dict(kind=kind,options=[]))
        tasks=cue["tasks"] if "tasks" in cue else [x["taskId"] for x in info["submitted"].values()]
        for i,task in enumerate(tasks):
            scope=dict(runId=state["runId"],sequenceId=state["sequenceId"],cueId=key,attemptId="source-"+str(i))
            if "tasks" in cue: call(kind,action="adopt",requestKey=key+"-source-"+str(i),params=dict(taskId=task),**scope)
            result=call(kind,action="status",params=dict(taskId=task),**scope)
            assert result["data"]["status"]=="succeeded"
            options=result["data"]["musicResult"]["outputs"] if kind=="music" else [result["data"]["audioResult"]]
            for o,candidate in enumerate(options):
                ref=dict(taskId=task,sha256=candidate["sha256"])
                if kind=="music":ref["outputId"]=candidate["outputId"]
                if any(x["ref"]==ref for x in info["options"]):continue
                measurement=call(kind,action="inspect",**scope,**ref)
                assert measurement["data"]["sha256"]==ref["sha256"] and "evidenceRef" not in measurement["data"]
                params={"reviewerRef":"audioClient"}
                ranges=[]
                while True:
                    reviewed=call(kind,action="review",**scope,**ref,params=params)
                    d=reviewed["data"]
                    wav=base64.b64decode(reviewed["resource"]["blob"],validate=True)
                    assert wav[:4]==b"RIFF" and len(wav)>44
                    name=f"{key}-{i+1}-{o+1}-{len(ranges)+1}.wav"
                    (output/name).write_bytes(wav)
                    ranges.append(dict(startMs=d["startMs"],endMs=d["endMs"],evidenceRef=d["evidenceRef"]))
                    print(name,d["startMs"],d["endMs"],flush=True)
                    if not d.get("nextCursor"):break
                    params["cursor"]=d["nextCursor"]
                info["options"].append(dict(scope=scope,ref=ref,ranges=ranges,durationMs=d["durationMs"],analysis=measurement["data"]["analysis"]))
                save(root/"state.json",state)
        info["choiceRevision"]=call(kind,action="candidates",runId=state["runId"],cueId=key)["choiceRevision"]
        save(root/"state.json",state)

def mix(call,root,state,config):
    output=root/"mixes"
    output.mkdir(exist_ok=True)
    for placement in config:
        key=placement["cueId"]
        assert Path(key).name==key and key not in (".","..")
        info=state["cues"][key]
        for i,item in enumerate(info["options"]):
            if "chosen" in placement and i!=placement["chosen"]:continue
            kw=dict(**item["scope"],**item["ref"],**placement["placement"])
            kw["expectedRevision"]=state["receipts"][-1]["revision"]
            page=1
            while True:
                mixed=call(info["kind"],action="mix",**kw)
                wav=base64.b64decode(mixed["resource"]["blob"],validate=True)
                assert hashlib.sha256(wav).hexdigest()==mixed["previewSha256"] and not mixed["timelineChanged"]
                path=output/f"{key}-{i+1}-r{mixed['revision']}-{page}.wav"
                path.write_bytes(wav)
                print(path,mixed["mixBegin"],mixed["mixEnd"],flush=True)
                if mixed["nextMixBegin"] is None or "mixEnd" in kw:break
                kw["mixBegin"]=mixed["nextMixBegin"]
                page+=1

def duck(call,root,state,config):
    assert "duck" not in state
    args=dict(sequenceId=state["sequenceId"],runId=state["runId"],expectedRevision=state["receipts"][-1]["revision"],
              requestId="dialogue-bed",**config)
    receipt=preview_commit(call,"duck_audio",dict(args,previewOnly=True),"duck_audio",args)
    assert receipt["revision"]==args["expectedRevision"]+1 and receipt["duckedClips"]
    state["duck"]=receipt
    state["receipts"].append(receipt)
    save(root/"state.json",state)
    print(receipt["duckedClips"],receipt["revision"])

def apply(call,root,state,config):
    for decision in config:
        info=state["cues"][decision["cueId"]]
        kind=info["kind"]
        options=info["options"]
        assert len(options)==len(decision["reasons"]) and all(x.strip() for x in decision["reasons"])
        winner=options[decision["chosen"]]
        if "placed" in info:
            assert info["placed"]["sha256"]==winner["ref"]["sha256"]
            continue
        args=dict(**winner["scope"],**winner["ref"])
        if "selected" not in info:
            reviews=[dict(**x["ref"],heardRangesMs=x["ranges"],reason=reason)
                    for x,reason in zip(options,decision["reasons"])]
            chosen=call(kind,action="select",**args,choiceRevision=info["choiceRevision"],reviews=reviews)
            info["selected"]=chosen
            save(root/"state.json",state)
        assert winner["ref"]==info["selected"]["selected"]
        args.update(choiceRevision=info["selected"]["choiceRevision"],expectedRevision=state["receipts"][-1]["revision"],
                    requestId="use-"+decision["cueId"],createTrack=True,**decision["placement"])
        receipt=preview_commit(call,kind,dict(action="preview",**args),kind,dict(action="commit",**args))
        assert receipt["sha256"]==winner["ref"]["sha256"] and receipt["end"]<=state["frames"]
        state["receipts"].append(receipt)
        info["placed"]=receipt
        save(root/"state.json",state)
        print(decision["cueId"],receipt["begin"],receipt["end"],receipt["revision"],flush=True)

def validate(call,root,state):
    s=call("dump_sequence",sequenceId=state["sequenceId"])["sequence"]
    clips=[c for t in s["videoTracks"]+s["audioTracks"] for c in t["clips"]]
    assert s["frameRate"]==state["fps"]
    assert sum(c["assetVersionId"]=="original" for c in clips)==2
    original=next(c for c in clips if c["clipId"]=="original-sound")
    assert not original["audio"]["muted"] and original["audio"]["gainDb"]==state["sourceGainDb"]
    assert original["timeline"]==dict(begin=0,end=state["frames"])
    assert len(clips)==2+sum("placed" in info for info in state["cues"].values())
    for info in state["cues"].values():
        if "placed" not in info:continue
        receipt=info["placed"]
        assert any(c["clipId"]==receipt["clipId"] and c["timeline"]==dict(begin=receipt["begin"],end=receipt["end"]) for c in clips)
    save(root/"sequence.json",s)
    print({"verified":len(clips),"sourceFrames":state["frames"],"sourceGainDb":state["sourceGainDb"]},flush=True)

def export(call,root,state,file):
    assert not file.exists()
    r=call("export_job",outputPath=str(file),kbps=state["kbps"],sampleRate=48000,channels=2,hwAccel="off",captions=True)
    verify=call("verify_delivery",filePath=str(file),expectedWidth=state["width"],expectedHeight=state["height"],
        expectedFrames=state["frames"],expectAudio=True,expectedSampleRate=48000)
    streams=probe(file)
    v=next(x for x in streams if x["codec_type"]=="video")
    a=next(x for x in streams if x["codec_type"]=="audio")
    assert int(v["nb_frames"])==state["frames"] and (v["width"],v["height"])==(state["width"],state["height"])
    assert Fraction(v["r_frame_rate"])==Fraction(state["fps"]["num"],state["fps"]["den"])
    assert a["channels"]==2 and int(a["sample_rate"])==48000
    save(file.with_suffix(".check.json"),dict(render=r,verify=verify))
    print(file,v["nb_frames"],v["r_frame_rate"],a["sample_rate"],flush=True)

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument("mcp",type=Path)
    ap.add_argument("workspace",type=Path)
    ap.add_argument("stage",choices=("init","rules","generate","status","review","mix","apply","duck","finish","export","verify"))
    ap.add_argument("--source",type=Path)
    ap.add_argument("--source-gain-db",type=float,default=0)
    ap.add_argument("--config",type=Path)
    ap.add_argument("--cli",action="store_true",help="Use the supplied manduo-cli executable and batches")
    ap.add_argument("--reuse-state",type=Path,help="Only for review on the CLI copy. Never generates.")
    ap.add_argument("--output",type=Path)
    args=ap.parse_args()
    root=args.workspace.resolve()
    root.mkdir(parents=True,exist_ok=True)
    with (root/"mcp.log").open("ab") as log:
        call=(Cli if args.cli else Client)(args.mcp.resolve(strict=True),log)
        try:
            if args.stage=="init":
                state=initialize(call,root,args.source.resolve(strict=True),args.source_gain_db)
                save(root/"state.json",state)
            else:
                state=json.loads((root/"state.json").read_text(encoding="utf8"))
                call("open_project",path=str(root/"工程"))
                if args.stage in ("rules","generate","status","review","mix","apply","duck","finish"):
                    run=call("run_status",runId=state["runId"],bind=True)
                    assert run["run"]["status"] in ("running","waiting")
                    if args.stage=="finish":
                        assert state["cues"] and all("placed" in c for c in state["cues"].values())
                        call("run_finish",runId=state["runId"])
                    else:
                        if args.stage=="rules":config=None
                        elif args.reuse_state:
                            assert args.cli and args.stage=="review"
                            prev=json.loads(args.reuse_state.read_text(encoding="utf8"))
                            assert prev["runId"]!=state["runId"] and prev["sourceSha256"]==state["sourceSha256"]
                            config=[dict(cueId=k,kind=c["kind"],tasks=[r["taskId"] for r in c["submitted"].values()])
                                for k,c in prev["cues"].items()]
                        else:config=json.loads(args.config.read_text(encoding="utf-8-sig"))
                        {"rules":rules,"generate":generate,"status":status,"review":review,"mix":mix,"apply":apply,"duck":duck}[args.stage](call,root,state,config)
            validate(call,root,state)
            if args.stage=="export":export(call,root,state,args.output.resolve())
        finally:
            call.close()

if __name__=="__main__":
    main()
