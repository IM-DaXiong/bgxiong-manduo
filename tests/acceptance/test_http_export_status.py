"""T24/T33. Real synchronous export while a completed job is polled; one-step undo of ducking."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import json, sys, tempfile, time, urllib.request, shutil
from test_external_agent_creative_e2e import make_warm_bgm_wav
from program_http import Agent

def exercise(exe,source,root):
    client=Agent(exe,root,source.parent)
    # Query the full catalog via a second process only after closing the lite client.
    try:
        project=root/"project"
        seq=client("create_project",path=str(project),projectId="live",name="live",fpsNum=25,fpsDen=1,width=640,height=360)["sequences"][0]
        client("import_assets",items=[dict(assetVersionId="src",mediaPath=str(source),alias="camera")])
        plan=client("plan_decisions",requestId="live-plan",decisionsDoc=dict(decisions=[dict(decisionId="t",order=0,assetVersionId="src",sourceInPts=0,sourceOutPts=15,timeBase=dict(num=1,den=1))]))
        pv=client("preview_edit",planRef=plan["planRef"])
        rev=client("commit_edit",previewRef=pv["previewRef"])["revision"]
        bed=root/"bed.wav"
        fixture=source.parent/'test/bed.wav'
        if fixture.is_file():shutil.copyfile(fixture,bed)
        else:make_warm_bgm_wav(bed,16)
        args=dict(expectedRevision=rev,sequenceId=seq,mediaPath=str(bed),requestId="bad-duck",duckDialogueTrackId="missing")
        bad=client("attach_music",expect=False,**args)
        assert not bad["ok"] and not bad["attached"],bad
        args.update(requestId="good-duck",duckDialogueTrackId="A1",duckGainDb=-12)
        receipt=client("attach_music",**args)
        assert receipt["revision"]==rev+1 and receipt["ducking"]["activeRanges"],receipt
        first=client("export_job",sequenceId=seq,outputPath=str(root/"first.mp4"),**{"async":True})
        def poll(job):
            t=time.perf_counter()
            status=client("job_status",jobId=job,view="full",read=True)
            with urllib.request.urlopen(client.url.replace("/mcp","/health"),timeout=2) as response:
                assert response.status==200
            return status,1000*(time.perf_counter()-t)
        samples=[]
        for _ in range(1200):
            st,ms=poll(first["jobId"])
            samples.append(ms)
            if st.get("done"): break
            time.sleep(.1)
        assert st["status"]=="completed",st
        with ThreadPoolExecutor(max_workers=2) as pool:
            export=pool.submit(client,"export_job",sequenceId=seq,outputPath=str(root/"second.mp4"))
            time.sleep(.3)
            forged=pool.submit(client.execute,"read",[
                dict(id="s",op="manduo_job_status",args={"jobId":first["jobId"]}),
                dict(id="w",op="manduo_job_cancel",args={"jobId":first["jobId"]})])
            sync=[]
            while not export.done():
                state,ms=poll(first["jobId"])
                assert state["status"]=="completed",state
                sync.append(ms)
                if len(sync)==1: assert not forged.done(),"mixed program re-entered export worker"
                time.sleep(.2)
            assert export.result()["ok"]
            assert forged.result()["error"]["code"]=="READ_ONLY"
        print("async/sync samples and max ms",len(samples),max(samples),len(sync),max(sync),flush=True)
        assert sync and max(sync+samples)<200
    finally:
        client.close()
    mcp=Agent(exe,root,source.parent,profile="full")
    try:
        mcp("open_project",path=str(project))
        def dump(): return json.dumps(mcp("dump_sequence",read=True,sequenceId=seq))
        assert receipt["clipId"] in dump()
        undone=mcp("undo",undoToken=receipt["undoToken"],requestId="undo-both")
        assert undone["ok"] and receipt["clipId"] not in dump(),undone
        print("PASS atomic attach, reject and undo")
    finally:
        mcp.close()

if __name__=="__main__":
    if len(sys.argv)>3:
        exercise(*(Path(a).resolve() for a in sys.argv[1:4]))
    else:
        with tempfile.TemporaryDirectory() as tmp:
            exercise(Path(sys.argv[1]).resolve(),Path(sys.argv[2]).resolve(),Path(tmp))
