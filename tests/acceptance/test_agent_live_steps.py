"""Two real, independently committed shots in the same editor, via MCP or CLI."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

from test_agent_workspace import wait_for
from test_reference_breakdown import McpClient


def exercise(package, output, mode, desktop):
    output.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix=mode+"-", dir=output)).resolve()
    print("evidence", root, flush=True)
    os.environ.update(MANDUO_TEST_ROOT=str(root), QT_LOGGING_TO_CONSOLE="1",
                      QT_QPA_PLATFORM="windows" if desktop else "offscreen", QT_QUICK_BACKEND="software")
    folder = root / "素材"
    folder.mkdir()
    for i, pattern in enumerate(("testsrc2", "smptebars")):
        subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", f"{pattern}=size=320x180:rate=25",
                        "-f", "lavfi", "-i", f"sine=frequency={440+i*220}:sample_rate=48000",
                        "-t", "3", "-c:v", "libx264", "-c:a", "aac", str(folder / f"take{i}.mp4")], check=True)
    log = (root / "editor.log").open("wb")
    editor = subprocess.Popen([str(package / "manduo-app.exe"), "--record-live-test"], cwd=package,
                              stdout=log, stderr=subprocess.STDOUT)
    client = McpClient(str(package / "manduo-mcp.exe"))
    project = "-"
    trace = (root / "calls.jsonl").open("w", encoding="utf-8")

    def cli(command, data):
        p = subprocess.run([str(package/"manduo-cli.exe"), *command, project, "-"], input=json.dumps(data),
                           capture_output=True, text=True, encoding="utf-8", timeout=90, cwd=package)
        assert p.stdout, p.stderr[-400:]
        return json.loads(p.stdout)

    def call(name, args, ok=True):
        if mode=="mcp":
            reply = client.call("manduo_"+name, args)
        else:
            reply = cli(["call", "manduo_"+name], args)
        print(json.dumps(dict(ms=time.time_ns()//1000000, action=name,
                              **{k:reply[k] for k in ("ok","revision","eventSeq","receiptId","code") if k in reply})),
              file=trace, flush=True)
        assert reply.get("ok", True)==ok, (name, str(reply)[:480])
        return reply

    def current():
        assert editor.poll() is None, editor.returncode
        return next((w for w in call("list_workspaces", {})["workspaces"] if w["pid"]==editor.pid), None)

    try:
        window=wait_for(current)
        key=dict(workspaceId=window["workspaceId"], importId="coast")
        args=dict(**key,directory=str(folder))
        info=call("import_directory",args)
        assert call("import_status",key)["projectId"]==info["projectId"]
        assert call("import_directory",args)["path"]==info["path"]
        call("import_directory",dict(args,directory=str(root)),False)
        project=info["path"]
        items=call("list_assets",{})["items"]
        assert len(items)==2
        start=info["runStart"]
        call("run_start",dict(start,workspaceId="invalid"),False)
        started=call("run_start",start)
        rid=started["run"]["runId"]
        bind=dict(runId=rid)
        state=call("run_status",dict(bind,bind=True))
        assert state["visibility"]=="live" and started["workspaceId"]==window["workspaceId"]
        sid=info["sequenceId"]
        rev=info["revision"]
        for i,item in enumerate(items):
            asset=item["assetVersionId"]
            call("read_source_frames",dict(assetVersionId=asset,frames=[0,12],contactSheet=True))
            target=dict(assetVersionId=asset,sourceStart=dict(pts=0,timeBase=item["timeBase"]),
                        sourceEnd=dict(pts=item["timeBase"]["den"],timeBase=item["timeBase"]))
            call("run_observe",dict(bind,observation=dict(target=dict(target,action="select"))))
            op=dict(target,op="insertClip",clipId=f"take-{i}",trackId="V1",timeline=dict(begin=i*25,end=i*25+25))
            batch=dict(bind,projectId=info["projectId"],sequenceId=sid,requestId=f"shot-{i}",
                       expectedRevision=rev,operations=[op])
            if not i:
                bad=dict(batch,requestId="reject",operations=[dict(op,trackId="no-such-track")])
                call("preview_edit",dict(batch=bad),False)
                assert current()["revision"]==rev
            if mode=="mcp":
                preview=call("preview_edit",dict(batch=batch))
                assert current()["revision"]==rev
                result=call("commit_edit",dict(previewRef=preview["previewRef"]))
            else:
                steps=[dict(name="manduo_run_status",arguments=dict(bind,bind=True)),
                       dict(name="manduo_preview_edit",arguments=dict(batch=batch)),
                       dict(name="manduo_commit_edit",arguments={},usePreviousRef=True)]
                answer=cli(["batch"],steps)
                assert answer["ok"],str(answer["results"][-1])[:380]
                result=answer["results"][-1]
                print(json.dumps(dict(ms=time.time_ns()//1000000,action="batch",receiptId=result["receiptId"])),file=trace)
            rev+=1
            assert result["revision"]==rev
            assert call("commit_edit",dict(batch=batch))["receiptId"]==result["receiptId"]
            status=call("run_status",bind)
            seq=status["lastCommit"]["eventSeq"]
            wait_for(lambda: current()["presentedCursor"]>=seq,20)
            assert current()["displayedRevision"]==rev
        summary=dict(sequenceId=sid,summaryOnly=True)
        timeline=call("dump_sequence",summary)["sequence"]
        assert timeline["endFrame"]==50
        for tracks in ("videoTracks","audioTracks"):
            assert sum(t["clipCount"] for t in timeline[tracks])==2
        call("run_finish",bind)
        final=call("run_status",bind)
        phases=[e["phase"] for e in final["events"]]
        assert phases.count("committed")==2 and phases.count("preview")==3 and phases.count("observe")==2,phases
        assert final["run"]["status"]=="completed"
        assert [e["eventSeq"] for e in final["events"]]==list(range(1,len(phases)+1))
        call("open_project",dict(path=project))
        assert call("dump_sequence",summary)["sequence"]==timeline
        print("PASS", mode, phases, "50 frames, 2+2 clips, replay and reopen", flush=True)
    finally:
        client.close()
        editor.terminate()
        editor.wait(timeout=10)
        log.close()
        trace.close()
    recording=(root/"editor.log").read_text(encoding="utf8",errors="replace").splitlines()
    frames=[line.split() for line in recording if line.startswith("[live-frame]")]
    for event in final["events"]:
        if event["phase"] not in ("observe","preview","committed"): continue
        captured=[f for f in frames if int(f[3])==event["eventSeq"]]
        assert captured and all(int(f[-1])==event["revision"] for f in captured), (event["eventSeq"], captured)
    encode_recording(root,frames)


def encode_recording(root,frames):
    # Only include frames acknowledged after the JPEG was completely saved.
    listing=root/"frames.ffconcat"
    with listing.open("w",encoding="ascii") as out:
        print("ffconcat version 1.0",file=out)
        for i,row in enumerate(frames):
            name=row[1]
            assert name==f"{i:05d}.jpg" and (root/"frames"/name).read_bytes().endswith(b"\xff\xd9")
            print("file frames/"+name,file=out)
            if i+1<len(frames):
                print("duration",(int(frames[i+1][2])-int(row[2]))/1000,file=out)
    subprocess.run(["ffmpeg","-v","error","-xerror","-f","concat","-i",str(listing),
                    "-vf","pad=ceil(iw/2)*2:ceil(ih/2)*2","-pix_fmt","yuv420p","-c:v","libx264",
                    "-threads","2","-preset","veryfast","-fps_mode","vfr",str(root/"window.mp4")],check=True)


if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("package",type=Path)
    p.add_argument("out",type=Path)
    p.add_argument("--desktop",action="store_true")
    p.add_argument("--mode",choices=("mcp","cli","both"),default="both")
    args=p.parse_args()
    for mode in (("mcp","cli") if args.mode=="both" else [args.mode]):
        exercise(args.package.resolve(),args.out,mode,args.desktop)
