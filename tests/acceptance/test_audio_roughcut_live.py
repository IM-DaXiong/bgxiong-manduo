"""Run explicitly selected stages on an isolated project via real Manduo MCP.
No automatic generation. A caller supplies authorized Creator tasks and later
the actual listening decisions. Artifacts never travel through an ad hoc URL.
"""
import program_client as pc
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
        r=pc.dispatch(self.rpc,"manduo_"+tool,kw)
        data=pc.native(r)
        if not data.get("ok",False):raise RuntimeError(tool+" "+str(data)[:800])
        if "structuredContent" in r:assert data==pc.output(r["structuredContent"])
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
        req=[pc.instruction('s'+str(i),"manduo_"+name,pc.literal(args)) for i,(name,args) in enumerate(steps)]
        if len(req)==2:
            req[1]['args']['previewRef']={'$ref':'s0#/previewRef'}
        if self.run and steps[0][0] not in ("run_status","open_project"):
            req.insert(0,pc.instruction("b","manduo_run_status",dict(runId=self.run,bind=True)))
        media=[]
        result=pc.cli_many(self.exe,self.project,req,{"$ref":req[-1]['id']+"#"},timeout=180,media=media)
        if media:
            assert len(steps)==len(media)==1 and media[0]["type"]=="resource"
            result["resource"]=media[0]["resource"]
        return result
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

CANCELLED={"cancelled","canceled"}

def read_attempt(call,root,state,info,scope):
    entry=info["submitted"][scope["attemptId"]]
    params={"taskId":entry["taskId"]} if entry.get("taskId") else {}
    data=call(info["kind"],action="status",params=params,**scope)["data"]
    task=data.get("taskId") or data.get("aiTaskId")
    if not task or (entry.get("taskId") and task!=entry["taskId"]):
        raise RuntimeError("Unexpected task identity")
    entry.update(taskId=task,status=data.get("status","accepted"))
    save(root/"state.json",state)
    return data

def generate(call,root,state,config,retry_cancelled=False):
    # Only explicit generation stages can submit. Never retry a missing receipt.
    for cue in config:
        key=cue["cueId"]
        kind=cue["kind"]
        assert kind in ("speech","music") and key and key==Path(key).name
        if retry_cancelled and (kind!="music" or key not in state["cues"]):continue
        info=state["cues"].setdefault(key,dict(kind=kind,options=[],submitted={}))
        assert info["kind"]==kind
        if retry_cancelled and ("selected" in info or "placed" in info):
            raise RuntimeError("Cannot retry after selection")
        for index,params in enumerate(cue["requests"]):
            attempt="source-"+str(index)
            scope=dict(runId=state["runId"],sequenceId=state["sequenceId"],cueId=key,attemptId=attempt)
            digest=hashlib.sha256(json.dumps(params,sort_keys=True).encode()).hexdigest()
            key_id="audio-"+state["runId"]+"-"+key+"-"+str(index)
            prior=info["submitted"].get(attempt)
            if retry_cancelled and prior is None:continue
            if prior is not None:
                if prior.get("digest")!=digest or prior.get("requestKey")!=key_id:
                    raise RuntimeError("Changed parameters or request key require separate authorization")
                if not prior.get("taskId"):raise RuntimeError("Check original intent before any further submissions")
                if not retry_cancelled:continue
                retry=attempt+"-retry1"
                previous=info["submitted"].get(retry)
                if previous is not None:
                    if (previous.get("retryOf")!=attempt or previous.get("digest")!=digest or
                        previous.get("requestKey")!=key_id+"-retry1" or not previous.get("taskId")):
                        raise RuntimeError("Check the retry intent with status before proceeding")
                    print(key,retry,"already submitted",previous["taskId"],flush=True)
                    continue
                data=read_attempt(call,root,state,info,scope)
                if data.get("status") not in CANCELLED:
                    print(key,attempt,"skipped",data.get("status"),flush=True)
                    continue
                candidates=call(kind,action="candidates",runId=scope["runId"],sequenceId=scope["sequenceId"],cueId=key)
                if (any(data.get(k) for k in ("musicResult","audioResult","result","outputs")) or
                    any(x["attemptId"]==attempt or x["source"].get("taskId")==prior["taskId"] for x in candidates["items"]) or
                    any(x["ref"].get("taskId")==prior["taskId"] for x in info["options"])):
                    raise RuntimeError("The cancelled task already has output. No retry.")
                scope["attemptId"]=retry
                attempt=retry
                key_id+="-retry1"
            pre=call(kind,action="preflight",params=params,requestKey=key_id,**scope)
            if pre["data"].get("ready") is False or pre["data"].get("blockers"):
                raise RuntimeError("Preflight blocked: "+str(pre["data"].get("blockers"))[:600])
            if kind=="speech":
                assert params.get("billingClass")=="localFree"
                q=call(kind,action="quote",params={k:v for k,v in params.items() if k in ("kind","prompt","durationSeconds","count","input")},**scope)
                assert q["data"]["billingClass"]=="localFree" and q["data"]["estimatedTotal"]==0
            info["submitted"][attempt]=dict(digest=digest,requestKey=key_id)
            if retry_cancelled:info["submitted"][attempt]["retryOf"]="source-"+str(index)
            save(root/"state.json",state)
            result=call(kind,action="generate",params=params,requestKey=key_id,**scope)
            task=result["data"].get("taskId") or result["data"]["aiTaskId"]
            info["submitted"][attempt]["taskId"]=task
            save(root/"state.json",state)
            print(key,attempt,task,flush=True)

