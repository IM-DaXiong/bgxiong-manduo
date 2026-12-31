"""Contract and lifecycle checks for rough-cut runs over MCP stdio."""
from __future__ import annotations

import program_client as pc
import json
import subprocess
import sys
import tempfile
from pathlib import Path

MCP = Path(sys.argv[1] if len(sys.argv) > 1 else "manduo-mcp")
ROOT = Path(__file__).resolve().parents[2]
SCHEMAS = ROOT / "contracts" / "roughcut" / "v1"


def rpc(messages, cwd=None):
    return pc.dialog(MCP,messages,cwd=cwd)


def payload(reply):
    return pc.native(reply)


def validate_run(obj):
    required = {"runId", "projectId", "sequenceId", "status", "revision", "skill"}
    assert required <= set(obj), obj
    assert obj["status"] in {"running", "waiting", "stopping", "stopped", "completed", "failed"}
    assert {"skillId", "version", "digest"} <= set(obj["skill"])


def main():
    for name in ("run.schema.json", "event.schema.json", "sources.schema.json", "decisions.schema.json"):
        assert (SCHEMAS / name).is_file(), name
        json.loads((SCHEMAS / name).read_text(encoding="utf-8"))

    with tempfile.TemporaryDirectory(prefix="manduo-run-") as raw:
        root = Path(raw)
        proj = root / "proj"
        other = root / "other"
        skill = {"skillId": "story-trailer-roughcut", "skillVersion": "0.0.1", "skillDigest": "sha256:test"}
        messages = [
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "roughcut-run", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id":2,"method":"tools/call","params":{"name":"manduo_describe","arguments":{"view":"schema"}}},
            pc.instruction(3, "manduo_create_project", {"path": str(proj), "projectId": "run-p1", "name": "Run"}),
            pc.instruction(4, "manduo_run_start", {"sequenceId": "seq-1", **skill}),
            pc.instruction(5, "manduo_run_start", {"sequenceId": "seq-1", **skill}),
            pc.instruction(6, "manduo_run_observe", {"runId": "PLACEHOLDER",
                                                                       "observation": {"note": "view B 3-6s"}}),
        ]
        # first pass without observe placeholder
        first = messages[:5]
        replies = rpc(first, cwd=MCP.parent)
        by_id = {r["id"]: r for r in replies if "id" in r}
        names = [t["operationId"] for t in pc.body(by_id[2])["operations"]]
        for required in ("manduo_run_start", "manduo_run_status", "manduo_run_observe",
                         "manduo_run_stop", "manduo_run_finish"):
            assert required in names, names
        created = payload(by_id[3])
        assert created["ok"]
        started = payload(by_id[4])
        assert started["ok"], started
        validate_run(started["run"])
        run_id = started["run"]["runId"]
        rev0 = started["run"]["revision"]

        # duplicate start must conflict
        dup = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "roughcut-run", "version": "1"}}},
            {"method": "notifications/initialized"},
            pc.instruction(2, "manduo_open_project", {"path": str(proj)}),
            pc.instruction(3, "manduo_run_start", {"sequenceId": "seq-1", **skill}),
        ], cwd=MCP.parent)
        dup_body = payload({r["id"]: r for r in dup if "id" in r}[3])
        assert not dup_body.get("ok"), dup_body
        assert dup_body["error"]["code"] == "run_conflict"

        # observe does not bump revision
        obs = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "roughcut-run", "version": "1"}}},
            {"method": "notifications/initialized"},
            pc.instruction(2, "manduo_open_project", {"path": str(proj)}),
            pc.instruction(3, "manduo_run_observe", {"runId": run_id, "observation": {"view": "B", "in": 3, "out": 6}}),
            pc.instruction(4, "manduo_run_status", {"runId": run_id, "afterEventSeq": 0}),
            pc.instruction(5, "manduo_project_status", {}),
        ], cwd=MCP.parent)
        by = {r["id"]: r for r in obs if "id" in r}
        observed = payload(by[3])
        assert observed["ok"] and observed["revision"] == rev0, observed
        status = payload(by[4])
        assert status["ok"] and any(e["phase"] == "observe" for e in status["events"]), status
        assert payload(by[5])["revision"] == rev0

        # stop is idempotent
        stop1 = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "roughcut-run", "version": "1"}}},
            {"method": "notifications/initialized"},
            pc.instruction(2, "manduo_open_project", {"path": str(proj)}),
            pc.instruction(3, "manduo_run_stop", {"runId": run_id}),
            pc.instruction(4, "manduo_run_stop", {"runId": run_id}),
        ], cwd=MCP.parent)
        by = {r["id"]: r for r in stop1 if "id" in r}
        s1 = payload(by[3]); s2 = payload(by[4])
        assert s1["ok"] and s1["run"]["status"] == "stopped"
        assert s2["ok"] and s2.get("idempotent") and s2["run"]["status"] == "stopped"
        refused = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "roughcut-run", "version": "1"}}},
            {"method": "notifications/initialized"},
            pc.instruction(2, "manduo_open_project", {"path": str(proj)}),
            pc.instruction(3, "manduo_commit_edit", {
                "runId": run_id,
                "batch": {
                    "requestId": "after-stop",
                    "projectId": "run-p1",
                    "sequenceId": "seq-1",
                    "expectedRevision": rev0,
                    "operations": [],
                },
            }),
        ], cwd=MCP.parent)
        refused_body = payload({r["id"]: r for r in refused if "id" in r}[3])
        assert not refused_body.get("ok"), refused_body

        # other project can start independently; save-as reopen upgrades schema
        other_flow = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "roughcut-run", "version": "1"}}},
            {"method": "notifications/initialized"},
            pc.instruction(2, "manduo_create_project", {"path": str(other), "projectId": "run-p2", "name": "Other"}),
            pc.instruction(3, "manduo_run_start", {"sequenceId": "seq-1", **skill}),
            pc.instruction(4, "manduo_run_finish", {"runId": "WILLSET"}),
        ], cwd=MCP.parent)
        # fix finish with actual run id from start
        by = {r["id"]: r for r in other_flow if "id" in r}
        other_start = payload(by[3])
        assert other_start["ok"], other_start
        other_run = other_start["run"]["runId"]
        finish = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "roughcut-run", "version": "1"}}},
            {"method": "notifications/initialized"},
            pc.instruction(2, "manduo_open_project", {"path": str(other)}),
            pc.instruction(3, "manduo_run_finish", {"runId": other_run}),
            pc.instruction(4, "manduo_save_as", {"path": str(root / "copy")}),
            pc.instruction(5, "manduo_open_project", {"path": str(root / "copy")}),
            pc.instruction(6, "manduo_run_status", {"runId": other_run}),
        ], cwd=MCP.parent)
        by = {r["id"]: r for r in finish if "id" in r}
        assert payload(by[3])["ok"] and payload(by[3])["run"]["status"] == "completed"
        assert payload(by[4])["ok"]
        copied = payload(by[6])
        assert copied["ok"] and copied["run"]["status"] == "completed"
        validate_run(copied["run"])

    print("PASS: roughcut run contracts, conflict, observe, stop idempotent, finish, save-as reopen")


if __name__ == "__main__":
    main()
