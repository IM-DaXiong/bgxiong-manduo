"""Drive MCP stdio write tools against the same ProjectStore used by the CLI."""
from __future__ import annotations

import program_client as pc
import json
import subprocess
import sys
import tempfile
from pathlib import Path

MCP = Path(sys.argv[1] if len(sys.argv) > 1 else "manduo-mcp")
CLI = Path(sys.argv[2] if len(sys.argv) > 2 else "manduo-cli")
TB = {"num": 1, "den": 24}


def rpc(messages):
    return pc.dialog(MCP,messages,timeout=30)


def payload(reply):
    return pc.native(reply)


def main():
    with tempfile.TemporaryDirectory(prefix="manduo-mcp-") as raw:
        root = Path(raw)
        proj = root / "proj"
        media = root / "dummy.bin"
        media.write_bytes(b"manduo-mcp-dummy")
        insert = {
            "requestId": "mcp-ins",
            "projectId": "mcp-p1",
            "sequenceId": "seq-1",
            "expectedRevision": 0,
            "operations": [{
                "op": "insertClip",
                "trackId": "V1",
                "clipId": "clip-m",
                "assetVersionId": "av-1",
                "timeline": {"begin": 0, "end": 96},
                "sourceStart": {"pts": 0, "timeBase": TB},
                "sourceEnd": {"pts": 96, "timeBase": TB},
            }],
        }
        split = {
            "requestId": "mcp-split",
            "projectId": "mcp-p1",
            "sequenceId": "seq-1",
            "expectedRevision": 1,
            "operations": [{"op": "splitClip", "clipId": "clip-m", "atTimelineFrame": 48, "rightClipId": "clip-m-b"}],
        }
        messages = [
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-11-25", "capabilities": {},
                                                         "clientInfo": {"name": "mcp-edits", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id":2,"method":"tools/call","params":{"name":"manduo_describe","arguments":{"view":"schema"}}},
            pc.instruction(3, "manduo_connection_status", {}),
            pc.instruction(4, "manduo_create_project", {"path": str(proj), "projectId": "mcp-p1", "name": "MCP"}),
            pc.instruction(5, "manduo_import_asset", {"assetVersionId": "av-1", "alias": "clip",
                                                                       "mediaPath": str(media), "keywords": "test"}),
            pc.instruction(6, "manduo_commit_edit", {"batch": insert}),
            pc.instruction(7, "manduo_commit_edit", {"batch": split}),
            pc.instruction(8, "manduo_dump_sequence", {"sequenceId": "seq-1"}),
        ]
        replies = rpc(messages)
        by_id = {r["id"]: r for r in replies}
        names = [t["operationId"] for t in pc.body(by_id[2])["operations"]]
        assert "manduo_connection_status" in names and "manduo_commit_edit" in names, names
        created = payload(by_id[4])
        assert created["ok"] and created["projectId"] == "mcp-p1", created
        committed = payload(by_id[6])
        assert committed["ok"] and committed["revision"] == 1, committed
        split_result = payload(by_id[7])
        assert split_result["ok"] and split_result["revision"] == 2, split_result
        dumped = payload(by_id[8])
        clips = [c for key in ("videoTracks", "audioTracks") for t in dumped["sequence"][key] for c in t.get("clips", [])]
        assert len(clips) == 2, dumped
        cli = subprocess.run([str(CLI), "open", str(proj)], capture_output=True, text=True, encoding="utf-8", timeout=15)
        assert cli.returncode == 0, cli.stderr
        status = json.loads(cli.stdout.strip().splitlines()[-1])
        assert status["revision"] == 2 and status["projectId"] == "mcp-p1", status
        preview_tool = next(t for t in pc.body(by_id[2])["operations"] if t["operationId"] == "manduo_preview_edit")
        batch_schema = preview_tool["inputSchema"]["properties"]["batch"]
        uri = "manduo://contracts/roughcut/v1/edit-batch.schema.json"
        assert batch_schema["type"]=="object"
        assert batch_schema["$id"]==uri
        # The full edit contract replaced the old compact schema. Verify its
        # non-empty constraint at the native boundary as well.
        assert "manduo_preview_edit" in preview_tool["operationId"]
        assert batch_schema["properties"]["operations"]["items"]["oneOf"]
        assert "projectId" in batch_schema["properties"] and "operations" in batch_schema["required"]
        conflict = {
            "requestId": "mcp-ins",
            "projectId": "mcp-p1",
            "sequenceId": "seq-1",
            "expectedRevision": 0,
            "operations": [{"op": "deleteClip", "clipId": "missing"}],
        }
        stale = dict(insert)
        stale["requestId"] = "mcp-stale"
        stale["expectedRevision"] = 0
        extra = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-11-25", "capabilities": {},
                                                         "clientInfo": {"name": "mcp-edits", "version": "1"}}},
            {"method": "notifications/initialized"},
            pc.instruction(2, "manduo_open_project", {"path": str(proj)}),
            {"id": 3, "method": "resources/read", "params": {"uri": uri}},
            pc.instruction(4, "manduo_commit_edit", {"batch": conflict}),
            pc.instruction(5, "manduo_commit_edit", {"batch": stale}),
            pc.instruction(6, "manduo_project_status", {}),
            pc.instruction(7, "manduo_preview_edit", {"batch":dict(insert,expectedRevision=2,operations=[])}),
        ])
        extra_by = {r["id"]: r for r in extra}
        assert "insertClip" in extra_by[3]["result"]["contents"][0]["text"]
        resource = extra_by[3]["result"]["contents"][0]
        assert resource["uri"] == uri
        batch_schema = json.loads(resource["text"])
        choices=batch_schema["properties"]["operations"]["items"]["oneOf"]
        ops={item["properties"]["op"]["const"] for item in choices}
        assert {"setCaptions","setClipMembership","openSpace","closeGap","extractRange","editTrack"} <= ops
        assert "projectId" in batch_schema["properties"] and "operations" in batch_schema["required"], batch_schema
        insert_schema = next(item for item in batch_schema["properties"]["operations"]["items"]["oneOf"] if item["properties"]["op"]["const"] == "insertClip")
        assert {"trackId", "clipId", "assetVersionId", "timeline", "sourceStart", "sourceEnd"} <= set(insert_schema["required"])
        payload_conflict = payload(extra_by[4])
        assert payload_conflict["ok"] is False and payload_conflict["conflictCode"] == "request_payload_conflict", payload_conflict
        revision_conflict = payload(extra_by[5])
        assert revision_conflict["ok"] is False and revision_conflict["error"]["code"] == "revision_conflict", revision_conflict
        assert revision_conflict["error"]["expected"] == 0 and revision_conflict["error"]["actual"] == 2, revision_conflict
        assert payload(extra_by[7])["code"]=="INVALID_ARGUMENTS"
        assert payload(extra_by[7])["error"]["argumentPath"]=="/batch/operations"
        assert payload(extra_by[6])["revision"] == 2
        print("PASS: MCP write tools share ProjectStore with CLI; split visible after reopen")


if __name__ == "__main__":
    main()
