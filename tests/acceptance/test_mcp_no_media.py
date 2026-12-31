"""Check the MCP surface compiled without Qt and MLT."""
import json
import subprocess
import sys
from pathlib import Path


def check(exe, tier):
    media = ["manduo_triage_folder", "manduo_suggest_reframe"]
    queries = [
        dict(id=1, method="initialize", params=dict(
            protocolVersion="2025-06-18", capabilities={}, clientInfo=dict(name="cp31", version="1"))),
        dict(method="notifications/initialized"),
        dict(id=2, method="tools/list"),
        dict(id=3, method="resources/read", params={"uri": "manduo://docs/tools.json"}),
    ]
    for i, name in enumerate(media):
        queries.append(dict(id=4+i, method="tools/call", params=dict(name=name, arguments={})))
    data = "".join(json.dumps(dict(jsonrpc="2.0", **q)) + "\n" for q in queries)
    result = subprocess.run([exe, "--profile", tier], input=data.encode(), cwd=exe.parent,
                            capture_output=True, timeout=30, check=True)
    replies = list(map(json.loads, result.stdout.splitlines()))
    assert [r["id"] for r in replies] == [1, 2, 3, 4, 5]
    names = [t["name"] for t in replies[1]["result"]["tools"]]
    reference = json.loads(replies[2]["result"]["contents"][0]["text"])
    assert names == [t["name"] for t in reference["tools"]]
    assert len(names) == len(set(names)) and not set(media).intersection(names)
    for reply in replies[3:]:
        assert reply["error"]["code"] == -32602
    if tier == "full":
        assert {"manduo_motion_changes", "manduo_motion_changes_ack", "manduo_edit_receipt",
                "manduo_preview_edit", "manduo_commit_edit"} <= set(names)
    return set(names)


if __name__ == "__main__":
    levels = [check(Path(sys.argv[1]).resolve(), tier) for tier in ("lite", "standard", "full")]
    assert levels[0] < levels[1] < levels[2]
    print("PASS no-media profiles", *map(len, levels))