def status(call,root,state,config):
    for cue in config:
        info=state["cues"].get(cue["cueId"])
        if not info:continue
        for attempt,entry in info.get("submitted",{}).items():
            scope=dict(runId=state["runId"],sequenceId=state["sequenceId"],cueId=cue["cueId"],attemptId=attempt)
            data=read_attempt(call,root,state,info,scope)
            print(cue["cueId"],attempt,entry["status"],data.get("currentStep",""),data.get("failure",""),flush=True)

def review(call,root,state,config):
    output=root/"reviews"
    output.mkdir(exist_ok=True)
    for cue in config:
        key=cue["cueId"]
        assert Path(key).name==key and key not in (".","..")
        kind=cue["kind"]
        assert kind in ("speech","music")
        if key not in state["cues"] and "tasks" not in cue:continue
        info=state["cues"].setdefault(key,dict(kind=kind,options=[],submitted={}))
        assert info["kind"]==kind
        submitted=info.setdefault("submitted",{})
        if "tasks" in cue:
            for i,item in enumerate(cue["tasks"]):
                attempt,task=(item["attemptId"],item["taskId"]) if isinstance(item,dict) else ("source-"+str(i),item)
                scope=dict(runId=state["runId"],sequenceId=state["sequenceId"],cueId=key,attemptId=attempt)
                if attempt in submitted and submitted[attempt]["taskId"]!=task:raise RuntimeError("Adoption changed task")
                call(kind,action="adopt",requestKey=key+"-"+attempt,params=dict(taskId=task),**scope)
                submitted.setdefault(attempt,dict(taskId=task))
        for attempt,entry in submitted.items():
            scope=dict(runId=state["runId"],sequenceId=state["sequenceId"],cueId=key,attemptId=attempt)
            d=read_attempt(call,root,state,info,scope)
            if d.get("status")!="succeeded":
                print(key,attempt,"not reviewed",entry["status"],flush=True)
                continue
            task=entry["taskId"]
            i=int(attempt.split("-")[1])
            options=d["musicResult"]["outputs"] if kind=="music" else [d["audioResult"]]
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
        info["options"].sort(key=lambda x:int(x["scope"]["attemptId"].split("-")[1]))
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
    ap.add_argument("--retry-cancelled",action="store_true",help="Once per cancelled music attempt, using the original run and parameters.")
    args=ap.parse_args()
    if args.retry_cancelled and (args.stage!="generate" or args.cli or args.reuse_state):
        ap.error("--retry-cancelled only applies to MCP generate")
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
                            config=[dict(cueId=k,kind=c["kind"],tasks=[dict(attemptId=a,taskId=r["taskId"])
                                for a,r in c["submitted"].items() if r.get("status")=="succeeded" and r.get("taskId")])
                                for k,c in prev["cues"].items()]
                            config=[c for c in config if c["tasks"]]
                            if not config:raise RuntimeError("No successful tasks. Read status on the original project first.")
                        else:config=json.loads(args.config.read_text(encoding="utf-8-sig"))
                        if args.stage=="generate":generate(call,root,state,config,args.retry_cancelled)
                        else:{"rules":rules,"status":status,"review":review,"mix":mix,"apply":apply,"duck":duck}[args.stage](call,root,state,config)
            validate(call,root,state)
            if args.stage=="export":export(call,root,state,args.output.resolve())
        finally:
            call.close()

if __name__=="__main__":
    main()
