"""Measure feedback with an empty queue. The reader timestamps real captured frames."""
import json
import os
from pathlib import Path
import statistics
import subprocess
import sys
import tempfile
import time

from test_agent_workspace import McpClient, wait_for


def measure(package, out, mode, index):
    out.mkdir(exist_ok=True, parents=True)
    root=Path(tempfile.mkdtemp(prefix=f"timing-{mode}-{index}-",dir=out)).resolve()
    os.environ.update(MANDUO_TEST_ROOT=str(root),QT_QPA_PLATFORM="offscreen",
                      QT_QUICK_BACKEND="software",QT_LOGGING_TO_CONSOLE="1")
    client=McpClient(str(package/"manduo-mcp.exe"))
    project=root/"project"
    create=client.call("manduo_create_project",dict(projectId="latency",path=str(project)))
    assert create["ok"],create
    with (root/"editor.log").open("wb") as output, (root/"editor.log").open("rb") as log:
        editor=subprocess.Popen([str(package/"manduo-app.exe"),"--record-live-test","--open",str(project)],
                                cwd=package,stdout=output,stderr=subprocess.STDOUT)
        try:
            def current():
                assert editor.poll() is None
                return next((w for w in client.call("manduo_list_workspaces",{})["workspaces"]
                             if w["pid"]==editor.pid and w["projectId"]=="latency"),None)

            def invoke(name,**params):
                if mode=="mcp":
                    result=client.call("manduo_"+name,params)
                else:
                    proc=subprocess.run([str(package/"manduo-cli.exe"),"call","manduo_"+name,str(project),"-"],
                                        input=json.dumps(params).encode(),capture_output=True,timeout=15,cwd=package)
                    result=json.loads(proc.stdout)
                assert result["ok"],result
                return result

            start=invoke("run_start",skillId="qa",skillVersion="1",skillDigest="sha256:qa",
                         workspaceId=wait_for(current)["workspaceId"],sequenceId="seq-1")
            rid=start["run"]["runId"]
            timings=[]
            for i in range(17):
                begin=time.perf_counter()
                event=invoke("run_observe",runId=rid,observation={"note":f"Review {i+1}"})
                ack=time.perf_counter()
                seq=event["eventSeq"]
                while True:
                    line=log.readline()
                    if line.startswith(b"[live-frame]") and f" {seq} observe ".encode() in line:
                        frame=time.perf_counter()
                        break
                    assert time.perf_counter()-begin<5,seq
                    if not line:
                        time.sleep(.003)
                wait_for(lambda: current()["presentedCursor"]>=seq)
                timings.append(dict(seq=seq,call=begin,ack=ack,frame=frame,shown=time.perf_counter()))
            invoke("run_finish",runId=rid)
            (root/"times.json").write_text(json.dumps(timings),encoding="utf8")
            return [round((t["frame"]-t["ack"])*1000,1) for t in timings]
        finally:
            client.close()
            editor.terminate()
            editor.wait(timeout=10)


if __name__=="__main__":
    package,out=[Path(x).resolve() for x in sys.argv[1:3]]
    for mode in ("mcp","cli"):
        times=[]
        for i in range(3):
            times.extend(measure(package,out,mode,i))
        p95=statistics.quantiles(times,n=100,method="inclusive")[94]
        print(mode,len(times),"ack-to-captured-frame ms p95",round(p95,1),"max",max(times),flush=True)
        assert p95<=500
