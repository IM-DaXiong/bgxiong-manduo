"""Check the MCP surface compiled without Qt and MLT."""
import program_client as pc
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
    for i,name in enumerate(media):
        queries.append(pc.instruction(4+i,name,{}))
    queries.append(dict(id=6,method='tools/call',params=dict(name='manduo_describe',arguments={'view':'schema'})))
    replies=pc.dialog(exe,queries,cwd=exe.parent,timeout=30,options=['--profile',tier])
    assert [r['id'] for r in replies]==list(range(1,7))
    assert [t['name'] for t in replies[1]['result']['tools']]==pc.ENTRIES
    reference=json.loads(replies[2]['result']['contents'][0]['text'])
    assert pc.body(replies[-1])==reference
    names=[t['operationId'] for t in reference['operations']]
    assert len(names)==len(set(names)) and not set(media).intersection(names)
    for reply in replies[3:5]:
        assert pc.body(reply)['error']['code']=='OPERATION_UNAVAILABLE'
    if tier == "full":
        assert {"manduo_motion_changes", "manduo_motion_changes_ack", "manduo_edit_receipt",
                "manduo_preview_edit", "manduo_commit_edit"} <= set(names)
    return set(names)


if __name__ == "__main__":
    levels = [check(Path(sys.argv[1]).resolve(), tier) for tier in ("lite", "standard", "full")]
    assert levels[0] < levels[1] < levels[2]
    print("PASS no-media profiles", *map(len, levels))
