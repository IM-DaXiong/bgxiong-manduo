"""Compare complete, real stdio workflows. No production projects, credentials or live services.

--manifest JSON specifies an unused absolute output directory, absolute media path,
mediaSha256, load label, and builds B0/B1/C, each with exe, sha256 and cliSha256.
The input must be a 320x180, 25 fps synthetic testsrc2 video with 50 frames.
R2 manifests include R1 and routeSet ("native" or "adaptive"). Both run the
same ten tasks. The adaptive variant requires online status for the matched
assets and compares a script, four native reads and reuse of known input.
"""
import argparse
from contextlib import ExitStack
import hashlib
import json
from math import ceil, isfinite
from pathlib import Path
from statistics import median
import subprocess
from time import perf_counter
from uuid import uuid4

from test_python_program import Client, PRE, TARGET, test_env
from program_pairs import batch, clip


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def validate(cfg):
    builds = {"B0", "B1", "C"}
    if "routeSet" in cfg:
        check(cfg["routeSet"] in ("native", "adaptive"), "unknown route set")
        builds.add("R1")
    check(set(cfg["builds"]) == builds, "all builds required")
    check(digest(Path(cfg["media"])) == cfg["mediaSha256"], "fixture changed")
    for value in cfg["builds"].values():
        path = Path(value["exe"])
        check(path.is_absolute() and path.name == "manduo-mcp.exe", "invalid path")
        check(digest(path) == value["sha256"] and
              digest(path.with_name("manduo-cli.exe")) == value["cliSha256"], "build changed")


