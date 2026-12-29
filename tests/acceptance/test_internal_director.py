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
    nominated = checked[0]["result"]["moments"]
    assert nominated and all(x["index"] in {f["id"] for f in blind["frames"]} for x in nominated)
    pairs = {(v["phase"],v["round"]):(v,c["result"]) for v,c in zip(visual,checked)}
    assert len(pairs)==len(visual)
    decisions = events("eventGate")
    assert decisions and len(decisions)==sum(i["phase"]=="inspect" for i in visual)
    valid = {}
    for event in decisions:
        k, w, result = event["eventId"],event["window"],event["result"]
        local, a = pairs["inspect",k]
        witness, b = pairs["witness",k]
        review, verdict = pairs["check",k]
        assert local["window"]==witness["window"]==review["window"]==w
        assert w["center"]==w["frames"][w["centerIndex"]] and w["center"] in frames
        assert w["frames"]==sorted(set(w["frames"])) and w["timesMs"]==sorted(w["timesMs"])
        assert len(w["frames"])==len(w["timesMs"])==len(w["frameSha256"])==len(w["cutBefore"])
        assert all(len(s)==64 for s in w["frameSha256"])
        assert local["imageSha256"]==review["imageSha256"]==w["sheetSha256"]
        assert len(witness["imageSha256"])==64 and witness["imageSha256"]!=local["imageSha256"]
        for v in (local,witness,review):
            assert request["source"] not in v["prompt"] and request["brief"] not in v["prompt"]
            payload = json.loads(v["prompt"].split("\nJSON Schema\n")[0].splitlines()[-1])
            assert payload["timesMs"]==w["timesMs"] and payload["cutBefore"]==w["cutBefore"]
            if v is review:
                assert payload["local"]==a and payload["witness"]==b
            else:
                assert set(payload) <= {"timesMs","cutBefore","center","translation"}
        if not result["accepted"]:
            assert result["issues"]
            continue
        for obs in (a,b):
            assert obs["visibility"]=="clear" and obs["first"]<=obs["peak"]<=obs["last"]
            assert not any(w["cutBefore"][obs["first"]:obs["last"]])
            if "translation" in w:
                assert obs["direction"]==w["translation"]["axis"]
        assert abs(a["peak"]-b["peak"])<=1 and b["first"]<=a["peak"]<=b["last"]
        assert result["frame"]==w["frames"][a["peak"]-1]
        assert result["firstFrame"]==w["frames"][max(a["first"],b["first"])-1]
        assert result["endFrame"]==w["frames"][min(a["last"],b["last"])-1]+1
        assert all(verdict[key]=="confirmed" for key in ("actor","action","time"))
        for text in result["lines"]:
            short = text==a["simple"] and verdict["simple"]=="actionOnly"
            full = text==a["line"] and verdict["line"]=="supported" and (
                a["relation"]==b["relation"]=="contact" and verdict["object"]=="confirmed" or
                a["relation"]==b["relation"]=="none" and verdict["object"]=="absent")
            assert short or full
        valid[k]=result
    gates = events("plotGate")
    assert 2 <= len(gates) <= 4 and gates[-1]["passed"] and not gates[-1]["issues"]
    assert all(not g["passed"] and g["issues"] for g in gates[:-1])
    rewrites = [v["result"] for v in checked if v["phase"]=="rewrite"]
    assert len(rewrites)==len(gates)-1 and checked[-1]["result"]["music"]=="fits"
    schedule, = events("plotSchedule")
    chosen = rewrites[-1]
    for i,key in enumerate(("scoreA","scoreB")):
        sent, result = pairs["fit",2*len(rewrites)-1+i]
        payload = json.loads(sent["prompt"].split("\nJSON Schema\n")[0].splitlines()[-1])
        assert sent["candidate"]==key and sent["proposal"]==len(rewrites)
        assert result["music"]=="fits" and payload["instrumental"]==chosen[key]
        assert payload["lines"]==approved["lines"] and set(payload)=={"durationSec","lines","instrumental"}
    assert chosen["optionId"]==gates[-1]["optionId"]
    lines = schedule["options"][chosen["optionId"]-1]["lines"]
    assert min(valid) in [line["eventId"] for line in lines]
    final_plan = decision[0]["result"].copy()
    final_plan.update(scene="，".join(x["text"] for x in lines),idea=chosen["idea"],lines=lines,
                      scoreA=chosen["scoreA"],scoreB=chosen["scoreB"])
    assert final_plan==approved
    alignment = events("alignment")
    assert len(alignment)==len(lines)
    for i,(line,placed) in enumerate(zip(lines,alignment)):
        assert placed["line"]==line and placed["receipt"]==data["selections"][i]
        r, fact = placed["receipt"],valid[line["eventId"]]
        assert all(line[key]==fact[key] for key in ("frame","firstFrame","endFrame"))
        assert line["text"] in fact["lines"] and line["firstFrame"]<=line["frame"]<line["endFrame"]
        assert 0<=r["begin"]<=line["frame"]<r["end"]<=request["media"]["frames"]
        timing = [v for v in events("timing") if v["cue"]==placed["cue"]][-1]
        assert timing["line"]==line and timing["cursor"]<=r["begin"]
        assert any(label in timing["allowed"] and start==r["begin"]
                   for label,start in zip("AB",timing["starts"]))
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
