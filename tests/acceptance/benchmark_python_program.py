"""Single synthetic-project microbenchmark. No model calls, no network or writes after creation.

Usage: python -B tests/acceptance/benchmark_python_program.py <3a51c23 mcp> <new mcp> <new output> [--full]
Set BGXIONG_CREATOR_DATA_ROOT to a managed runtime tree. Baseline DLLs must be on PATH.
"""
from contextlib import ExitStack
import hashlib
import json
import math
import os
from pathlib import Path
from statistics import median
import subprocess
import sys
from time import perf_counter
from uuid import uuid4

from test_python_program import Client, PRE, TARGET, test_env

STEPS = [dict(id="status",op="manduo_project_status",args={}),
         dict(id="project",op="manduo_dump_sequence",args={"sequenceId":"seq-1"}),
         dict(id="conn",op="manduo_connection_status",args={})]
OUT = [{"$ref":"status#/projectId"},{"$ref":"status#/revision"},{"$ref":"status#/sequences"},
       {"$ref":"project#/sequence"},{"$ref":"conn#/serverId"}]
SCRIPT = PRE + """r=batch(i['steps'])
    s=r['status']
    return_result([s['projectId'],s['revision'],s['sequences'],r['project']['sequence'],r['conn']['serverId']])"""
BASELINE, CANDIDATE, ROOT = (Path(arg).resolve() for arg in sys.argv[1:4])
ROOT.mkdir(parents=True, exist_ok=False)
PROJECT = ROOT/"synth"
subprocess.run([CANDIDATE.with_name("manduo-cli.exe"),"create",PROJECT,"PY31"], env=test_env(ROOT), check=True, stdout=-1)
records = []
def tracks(kind, count):
    return [dict(trackId=kind[0].upper()+str(i+1), index=i, kind=kind, clips=[], gainDb=0.0,
                 hidden=False, locked=False, muted=False, name="", pan=0.0, solo=False, target=False)
            for i in range(count)]


# The fixture is created by manduo-cli. Neither measured route is the oracle.
expected = ["PY31", 0, ["seq-1"],
            dict(sequenceId="seq-1", name="Sequence 1", revision=0, width=1920, height=1080,
                 frameRate=dict(num=25,den=1), colorSpace="Rec.709", audioChannels=2,
                 audioSampleRate=48000, videoTracks=tracks("video",2), audioTracks=tracks("audio",3),
                 adjustments=[], captions=[], markers=[], masterGainDb=0.0, nested=[]),
            "bgxiong-manduo"]
modes = ["json-baseline","json-new","python-new"]


class Audit(Client):
    def init(self):
        self.rpc("initialize", protocolVersion="2025-06-18", capabilities={})
        assert len(self.rpc("tools/list")["tools"]) == 5
        self.refresh()
        self.native("open_project",path=str(PROJECT))
        self.refresh()

    def rpc(self,method,**params):
        start=perf_counter()
        result=super().rpc(method,**params)
        self.ms=(perf_counter()-start)*1000
        self.size=len(json.dumps(result,ensure_ascii=False,separators=(",",":")).encode())
        return result


def start(mode,stack):
    before=perf_counter()
    c=stack.enter_context(Audit(BASELINE if mode==modes[0] else CANDIDATE,ROOT))
    c.open_ms=(perf_counter()-before)*1000
    return c


def record(mode,client,phase,i):
    before=perf_counter()
    key=uuid4().hex
    if mode==modes[2]:
        p=client.script(key,SCRIPT,TARGET,inputs={"steps":STEPS})
    else:
        p=dict(programVersion=1,programId=key,catalogRev=client.version["catalogRev"],
               rulesRev=client.version["rulesRev"],steps=STEPS,**{"return":OUT})
    body=client.call("read",p,"succeeded")
    out=body["output"]
    assert out[:3]==["PY31",0,["seq-1"]] and out[-1]=="bgxiong-manduo",out
    assert out==expected,(out,expected)
    row=dict(mode=mode,phase=phase,iteration=i,ms=(perf_counter()-before)*1000,lastRpcMs=client.ms,
             startAndOpenMs=client.open_ms if phase=="cold" else 0,
             resultBytes=client.size,steps=len(body["steps"]),catalogRev=client.version["catalogRev"],
             rulesRev=client.version["rulesRev"])
    if phase=="cold":
        row["totalMs"]=row["ms"]+row["startAndOpenMs"]
    records.append(row)
    with (ROOT/"raw.jsonl").open("a",encoding="utf8") as f:
        f.write(json.dumps(row)+"\n")


cold_count=30 if "--full" in sys.argv[4:] else 3
for i in range(cold_count):
    k=i%3
    for mode in modes[k:]+modes[:k]:
        with ExitStack() as stack:
            record(mode,start(mode,stack),"cold",i)
with ExitStack() as stack:
    clients={mode:start(mode,stack) for mode in modes}
    for i in range(33):
        k=i%3
        for mode in modes[k:]+modes[:k]:
            record(mode,clients[mode],"preheat" if i<3 else "warm",i)
summary={"exe":[hashlib.sha256(p.read_bytes()).hexdigest() for p in [BASELINE,CANDIDATE]],"fixture":"PY31 seq-1 rev0",
         "cpu":os.environ.get("PROCESSOR_IDENTIFIER"),"coldCount":cold_count,"warmCount":30,"data":[]}
for mode in modes:
    cold=[r for r in records if r["phase"]=="cold" and r["mode"]==mode]
    warm=[r for r in records if r["phase"]=="warm" and r["mode"]==mode]
    ms=sorted(r["ms"] for r in warm)
    cold_ms=sorted(r["ms"] for r in cold)
    summary["data"].append(dict(mode=mode,coldReadMedian=median(cold_ms),
            coldReadP95=cold_ms[math.ceil(cold_count*.95)-1] if cold_count>=30 else None,
            coldReadMax=max(cold_ms),
            coldStartAndOpenMedian=median(r["startAndOpenMs"] for r in cold),
            warmMedian=median(ms),warmP95=ms[math.ceil(len(ms)*.95)-1],warmMax=max(ms),
            resultBytesMedian=median(r["resultBytes"] for r in warm)))
(ROOT/"summary.json").write_text(json.dumps(summary,indent=2),encoding="utf8")
print(json.dumps(summary))
