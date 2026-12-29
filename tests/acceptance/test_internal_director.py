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
    assert all(len(i["audio"]) == (1 if i["phase"] == "final" else 2) for i in inputs[1:])
    calls = rows(root/"takes"/"calls.jsonl")
    replies = {r["id"]:r["reply"] for r in calls if "reply" in r}
    selected = []
    tasks = set()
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
        if args["action"] == "select":
            assert reply["reviewer"] == "internalAgent"
            assert len(args["reviews"]) == 2 and all(e["heardRangesMs"] and e["reason"] for e in args["reviews"])
            selected.append(reply["selected"]["sha256"])
    assert len(selected) == 1+len(decision[0]["result"]["lines"]) >= 2
    assert len(tasks) == len(selected)*2
    assert selected == [r["sha256"] for r in data["selections"]]
    assert set(selected)|{request["sourceSha256"]} == {digest(f) for f in (root/"漫朵工程"/"media").rglob("*") if f.is_file()}
    print("PASS", data["runId"], len(tasks), "takes", len(selected), "placements", len(inputs), "inferences")


if __name__ == "__main__":
    if sys.argv[1] == "--delivery":
        verify(Path(sys.argv[2]))
    else:
        negative(Path(sys.argv[1]).resolve()/"manduo-cli.exe")
