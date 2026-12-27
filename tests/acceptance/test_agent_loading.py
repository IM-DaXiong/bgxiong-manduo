"""Exercise real MCP and CLI preparation before a media directory exists."""
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from test_agent_workspace import McpClient, make_color_concat_mp4, wait_for


def main(app, mcp, out):
    out.mkdir(exist_ok=True, parents=True)
    root = Path(tempfile.mkdtemp(prefix="early-loading-", dir=out))
    print("evidence", root, flush=True)
    os.environ.update(MANDUO_TEST_ROOT=str(root), QT_LOGGING_TO_CONSOLE="1")
    os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
    os.environ.setdefault("QT_QUICK_BACKEND", "software")
    log = root / "editor.log"
    with log.open("wb") as stream:
        editor = subprocess.Popen([str(app), "--record-live-test"], cwd=app.parent,
                                  stdout=stream, stderr=subprocess.STDOUT)
        client = McpClient(str(mcp))
        call = client.call
        begin = "manduo_begin_editing"

        def current():
            assert editor.poll() is None, editor.returncode
            return next((w for w in call("manduo_list_workspaces", {})["workspaces"]
                         if w["pid"] == editor.pid), None)

        def lines():
            return log.read_text(encoding="utf-8", errors="replace").splitlines()

        def last_phase():
            rows = [s[6:].strip() for s in lines() if s.startswith("[flow]")]
            return rows[-1].split(" ")[0] if rows else None

        try:
            original = wait_for(current)
            target = dict(workspaceId=original["workspaceId"])
            assert begin in {t["name"] for t in client._rpc("tools/list", {})["tools"]}
            call("manduo_connection_status", {})
            wait_for(lambda: any(s.startswith("[live-frame]") for s in lines()))
            assert not current()["preparing"] and last_phase() is None
            start = time.time_ns() // 1000000
            lease = call(begin, target)
            assert lease["ok"] and current()["preparing"]
            wait_for(lambda: last_phase() == "handoff")
            wait_for(lambda: sum(s.startswith("[live-frame]") for s in lines()
                                 if s.startswith("[live-frame]") and int(s.split()[2]) >= start) >= 6)
            rows = lines()
            idx = next(i for i, s in enumerate(rows) if s.startswith("[flow] handoff"))
            frames = [s.split() for s in rows[idx:] if s.startswith("[live-frame]")]
            elapsed = int(frames[0][2]) - start
            print("first recorded handoff frame", frames[0][1], elapsed, "ms", flush=True)
            assert elapsed < 1000 and len(frames) >= 2
            assert (root / "frames" / frames[0][1]).read_bytes() != (root / "frames" / frames[-1][1]).read_bytes()
            assert not call(begin, dict(target, importId="wrong", cancel=True))["ok"]
            assert current()["preparing"] and not call(begin, target)["ok"]
            assert call(begin, dict(target, importId=lease["importId"], cancel=True))["ok"]
            wait_for(lambda: last_phase() == "")
            other = McpClient(str(mcp))
            try:
                assert other.call(begin, target)["ok"]
                wait_for(lambda: last_phase() == "handoff")
            finally:
                other.close()
            wait_for(lambda: not current()["preparing"] and last_phase() == "")
            cli = app.with_name("manduo-cli.exe")
            response = json.loads(subprocess.check_output([str(cli), "call", begin, "-", "-"],
                                                          input=json.dumps(target).encode()))
            assert response["ok"] and current()["preparing"]
            wait_for(lambda: last_phase() == "handoff")
            bad = call("manduo_import_directory", dict(target, importId=response["importId"],
                                                       directory=str(root / "missing")))
            assert bad["code"] == "invalid_directory" and not current()["preparing"]
            wait_for(lambda: last_phase() == "")
            assert current()["projectId"] == original["projectId"]
            print("PASS read-only, cancellation, disconnect, CLI and missing directory", flush=True)
            lease = call(begin, target)
            wait_for(lambda: last_phase() == "handoff")
            media = root / "footage"
            media.mkdir()
            make_color_concat_mp4(media / "shot.mp4", [("red", 1), ("blue", 1)], fps=25)
            imported = call("manduo_import_directory", dict(target, importId=lease["importId"], directory=str(media)))
            assert imported["ok"] and imported["importId"] == lease["importId"] and not current()["preparing"]
            run = call("manduo_run_start", imported["runStart"])["run"]
            wait_for(lambda: last_phase() == "planning")
            assert current()["poolCompleted"] == 1
            assert call("manduo_run_finish", dict(runId=run["runId"]))["ok"]
            wait_for(lambda: last_phase() == "")
            print("PASS handoff to import, pool, visual planning and terminal cleanup")
        finally:
            client.close()
            if editor.poll() is None:
                editor.terminate()
            editor.wait(timeout=10)


if __name__ == "__main__":
    main(*(Path(p).resolve() for p in sys.argv[1:]))
