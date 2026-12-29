"""Local, non-generating checks. Optional delivered directory verifies a separate real GUI run."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def rows(path):
    return [json.loads(s) for s in path.read_bytes().splitlines()]


def negative(cli):
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        source = root / "input.mp4"
        source.write_bytes(b"invalid")
        args = dict(source=str(source), output=str(root / "result"), brief="自动配音配乐")
        env = dict(os.environ, BGXIONG_CREATOR_CLI=str(cli), BGXIONG_CREATOR_DATA_ROOT=work)
        for extra, why in [({"chosen": 1}, "只接受"), ({"selection": {}}, "只接受"),
                           ({"brief": ""}, "请选择"), ({"output": work}, "新输出目录"), ({}, "运行时")]:
            run = subprocess.run([cli, "auto-audio"], input=json.dumps(dict(args, **extra)).encode(),
                                 capture_output=True, env=env, timeout=20)
            reply = json.loads(run.stdout.splitlines()[-1])
            assert run.returncode and not reply["ok"] and why in reply["error"], reply
            assert not (root/"result"/"takes").exists()
            if extra:
                assert not (root/"result").exists()
    print("PASS input ownership, no overwrite, missing runtime refused")


def verify(root):
    log = rows(root / "events.jsonl")
    assert log[-1]["event"] == "delivery"
    data = log[-1]["data"]
    assert digest(root/"成片.mp4") == data["sha256"]
    assert (root/"漫朵工程"/"project.manduo").is_file()
    request, = (r["data"] for r in log if r["event"] == "request")
    assert digest(Path(request["source"])) == request["sourceSha256"]
    decision = [r["data"] for r in log if r["event"] == "decision"]
    inputs = [r["data"] for r in log if r["event"] == "inference"]
    assert [d["phase"] for d in decision] == [i["phase"] for i in inputs]
    assert decision[0]["phase"] == "plan" and decision[-1]["phase"] == "final"
    assert decision[-1]["result"]["verdict"] == "pass"
    assert all(i["model"] and i["imageSha256"] for i in inputs)
    assert all(len(i["audio"]) == {"final":1,"follow":3}.get(i["phase"],2) for i in inputs[1:])
    def events(name):
        return [r["data"] for r in log if r["event"] == name]
    approved, = events("approvedPlan")
    visual = events("plotInput")
    checked = events("plotDecision")
    assert [(v["phase"], v["round"]) for v in visual] == [(v["phase"], v["round"]) for v in checked]
    blind = visual[0]
    assert blind["phase"] == "observe" and request["source"] not in blind["prompt"]
    assert request["brief"] not in blind["prompt"] and len(blind["frames"]) >= 2
    frames = [f["frame"] for f in blind["frames"]]
    assert frames == sorted(set(frames)) and frames[0] == 0 and frames[-1] == request["media"]["frames"]-1
    assert set(checked[0]["result"]["frames"]) == {f["id"] for f in blind["frames"]}
    audits = [item for item in visual if item["phase"]=="check"]
    assert audits and all(item["frames"]==blind["frames"] and len(item["sheet"]["sha256"])==64 for item in audits)
    gates = events("plotGate")
    assert 1 <= len(gates) <= 3 and gates[-1]["passed"] and not gates[-1]["issues"]
    assert all(not g["passed"] and g["issues"] for g in gates[:-1])
    rewrites = [v for v in checked if v["phase"] in ("rewrite","rescore")]
    assert len(rewrites) == len(gates)-1
    focus, = events("plotFocus")
    observed = checked[0]["result"]
    assert focus["scene"] == observed["motion"]+" "+observed["outcome"]
    assert focus["anchors"] and all(a["field"] in ("motion","outcome") and
              a["text"] in observed[a["field"]] and 3<=len(a["text"])<=18 for a in focus["anchors"])
    assert any(a["text"] in approved["scene"] and
               any(a["text"] in line["text"] for line in approved["lines"]) for a in focus["anchors"])
    final_plan = decision[0]["result"].copy()
    for edit in rewrites:
        if edit["phase"]=="rescore":
            assert set(edit["result"])=={"scoreA","scoreB"}
            final_plan.update(edit["result"])
        else:
            made = edit["result"]
            assert made["keyLine"]["text"] in [a["text"] for a in focus["anchors"]]
            lines = sorted(made.get("otherLines", [])+[made["keyLine"]], key=lambda v:v["startPct"])
            assert len(lines)==len(final_plan["lines"])
            final_plan.update(scene=focus["scene"],idea=made["idea"],lines=lines,
                              scoreA=made["scoreA"],scoreB=made["scoreB"])
    assert final_plan == approved and checked[-1]["result"]["music"]=="节奏情绪贴合"
    assert all(d["context"]["lines"] == approved["lines"] for d in inputs[1:])
    follow = [(i,d) for i,d in zip(inputs,decision) if i["phase"]=="follow"]
    assert len(follow)==len(events("speaker"))
    for (i,d), match in zip(follow,events("speaker")):
        assert i["audio"] == [match["anchor"],*match["candidates"]]
        result = match["match"]
        assert i["context"]["match"]==result and result["model"]=="CAMPPlus"
        for k,ok in enumerate(result["eligible"]):
            if not ok:
                assert "AB"[k] not in i["context"]["allowed"]
        assert d["result"]["winner"] in i["context"]["allowed"]
    for index in range(2,len(approved["lines"])+1):
        checked = [pair for pair in follow if len(pair[0]["context"]["previous"])==index-1]
        last = checked[-1][1]["result"]
        assert last["winner"] in ("A","B") and last["reason"+last["winner"]]["同一说话人"]=="一致"
    reports = events("balance")
    assert [r["phase"] for r in reports[:4]]==["beforePreview"]*2+["preview"]*2
    assert all(r["report"]["ok"] for r in reports[2:4])
    assert reports[-1]["phase"]=="timeline" and reports[-1]["report"]["ok"]
    assert len(reports[-1]["report"]["voices"])==len(approved["lines"])
    seq, = events("sequence")
    tracks = {t["trackId"]: t for t in seq["audioTracks"]}
    for name, db in reports[-1]["trackGainDb"].items():
        assert tracks[name]["gainDb"]==db and not tracks[name]["muted"]
    if request["media"]["sourceAudio"]:
        clip, = tracks["A1"]["clips"]
        assert clip["enabled"] and not clip["audio"]["muted"] and clip["assetVersionId"]=="original"
        gain = clip["audio"]["gainDb"] + tracks["A1"]["gainDb"]
        assert abs(gain - reports[-1]["report"]["sourceGainDb"])<1e-5
    assert tracks["A3"]["clips"][0]["audio"]["duck"]
    calls = rows(root/"takes"/"calls.jsonl")
    replies = {r["id"]:r["reply"] for r in calls if "reply" in r}
    selected = []
    tasks = set()
    per_cue = {}
    for record in calls:
        if "arguments" not in record:
            continue
        args = record["arguments"]
        reply = replies[record["id"]]
        assert reply["ok"]
        if args["action"] == "generate":
            p = args["params"]
            assert "selection" not in p and "grantId" not in p
            assert not set(p["input"]) & {"selectionRef","speechModelId"}
            assert not set(p["input"].get("quality", {})) & {"plannerModel","planning"}
            assert reply["data"]["taskId"] not in tasks
            tasks.add(reply["data"]["taskId"])
            per_cue.setdefault(args["cueId"],set()).add(reply["data"]["taskId"])
            if args["cueId"] not in ("voice1","score"):
                anchor, = events("anchor")
                assert anchor["source"]["sha256"]==selected[0]
                assert p["input"]["mode"]==anchor["mode"]
                if anchor["mode"]=="reference_clone":
                    assert p["input"]["reference"]=={"promptText":approved["lines"][0]["text"]}
                    assert "voiceDesign" not in p["input"] and len(anchor["preparedSha256"])==64
        if args["action"] == "select":
            assert reply["reviewer"] == "internalAgent"
            assert {v["taskId"] for v in args["reviews"]}==per_cue[args["cueId"]]
            assert len(args["reviews"]) in (2,4) and all(e["heardRangesMs"] and e["reason"] for e in args["reviews"])
            selected.append(reply["selected"]["sha256"])
    assert len(selected) == 1+len(approved["lines"]) >= 2
    rejected = [x["cue"] for x in events("voiceRejected")]
    assert len(rejected)==len(set(rejected))
    assert len(tasks) == (len(selected)+len(rejected))*2
    assert all(len(v)==(4 if k in rejected else 2) for k,v in per_cue.items())
    assert len(follow)==len(approved["lines"])-1+sum(k!="voice1" for k in rejected)
    assert selected == [r["sha256"] for r in data["selections"]]
    assert set(selected)|{request["sourceSha256"]} == {digest(f) for f in (root/"漫朵工程"/"media").rglob("*") if f.is_file()}
    print("PASS", data["runId"], len(tasks), "takes", len(selected), "placements", len(inputs), "inferences")


if __name__ == "__main__":
    if sys.argv[1] == "--delivery":
        verify(Path(sys.argv[2]))
    else:
        negative(Path(sys.argv[1]).resolve()/"manduo-cli.exe")
