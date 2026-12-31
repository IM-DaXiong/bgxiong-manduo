"""A08. Drive native gestures while a separate stdio editor writes the same project."""
import hashlib
import os
import subprocess
import sys
import tempfile
from pathlib import Path

from test_agent_workspace import McpClient, make_color_concat_mp4, wait_for


def main(app, mcp, out):
    out.mkdir(exist_ok=True, parents=True)
    root = Path(tempfile.mkdtemp(prefix="takeover-", dir=out))
    os.environ.update(MANDUO_TEST_ROOT=str(root), QT_QPA_PLATFORM="offscreen",
                      QT_QUICK_BACKEND="software", QT_LOGGING_TO_CONSOLE="1")
    source = root / "media"
    source.mkdir()
    make_color_concat_mp4(source / "take.mp4", [("red", 2), ("blue", 2), ("green", 2)], fps=25)
    log = root / "editor.log"
    cmd = [str(app), "--self-test-live-takeover"]
    print("evidence", root, flush=True)
    with log.open("wb") as stream:
        editor = subprocess.Popen(cmd, cwd=app.parent, stdout=stream, stderr=subprocess.STDOUT)
        client = None
        try:
            client = McpClient(str(mcp))
            call = client.operation

            def reached(stage):
                assert editor.poll() is None, (stage, editor.returncode)
                return ("[takeover] " + stage).encode() in log.read_bytes()

            window = wait_for(lambda: next((w for w in call("manduo_list_workspaces", {})["workspaces"]
                                            if w["pid"] == editor.pid), None))
            imported = call("manduo_import_directory", {"workspaceId": window["workspaceId"],
                                                         "directory": str(source)})
            assert imported["ok"], imported
            asset = call("manduo_search", {"text": "", "scope": "all"})["hits"][0]["assetVersionId"]
            sid = imported["sequences"][0]
            digest = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
            run = call("manduo_run_start", {"sequenceId": sid, "skillId": "qa.takeover",
                                             "skillVersion": "1", "skillDigest": "sha256:" + digest})
            assert run["ok"], run
            rid = run["run"]["runId"]
            for i, stage in enumerate(("drag", "disabled", "playing", "stopped")):
                wait_for(lambda: reached(stage))
                batch = {"projectId": imported["projectId"], "runId": rid, "sequenceId": sid,
                         "requestId": "take-" + str(i), "expectedRevision": imported["revision"] + i,
                         "operations": [{"op": "insertClip", "clipId": "cut-" + str(i), "trackId": "V1",
                                         "assetVersionId": asset, "timeline": {"begin": i*50, "end": (i+1)*50},
                                         "sourceStart": {"pts": (i % 3)*50, "timeBase": {"num": 1, "den": 25}},
                                         "sourceEnd": {"pts": (i % 3+1)*50, "timeBase": {"num": 1, "den": 25}}}]}
                try:
                    result = call("manduo_commit_edit", {"batch": batch})
                except RuntimeError as exc:
                    if i != 3 or "run_not_writable" not in str(exc):
                        raise
                    result = {"ok": False}
                if i < 3:
                    assert result["ok"] and result["revision"] == batch["expectedRevision"] + 1, result
                else:
                    assert not result["ok"], result
                    status = call("manduo_run_status", {"runId": rid})
                    assert status["run"]["status"] == "stopped", status
                    assert len([e for e in status["events"] if e["phase"] == "committed"]) == 3
                print("PASS", stage, flush=True)
            (root / "checked-stop").touch()
            assert editor.wait(timeout=20) == 0, editor.returncode
            subprocess.run(cmd + ["--verify-follow-off"], cwd=app.parent, stdout=stream,
                           stderr=subprocess.STDOUT, check=True, timeout=20)
            print("PASS manual marker, switch, reopen without replay and persisted preference")
        finally:
            if client:
                client.close()
            if editor.poll() is None:
                editor.terminate()
            editor.wait(timeout=10)


if __name__ == "__main__":
    main(*(Path(arg).resolve() for arg in sys.argv[1:]))
