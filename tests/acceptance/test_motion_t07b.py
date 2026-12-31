"""T07b: guarded commit, receipt lookup, durable motion change log, asset_detail sequenceId."""
import program_client as pc
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from test_motion_cards import fixture


class Mcp:
    def __init__(self, exe):
        self.p = subprocess.Popen([str(exe)], cwd=exe.parent, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  text=True, encoding="utf-8")
        self.n = 0
        self.rpc("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "t07b", "version": "1"}})
        self.p.stdin.write(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n")
        self.p.stdin.flush()

    def rpc(self, method, params):
        self.n += 1
        self.p.stdin.write(json.dumps({"jsonrpc": "2.0", "id": self.n, "method": method, "params": params}) + "\n")
        self.p.stdin.flush()
        return json.loads(self.p.stdout.readline())["result"]

    def operation(self, name, **args):
        reply = pc.dispatch(self.rpc, "manduo_"+name, args)
        return pc.native(reply)

    def ok(self, name, **args):
        body = self.operation(name, **args)
        assert body.get("ok") is True, (name, body)
        return body

    def close(self):
        self.p.stdin.close()
        self.p.wait(10)


def wait(fn, seconds=90):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        value = fn()
        if value:
            return value
        time.sleep(0.05)
    raise AssertionError("timeout")


def main():
    mcp_exe, app_exe = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    root = Path(tempfile.mkdtemp(prefix="t07b-"))
    settings = root / "settings"
    settings.mkdir()
    os.environ["MANDUO_TEST_ROOT"] = str(settings)
    bundle = root / "bundle"
    fixture(bundle)
    base = root / "base.mp4"
    subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i", "color=blue:s=640x360:r=25:d=2",
                    "-c:v", "libx264", "-preset", "ultrafast", str(base)], check=True)
    project = root / "project"
    setup = Mcp(mcp_exe)
    setup.ok("create_project", path=str(project), projectId="t07b", fps=25, width=640, height=360)
    setup.ok("import_asset", assetVersionId="base", alias="base", mediaPath=str(base))
    tb = {"num": 1, "den": 25}
    setup.ok("commit_edit", batch={"projectId": "t07b", "sequenceId": "seq-1", "requestId": "base", "expectedRevision": 0,
        "operations": [{"op": "insertClip", "trackId": "V1", "clipId": "base", "assetVersionId": "base",
                        "timeline": {"begin": 0, "end": 50}, "sourceStart": {"pts": 0, "timeBase": tb},
                        "sourceEnd": {"pts": 50, "timeBase": tb}}]})
    setup.close()

    log = open(root / "editor.log", "wb")
    editor = subprocess.Popen([str(app_exe), "--open", str(project)], cwd=app_exe.parent, stdout=log, stderr=log)
    client = Mcp(mcp_exe)
    try:
        window = wait(lambda: next((w for w in client.ok("list_workspaces")["workspaces"] if w["pid"] == editor.pid), None))
        tools = {t["operationId"]:t for t in pc.operations(client.rpc)}
        assert "workspace" in tools["manduo_commit_edit"]["inputSchema"]["properties"]
        client.ok("open_project", path=str(project))
        guard = {"workspaceId": window["workspaceId"], "projectId": "t07b", "sequenceId": "seq-1"}
        status = client.ok("project_status")
        card = client.ok("import_motion_card", projectId="t07b", sequenceId="seq-1", expectedRevision=status["revision"],
                         bundleDir=str(bundle), sceneId="card", startFrame=10)
        preview = client.ok("preview_edit", batch=card["batch"])
        bad = client.operation("commit_edit", previewRef=preview["previewRef"],
                          workspace={**guard, "sequenceId": "seq-missing"})
        assert bad["ok"] is False and bad["code"] == "workspace_sequence_changed", bad
        assert client.ok("project_status")["revision"] == status["revision"]
        committed = client.ok("commit_edit", previewRef=preview["previewRef"], workspace=guard)
        wait(lambda: next(w for w in client.ok("list_workspaces")["workspaces"] if w["pid"] == editor.pid)["displayedRevision"]
             == committed["revision"])
        receipt = client.ok("edit_receipt", requestId=card["batch"]["requestId"])
        assert receipt["found"] and receipt["status"] == "committed" and receipt["revision"] == committed["revision"], receipt
        missing = client.ok("edit_receipt", requestId="no-such-request")
        assert missing["found"] is False and missing["status"] == "unknown", missing

        detail = client.ok("asset_detail", assetVersionId=card["assetVersionId"], sequenceId="seq-1")
        assert json.loads(detail["intent"])["sceneId"] == "card", detail

        page = client.ok("motion_changes", afterCursor=0)
        kinds = [e["kind"] for e in page["entries"] if e["clipId"] == card["clipId"]]
        assert "place" in kinds, page
        entry = next(e for e in page["entries"] if e["kind"] == "place")
        for key in ("cursor", "projectId", "sequenceId", "clipId", "sceneId", "bundleId", "bundleDigest",
                    "revision", "requestId", "kind", "before", "after"):
            assert key in entry, entry
        assert entry["sceneId"] == "card" and entry["bundleId"] == card["origin"]["bundleId"], entry
        assert entry["bundleDigest"] == card["origin"]["digest"]
        ack = client.ok("motion_changes_ack", cursor=page["nextCursor"])
        assert ack["ackedCursor"] == page["nextCursor"]

        moved = client.ok("commit_edit", batch={"projectId": "t07b", "sequenceId": "seq-1", "requestId": "move-card",
            "expectedRevision": committed["revision"],
            "operations": [{"op": "moveClip", "clipId": card["clipId"], "toTrackId": card["trackId"], "toBegin": 12}]})
        kinds = [e["kind"] for e in client.ok("motion_changes", afterCursor=page["nextCursor"])["entries"]]
        assert "move" in kinds, kinds
        # Moved card still plays the whole render, so a same-scene replace is accepted at its current position.
        again = client.ok("import_motion_card", projectId="t07b", sequenceId="seq-1", expectedRevision=moved["revision"],
                          bundleDir=str(bundle), sceneId="card", startFrame=10, replaceClipId=card["clipId"])
        assert again["batch"]["operations"][-1]["op"] == "replaceClip", again
        wrong = client.operation("import_motion_card", projectId="t07b", sequenceId="seq-1", expectedRevision=moved["revision"],
                            bundleDir=str(bundle), sceneId="card", startFrame=11, replaceClipId=card["clipId"])
        assert wrong.get("code") == "motion_replace_mismatch", wrong

        undone = client.ok("undo", undoToken=moved["undoToken"], requestId="undo-move")
        kinds = [e["kind"] for e in client.ok("motion_changes", afterCursor=0, limit=500)["entries"]]
        assert "move" in kinds and client.ok("edit_receipt", requestId="move-card")["status"] == "undone"
        client.ok("redo", undoToken=undone["undoToken"], requestId="redo-move")
        assert client.ok("edit_receipt", requestId="move-card")["status"] == "redone"

        deleted = client.ok("commit_edit", batch={"projectId": "t07b", "sequenceId": "seq-1", "requestId": "delete-card",
            "expectedRevision": client.ok("project_status")["revision"],
            "operations": [{"op": "deleteClip", "clipId": card["clipId"]}]}, workspace=guard)
        last = client.ok("motion_changes", afterCursor=page["nextCursor"])["entries"][-1]
        assert last["kind"] == "delete" and last["after"] is None
        client.ok("undo", undoToken=deleted["undoToken"], requestId="restore-card")
        client.close()
        client = Mcp(mcp_exe)
        client.ok("open_project", path=str(project))
        restored = client.ok("motion_changes", afterCursor=last["cursor"])["entries"]
        assert len(restored) == 1 and restored[0]["kind"] == "restore" and restored[0]["after"]["begin"] == 12
        assert client.ok("edit_receipt", requestId="move-card")["status"] == "redone"
        assert client.ok("edit_receipt", requestId="delete-card")["status"] == "undone"
        editor.terminate()
        editor.wait(10)
        closed = client.operation("commit_edit", batch={"projectId": "t07b", "sequenceId": "seq-1", "requestId": "after-close",
            "expectedRevision": client.ok("project_status")["revision"],
            "operations": [{"op": "deleteClip", "clipId": card["clipId"]}]}, workspace=guard)
        assert closed["ok"] is False and closed["code"] == "workspace_closed", closed
        print("T07B_PASS", root)
    finally:
        client.close()
        if editor.poll() is None:
            editor.terminate()
            editor.wait(10)
        log.close()


if __name__ == "__main__":
    main()
