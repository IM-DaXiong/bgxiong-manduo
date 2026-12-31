"""A05. Check a single real 30-clip commit with presentation enabled, then undo it."""
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from PIL import Image

from test_agent_live_events import insert
from test_agent_workspace import McpClient, make_color_concat_mp4, wait_for


def main(app, mcp, out):
    out.mkdir(exist_ok=True, parents=True)
    root = Path(tempfile.mkdtemp(prefix="atomic-", dir=out))
    os.environ.update(MANDUO_TEST_ROOT=str(root), QT_QPA_PLATFORM="offscreen",
                      QT_QUICK_BACKEND="software", QT_FORCE_STDERR_LOGGING="1")
    source = root / "media"
    source.mkdir()
    for color in ("red", "blue"):
        make_color_concat_mp4(source / (color + ".mp4"), [(color, 2)], fps=25)
    log = root / "editor.log"
    print("evidence", root, flush=True)
    with log.open("wb") as stream:
        editor = subprocess.Popen([str(app), "--record-live-test"], cwd=app.parent,
                                  stdout=stream, stderr=subprocess.STDOUT)
        client = None
        try:
            client = McpClient(str(mcp))

            def call(name, **args):
                reply = client.operation("manduo_" + name, args)
                assert reply["ok"], (name, reply)
                return reply

            def current():
                assert editor.poll() is None, editor.returncode
                return next((w for w in call("list_workspaces")["workspaces"]
                             if w["pid"] == editor.pid), None)

            project = call("import_directory", workspaceId=wait_for(current)["workspaceId"],
                           directory=str(source), importId="thirty")
            run = call("run_start", **project["runStart"])["run"]
            rid = run["runId"]
            sid = project["sequenceId"]
            assets = {a["alias"]: a["assetVersionId"] for a in call("search", text="", scope="all")["hits"]}
            colors = ["red", "blue"] * 3
            batch = dict(projectId=project["projectId"], sequenceId=sid, requestId="thirty", runId=rid,
                         expectedRevision=run["revision"], operations=[insert(assets[colors[i//5]], i) for i in range(30)])
            preview = call("preview_edit", batch=batch)
            receipt = call("commit_edit", previewRef=preview["previewRef"])
            before = time.perf_counter()
            assert receipt["revision"] == run["revision"]+1
            status = call("run_status", runId=rid)
            commits = [e for e in status["events"] if e["phase"] == "committed"]
            assert len(commits) == 1 and commits[0]["receiptId"] == receipt["receiptId"]
            changes = commits[0]["target"]["changes"]
            assert [c["clipId"] for c in changes] == ["c"+str(i) for i in range(30)]
            seq = commits[0]["eventSeq"]
            wait_for(lambda: current()["presentedCursor"] >= seq, timeout=60)
            took = time.perf_counter() - before
            assert current()["displayedRevision"] == receipt["revision"]
            assert call("run_finish", runId=rid)["run"]["status"] == "completed"
            wait_for(lambda: b" completed " in log.read_bytes())
            lines = log.read_text(encoding="utf8", errors="replace")
            assert "TypeError" not in lines and "ReferenceError" not in lines, lines[-500:]
            landed = [int(x) for x in re.findall(r"^\[flow\] cut .*? (\d+) / 30$", lines, re.M) if int(x)]
            assert landed == list(range(1, 31)), landed
            frames = [line.split() for line in lines.splitlines() if line.startswith("[live-frame]")]
            for phase, rev in (("preview", run["revision"]), ("committed", receipt["revision"])):
                shown = [f for f in frames if f[-2] == phase]
                assert shown and all(int(f[-1]) == rev for f in shown), shown
            # Sample the middle of the actual program deck in the isolated default layout.
            # Each five-shot group has a different color, so holding the first frame fails.
            observed = []
            for f in frames:
                if f[-2] not in ("committed", "completed"):
                    continue
                with Image.open(root / "frames" / f[1]) as image:
                    r, _, b = image.getpixel((int(image.width*.78), int(image.height*.25)))
                color = "red" if r-b > 140 else "blue" if b-r > 140 else None
                if color and (not observed or observed[-1] != color):
                    observed.append(color)
            assert observed == colors, observed
            print("PASS program monitor", observed, flush=True)
            call("undo", undoToken=receipt["undoToken"], requestId="undo-thirty")
            assert not any(t["clips"] for t in call("dump_sequence", sequenceId=sid)["sequence"]["videoTracks"])
            print(f"PASS {len(landed)} ordered landings, {took:.2f}s to drain, one revision and one undo")
        finally:
            if client:
                client.close()
            if editor.poll() is None:
                editor.terminate()
            editor.wait(timeout=10)


if __name__ == "__main__":
    main(*(Path(arg).resolve() for arg in sys.argv[1:]))
