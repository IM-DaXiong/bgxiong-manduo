"""Verify AC01 stdio diagnostics and a real, completed inference (an interrupted job is allowed)."""
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def rpc(exe, root):
    ids = ["private-request-one", "private-request-two", "private-request-three"]
    def frame(i, method, params):
        return json.dumps(dict(jsonrpc="2.0", id=ids[i], method=method, params=params))
    payload = "\n".join((frame(0, "initialize", {"capabilities":{"manduoPython":1}}),
                        frame(1, "tools/list", {}),
                        frame(2, "tools/call", {"name":"not-an-entry", "arguments":{}})))+"\n"
    env = dict(os.environ, BGXIONG_RUNTIME_REGISTRY=str(root/"registry.json"),
               BGXIONG_DISABLE_RUNTIME_REGISTRY="1", MANDUO_AGENT_METRICS="1")
    result = subprocess.run([exe], env=env, input=payload.encode(), capture_output=True,
                            timeout=30, check=True)
    rows = [json.loads(s) for s in result.stdout.splitlines()]
    assert [r["id"] for r in rows] == ids and "error" in rows[-1]
    spans = [json.loads(s.split(b" ",1)[1]) for s in result.stderr.splitlines() if s.startswith(b"MANDUO_RPC ")]
    assert [s["id"] for s in spans] == [sha256(json.dumps(i).encode()).hexdigest()[:16] for i in ids]
    assert [s["failed"] for s in spans] == [False, False, True]
    assert len({s["session"] for s in spans}) == 1
    for span in spans:
        assert set(span) == {"id","transport","elapsedUs","session","failed"}
        assert span["transport"] == "stdio" and span["elapsedUs"] >= 0
    print("PASS stdio transport correlation, errors and redaction")


def inference(path):
    events = [json.loads(s) for s in path.read_bytes().splitlines()]
    calls, usage = 0, [0,0]
    for event in events:
        if event["event"] != "modelCall":
            continue
        data = event["data"]
        assert {"phase","model","attempt","status","sent","input","output","bytes","elapsedMs"} <= data.keys()
        assert data["attempt"] in (1,2) and data["elapsedMs"] >= 0 and data["bytes"] > 0
        assert data["status"] in {"ok","failed","invalid","cancelled"}
        assert not ({"prompt","messages","audio","images","content","response"} & data.keys())
        if data["sent"]:
            calls += 1
            for i,k in enumerate(("input","output")):
                n = data[k]
                if n is None:
                    usage[i] = None
                else:
                    assert type(n) is int and n >= 0
                    if usage[i] is not None:
                        usage[i] += n
    assert calls and all(n is not None for n in usage), (calls,usage)
    print("PASS model metrics only", dict(attempts=calls,input=usage[0],output=usage[1]))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        rpc(Path(sys.argv[1]).resolve(), Path(directory))
    if len(sys.argv) > 2:
        inference(Path(sys.argv[2]))