def validate_records(rows, names, pairs, key):
    expected = [(phase, index, name)
                for phase,count in (("cold",pairs), ("preheat",3), ("warm",pairs))
                for index in range(count)
                for name in names[index % len(names):] + names[:index % len(names)]]
    check([(r["phase"],r["index"],r[key]) for r in rows] == expected, "invalid pairing or order")
    check(all(r["ok"] and isfinite(r["ms"]) and r["ms"] > 0 for r in rows), "failed row")
    check(len({r["rulesRev"] for r in rows}) == 1, "rules changed")
    for name in names:
        check(len({r["catalogRev"] for r in rows if r[key] == name}) == 1, "catalog changed")
    if key == "build":
        for pos,row in enumerate(rows):
            check(row["revision"] == 1 + 2 * (pos // len(names)), "revision drift")
            check(row["images"] == rows[pos - pos % len(names)]["images"], "different frames")
            check(list(row["taskMs"]) == ["connection","three","missing","status","review",
                  "tracks","summary","dependent","edit","detail"], "task set or order changed")
            check(all(isfinite(v) and v > 0 for v in row["taskMs"].values()), "invalid task time")


class Work(Client):
    def __init__(self, exe, root):
        self.project = root/"project"
        self.calls = self.received = 0
        super().__init__(exe, root)

    def rpc(self, method, **params):
        self.calls += 1
        reply = super().rpc(method, **params)
        self.received += len(json.dumps(reply, ensure_ascii=False, separators=(",", ":")).encode())
        return reply

    def init(self):
        self.rpc("initialize", protocolVersion="2025-06-18", capabilities={})
        check(len(self.rpc("tools/list")["tools"]) == 5, "unexpected tools")
        self.refresh()
        self.open()

    def open(self):
        self.native("open_project", path=str(self.project))
        self.refresh()

    def three(self):
        steps = [dict(id="status", op="manduo_project_status", args={}),
                 dict(id="project", op="manduo_dump_sequence", args={"sequenceId":"seq-1"}),
                 dict(id="conn", op="manduo_connection_status", args={})]
        return self.call("read", dict(programVersion=1, programId=uuid4().hex,
            catalogRev=self.version["catalogRev"], rulesRev=self.version["rulesRev"], steps=steps,
            **{"return":[{"$ref":v} for v in ("status#/projectId","status#/revision",
                 "status#/sequences","project#/sequence","conn#/serverId")]}), "succeeded")["output"]

    def sequence(self, **kw):
        value = self.native("dump_sequence", sequenceId="seq-1", **kw)
        check(not value["sfxReviewRequired"], "unexpected sfx")
        return value["sequence"]

    def edit(self, request, revision, left, right, offset):
        a = clip(left, offset, offset+10, 0)
        b = dict(clip(right, offset+10, offset+20, 10), trackId="V2")
        plan = dict(batch(request, revision, a, b), projectId="PY31")
        pre = self.native("preview_edit", batch=plan)
        check(self.native("project_status")["revision"] == revision, "preview changed revision")
        return self.native("commit_edit", previewRef=pre["previewRef"])


def prepare(exe, root, source):
    root.mkdir()
    dest = root/"source.mp4"
    dest.write_bytes(source.read_bytes())
    subprocess.run([exe.with_name("manduo-cli.exe"),"create",root/"project","PY31"],
                   env=test_env(root), check=True, stdout=-1, timeout=30)
    with Work(exe, root) as c:
        c.native("import_asset", assetVersionId="camera", alias="input", mediaPath=str(dest))
        c.native("import_asset", assetVersionId="lost", alias="missing", mediaPath=str(root/"absent.mp4"))
        result = c.edit("seed",0,"a","b",0)
        check(result["revision"] == 1, "seed")


def bounds(seq):
    return [(t["trackId"], item["clipId"], item["assetVersionId"], item["timeline"]["begin"],
             item["timeline"]["end"]) for t in seq["videoTracks"] for item in t["clips"]]


BASE = [("V1","a","camera",0,10),("V2","b","camera",10,20)]


def workflow(c, revision, row, adaptive=False):
    timing = row["taskMs"] = {}
    def timed(key, fn):
        before = perf_counter()
        value = fn()
        timing[key] = (perf_counter()-before)*1000
        return value

    check(timed("connection",lambda:c.native("connection_status"))["serverId"]=="bgxiong-manduo","server")
    pid, rev, names, seq, server = timed("three", c.three)
    check([pid,rev,names,server] == ["PY31",revision,["seq-1"],"bgxiong-manduo"] and bounds(seq)==BASE,
          "three-read result")
    def missing():
        page = c.native("list_assets",limit=200)
        check(page["total"] == 2 and page["offlineCount"] == 1 and not page["nextCursor"],"coverage")
        return sorted(x["assetVersionId"] for x in page["items"] if not x["online"])
    check(timed("missing", missing) == ["lost"],"missing")
    check(timed("status",lambda:c.native("project_status"))["revision"] == revision,"revision")

    def inspect():
        sheet = c.native("review_program_frames",sequenceId="seq-1",frames=[1,11],
                         contactSheet=True,maxDimension=320,format="png")
        check(sheet["revision"]==revision and Path(sheet["contactSheetPath"]).is_file(),"contact sheet")
        frames=sheet["artifacts"]
        check([a["frame"] for a in frames]==[1,11],"frames")
        focus = c.native("review_program_frames",sequenceId="seq-1",frames=[11],maxDimension=320,format="png")
        check(focus["revision"]==revision and focus["artifacts"][0]["frame"]==11,"focus")
        ids=[digest(Path(a["path"])) for a in frames]
        check(ids[0]!=ids[1] and ids[1]==digest(Path(focus["artifacts"][0]["path"])),"frame content")
        return ids
    row["images"]=timed("review",inspect)
    subset=timed("tracks",lambda:c.sequence(trackIds=["A2","V2","V1"]))
    check(bounds(subset)==BASE and [x["trackId"] for x in subset["audioTracks"]]==["A2"],"track projection")
    summary=timed("summary",lambda:c.sequence(summaryOnly=True))
    check(summary["endFrame"]==20 and summary["revision"]==revision,"summary")
    def follow():
        tracks=[t["trackId"] for t in summary["videoTracks"] if t["clips"]]
        a=c.sequence(trackIds=tracks)
        return sorted({key for *_,key,begin,end in bounds(a) if end > 8 and begin < 12})
    if adaptive:
        mode = row["build"].partition("-")[2]
        calls = c.calls
        def branch():
            if mode != "reuse":
                return dependent(c, mode == "script")
            # The same revision was already read, and nothing was written since then.
            check(subset["revision"] == summary["revision"] == revision, "stale reuse")
            wanted = [t["trackId"] for t in summary["videoTracks"] if t["clips"]]
            ids = sorted({key for *_, key, begin, end in bounds(subset) if end > 8 and begin < 12})
            online = [[key, c.native("asset_detail", assetVersionId=key)["online"]] for key in ids]
            return [rev, subset["revision"], wanted, online]
        check(timed("dependent", branch) == [revision, revision, ["V1","V2"], [["camera", True]]],
              "adaptive selection")
        row["branchRPC"] = c.calls - calls
        check(row["branchRPC"] == (1 if mode in ("script","reuse") else 4), "unexpected calls")
    else:
        check(timed("dependent",follow)==["camera"],"conditional selection")

    def edit():
        tag=uuid4().hex
        receipt=c.edit(tag,revision,"c","d",20)
        check(receipt["revision"]==revision+1,"write")
        c.open()
        check(bounds(c.sequence()) == [BASE[0],("V1","c","camera",20,30),BASE[1],
                                        ("V2","d","camera",30,40)],"reopen")
        undo=c.native("undo",undoToken=receipt["undoToken"],requestId="undo-"+tag)
        check(undo["revision"]==revision+2 and bounds(c.sequence())==BASE,"undo")
    timed("edit",edit)
    check(timed("detail",lambda:c.native("asset_detail",assetVersionId="camera"))["online"],"detail")


# Used only for explicit script diagnostics and the separate R2 adaptive workload.
# Read the historical clients through their original native calls, not a simulated Python SDK.
DEPENDENT = PRE + """state = ops.manduo_project_status()
    name = state['sequences'][0]
    summary = ops.manduo_dump_sequence(sequenceId=name, summaryOnly=True)['sequence']
    wanted = [t['trackId'] for t in summary['videoTracks'] if t['clips']]
    data = ops.manduo_dump_sequence(sequenceId=name, trackIds=wanted)['sequence']
    ids = sorted({item['assetVersionId'] for t in data['videoTracks'] for item in t['clips']
                  if item['timeline']['end'] > 8 and item['timeline']['begin'] < 12})
    result = [[key, ops.manduo_asset_detail(assetVersionId=key)['online']] for key in ids]
    return_result([state['revision'], data['revision'], wanted, result])"""


def dependent(client, script):
    if script:
        p = client.script(uuid4().hex, DEPENDENT, TARGET)
        result = client.call("read", p, "succeeded")
        check(len(result["steps"]) == 4, "unexpected operation count")
        return result["output"]
    state = client.native("project_status")
    name = state["sequences"][0]
    summary = client.native("dump_sequence", sequenceId=name, summaryOnly=True)["sequence"]
    wanted = [t["trackId"] for t in summary["videoTracks"] if t["clips"]]
    data = client.native("dump_sequence", sequenceId=name, trackIds=wanted)["sequence"]
    ids = sorted({key for *_, key, begin, end in bounds(data) if end > 8 and begin < 12})
    result = [[key, client.native("asset_detail", assetVersionId=key)["online"]] for key in ids]
    return [state["revision"], data["revision"], wanted, result]


class PythonWork(Work):
    def init(self):
        Client.init(self)
        self.open()
        check(self.version["python"]["ready"], "runtime not ready")


def dynamic(cfg, pairs):
    validate(cfg)
    out = Path(cfg["output"])
    check(pairs > 0 and out.is_absolute(), "input")
    out.mkdir(parents=True, exist_ok=False)
    (out/"inputs.json").write_text(json.dumps(cfg, indent=2), encoding="utf8")
    paths = {k: Path(v["exe"]) for k,v in cfg["builds"].items()}
    names = ["B0-native", "B1-native", "B1-script", "C-native", "C-script"]
    for name in names:
        prepare(paths[name.split("-")[0]], out/name, Path(cfg["media"]))

    def open_client(name, lease):
        exe = paths[name.split("-")[0]]
        kind = PythonWork if name.endswith("-script") else Work
        client = lease.enter_context(kind(exe, out/name))
        if name.endswith("-script"):
            check(client.version["python"]["ready"], "runtime not ready")
        return client

    records = []
    with (out/"raw.jsonl").open("x", encoding="utf8") as stream, ExitStack() as stack:
        clients = {}
        for phase, count in (("cold", pairs), ("preheat", 3), ("warm", pairs)):
            if phase == "preheat":
                clients = {name: open_client(name, stack) for name in names}
            for i in range(count):
                n = i % len(names)
                for name in names[n:] + names[:n]:
                    row = dict(mode=name, phase=phase, index=i, ok=False)
                    start = perf_counter()
                    try:
                        with ExitStack() as lease:
                            client = clients.get(name) or open_client(name, lease)
                            if clients:
                                client.calls = client.received = 0
                            actual = dependent(client, name.endswith("-script"))
                            check(actual == [1,1,["V1","V2"],[["camera",True]]], "result mismatch")
                            row.update(calls=client.calls, resultBytes=client.received,
                                       rulesRev=client.version["rulesRev"], catalogRev=client.version["catalogRev"])
                            row["ok"] = True
                    finally:
                        row["ms"] = (perf_counter() - start) * 1000
                        print(json.dumps(row), file=stream, flush=True)
                        records.append(row)
    validate(cfg)
    validate_records(records, names, pairs, "mode")
    results = {}
    for phase in ("cold","warm"):
        results[phase] = {}
        for name in names:
            ms = sorted(r["ms"] for r in records if r["phase"] == phase and r["mode"] == name)
            check(len(ms) == pairs, "incomplete")
            results[phase][name] = [median(ms), ms[ceil(.95*pairs)-1] if pairs >= 30 else None, max(ms)]
    (out/"summary.json").write_text(json.dumps(results, indent=2), encoding="utf8")
    print(json.dumps(results))
    return 0


def run(cfg, pairs):
    validate(cfg)
    out=Path(cfg["output"])
    check(out.is_absolute() and pairs>0 and cfg["load"],"manifest")
    out.mkdir(parents=True,exist_ok=False)
    adaptive = cfg.get("routeSet") == "adaptive"
    names = ["B0","B1","R1","C"] if "routeSet" in cfg else ["B0","B1","C"]
    if adaptive:
        names += ["B0-reuse","B1-script","R1-script","C-script","C-reuse"]
    paths={name:Path(cfg["builds"][name.split("-")[0]]["exe"]) for name in names}
    def open_client(name):
        kind = PythonWork if name.endswith("-script") else Work
        return kind(paths[name],out/name)
    (out/"inputs.json").write_text(json.dumps(cfg,indent=2),encoding="utf8")
    for k,exe in paths.items():
        prepare(exe,out/k,Path(cfg["media"]))
    records=[]
    with (out/"raw.jsonl").open("x",encoding="utf8") as stream, ExitStack() as stack:
        clients={}
        rev=1
        for phase, count in (("cold",pairs),("preheat",3),("warm",pairs)):
            if phase=="preheat":
                clients={k:stack.enter_context(open_client(k)) for k in names}
            for i in range(count):
                images=None
                shift = i % len(names)
                for k in names[shift:]+names[:shift]:
                    row=dict(build=k,phase=phase,index=i,revision=rev,ok=False)
                    start=perf_counter()
                    try:
                        with ExitStack() as lease:
                            c=clients[k] if clients else lease.enter_context(open_client(k))
                            if clients:
                                c.calls=c.received=0
                            row.update(rulesRev=c.version["rulesRev"],catalogRev=c.version["catalogRev"])
                            workflow(c,rev,row,adaptive)
                            row.update(calls=c.calls,resultBytes=c.received)
                        check(images is None or images==row["images"],"paired frame mismatch")
                        images=row["images"]
                        row["ok"]=True
                    except Exception as err:
                        row["error"]=type(err).__name__
                        raise
                    finally:
                        row["ms"]=(perf_counter()-start)*1000
                        print(json.dumps(row),file=stream,flush=True)
                        records.append(row)
                rev+=2
    validate(cfg)
    summary = summarize(records, names, pairs)
    (out/"summary.json").write_text(json.dumps(summary,indent=2),encoding="utf8")
    print(json.dumps(summary))
    return int("FAIL" in (summary["mixedTimeOnly"], summary["equalWeightP95"],
                          summary.get("adaptiveTimeOnly")))


def summarize(records, names, pairs):
    validate_records(records, names, pairs, "build")
    summary={}
    equal = {}
    originals = [k for k in ("B0","B1","R1") if k in names]
    for phase in ("cold","warm"):
        values=summary[phase]={}
        for k in names:
            group=[r for r in records if r["phase"]==phase and r["build"]==k]
            total=sorted(r["ms"] for r in group)
            values[k]=dict(p50=median(total),p95=total[ceil(pairs*.95)-1] if pairs>=30 else None,
                           maximum=total[-1],taskMedian={key:median(r["taskMs"][key] for r in group)
                                                        for key in group[0]["taskMs"]})
            if pairs>=30:
                values[k]["taskP95"]={key:sorted(r["taskMs"][key] for r in group)[ceil(pairs*.95)-1]
                                      for key in group[0]["taskMs"]}
        if pairs>=30:
            for old in originals:
                prior=values[old]["taskP95"]
                equal[phase+"-"+old]=sum(values["C"]["taskP95"][k]/v-1 for k,v in prior.items())/len(prior)
    ok=pairs>=30 and all(result["C"][stat]<=result[old][stat] for result in summary.values()
                         for old in originals for stat in ("p50","p95"))
    summary["mixedTimeOnly"]="NOT_RUN" if pairs<30 else "PASS" if ok else "FAIL"
    summary["equalWeightChange"]=equal
    summary["equalWeightP95"]="NOT_RUN" if pairs<30 else "PASS" if max(equal.values())<=.05 else "FAIL"
    if "C-script" in names:
        # Local wall time only. Do not add simulated model or network delay.
        comparators = originals + ["B0-reuse", "B1-script", "R1-script"]
        passed = pairs >= 30 and all(summary[phase]["C-script"][stat] <= summary[phase][old][stat]
                                     for old in comparators for phase in ("cold","warm") for stat in ("p50","p95"))
        summary["adaptiveTimeOnly"] = "NOT_RUN" if pairs < 30 else "PASS" if passed else "FAIL"
        for phase in ("cold", "warm"):
            values = summary[phase]
            extra = values["C-script"]["p50"] - values["B0"]["p50"]
            values["extraMsVsB0"] = extra
            values["breakEvenPerSavedRpcMs"] = max(0, extra / 3)
            values["extraMsVsB0Reuse"] = values["C-script"]["p50"] - values["B0-reuse"]["p50"]
    return summary


if __name__=="__main__":
    ap=argparse.ArgumentParser()
    ap.add_argument("--manifest",type=Path,required=True)
    ap.add_argument("--pairs",type=int,default=30)
    ap.add_argument("--dynamic", action="store_true", help="run the separate four-call script comparison")
    args=ap.parse_args()
    measure = dynamic if args.dynamic else run
    raise SystemExit(measure(json.loads(args.manifest.read_text(encoding="utf-8-sig")),args.pairs))
