"""Music attach: real CLI and MCP required."""
from __future__ import annotations
import program_client as pc
import json, subprocess, sys, tempfile
from pathlib import Path

def rpc(mcp: Path, messages):
    return pc.dialog(mcp,messages,timeout=40)

def body(replies, id_):
    found = next(r for r in replies if r.get("id") == id_)
    return pc.native(found)

def mcp_cases(mcp: Path, cli: Path):
    with tempfile.TemporaryDirectory(prefix="manduo-music-mcp-") as raw:
        root = Path(raw)
        proj = root / "proj"
        media = root / "bgm.wav"
        media.write_bytes(b"RIFFmanduo")
        created = subprocess.run(
            [str(cli), "create", str(proj), "music-p", "Music", "30000", "1001"],
            capture_output=True, text=True, encoding="utf-8", timeout=20,
        )
        assert created.returncode == 0, created.stderr
        video = {
            "requestId": "video-1", "projectId": "music-p", "sequenceId": "seq-1", "expectedRevision": 0,
            "operations": [{
                "op": "insertClip", "trackId": "V1", "clipId": "video-a", "assetVersionId": "video-av",
                "timeline": {"begin": 0, "end": 90},
                "sourceStart": {"pts": 0, "timeBase": {"num": 1001, "den": 30000}},
                "sourceEnd": {"pts": 90, "timeBase": {"num": 1001, "den": 30000}},
            }],
        }
        skill = {"skillId": "s", "skillVersion": "1", "skillDigest": "d"}
        opened = rpc(mcp, [
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-11-25", "capabilities": {},
                                                         "clientInfo": {"name": "music", "version": "1"}}},
            {"method": "notifications/initialized"},
            pc.instruction(2, "manduo_open_project", {"path": str(proj)}),
            pc.instruction(3, "manduo_import_asset", {"assetVersionId": "video-av", "alias": "镜头", "mediaPath": str(media)}),
            pc.instruction(4, "manduo_commit_edit", {"batch": video}),
            pc.instruction(5, "manduo_run_start", {"sequenceId": "seq-1", **skill}),
        ])
        assert body(opened, 4)["ok"] and body(opened, 4)["revision"] == 1
        run_id = body(opened, 5)["run"]["runId"]
        base = [
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-11-25", "capabilities": {},
                                                         "clientInfo": {"name": "music", "version": "1"}}},
            {"method": "notifications/initialized"},
            pc.instruction(2, "manduo_open_project", {"path": str(proj), "runId": run_id}),
        ]
        short = rpc(mcp, base + [
            pc.instruction(3, "manduo_attach_music", {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-short", "expectedRevision": 1,
                "mediaPath": str(media), "durationSec": 1, "assetVersionId": "bgm-av"}),
            pc.instruction(4, "manduo_dump_sequence", {"sequenceId": "seq-1"}),
        ])
        attached = body(short, 3)
        assert attached["attached"] is True and attached["shortfall"] is True and attached["coveredFrames"] == 30, attached
        dumped = body(short, 4)["sequence"]
        video_ids = [c["clipId"] for t in dumped["videoTracks"] for c in t["clips"]]
        assert video_ids == ["video-a"], dumped
        music = [c for t in dumped["audioTracks"] if t["trackId"] == "A_music" for c in t["clips"]]
        assert music and music[0]["sourceStart"]["timeBase"]["num"] == 1001
        occupied = rpc(mcp, base + [
            pc.instruction(3, "manduo_attach_music", {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-again", "expectedRevision": 2,
                "mediaPath": str(media), "durationSec": 10, "assetVersionId": "bgm-av"}),
        ])
        assert body(occupied, 3)["error"]["code"] == "music_track_occupied", body(occupied, 3)
        replaced = rpc(mcp, base + [
            pc.instruction(3, "manduo_attach_music", {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-long", "expectedRevision": 2,
                "mediaPath": str(media), "durationSec": 10, "assetVersionId": "bgm-av",
                "replaceClipId": music[0]["clipId"], "gainDb": -3}),
            pc.instruction(4, "manduo_dump_sequence", {"sequenceId": "seq-1"}),
        ])
        long = body(replaced, 3)
        assert long["attached"] is True and long["trimmed"] is True and long["coveredFrames"] == 90, long
        after = body(replaced, 4)["sequence"]
        assert [c["clipId"] for t in after["videoTracks"] for c in t["clips"]] == ["video-a"]
        missing = rpc(mcp, base + [
            pc.instruction(3, "manduo_attach_music", {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-missing", "expectedRevision": 3,
                "mediaPath": str(root / "nope.wav"), "durationSec": 1}),
        ])
        assert body(missing, 3)["error"]["code"] == "music_missing_file"
        nodur = rpc(mcp, base + [
            pc.instruction(3, "manduo_attach_music", {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-nodur", "expectedRevision": 3,
                "mediaPath": str(media)}),
        ])
        assert body(nodur, 3)["error"]["code"] == "duration_unknown"
        budget = rpc(mcp, base + [
            pc.instruction(3, "manduo_attach_music", {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-paid", "expectedRevision": 3,
                "mediaPath": str(media), "durationSec": 1, "paid": True, "budgetCents": 0, "quoteCents": 10,
                "replaceClipId": "mus-bgm-long"}),
        ])
        assert body(budget, 3)["error"]["code"] == "no_budget"
        stale = rpc(mcp, base + [
            pc.instruction(3, "manduo_attach_music", {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-stale", "expectedRevision": 1,
                "mediaPath": str(media), "durationSec": 1, "replaceClipId": "mus-bgm-long"}),
        ])
        assert body(stale, 3)["error"]["code"] == "revision_conflict"
        stopped = rpc(mcp, base + [
            pc.instruction(3, "manduo_run_stop", {"runId": run_id}),
            pc.instruction(4, "manduo_attach_music", {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-late", "expectedRevision": 3,
                "mediaPath": str(media), "durationSec": 1}),
        ])
        assert body(stopped, 3)["run"]["status"] == "stopped"
        assert body(stopped, 4)["attached"] is False
    return {"short": 30, "trimmed": 90, "videoKept": True, "stoppedLate": False}

if __name__ == "__main__":
    report = mcp_cases(Path(sys.argv[1]), Path(sys.argv[2]))
    print(json.dumps({"ok": True, "mcp":report}, ensure_ascii=False))
