"""Exercise the native trailer startup pipe without launching the host."""
import hashlib
import json
import os
from pathlib import Path
import queue
import subprocess
import sys
import tempfile
import threading
import time
import uuid

from test_agent_workspace import wait_for
from test_reference_breakdown import McpClient


def main(app, mcp, out):
    out.mkdir(exist_ok=True, parents=True)
    root = Path(tempfile.mkdtemp(prefix="trailer-", dir=out))
    print("evidence", root, flush=True)
    os.environ.update(MANDUO_TEST_ROOT=str(root), QT_LOGGING_TO_CONSOLE="1")
    os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
    os.environ.setdefault("QT_QUICK_BACKEND", "software")
    project = root / "粗剪 项目"
    client = McpClient(str(mcp))
    procs = []
    logs = []

    def launch(name, *argv, timeout_ms=0):
        log = (root / (name + ".log")).open("wb")
        logs.append(log)
        env = dict(os.environ, MANDUO_TEST_TRAILER_TIMEOUT_MS=str(timeout_ms))
        p = subprocess.Popen([str(app), *argv], cwd=app.parent, env=env, stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=log)
        procs.append(p)
        return p

    def workspace(p):
        return next((w for w in client.operation("manduo_list_workspaces", {})["workspaces"]
                     if w["pid"] == p.pid), None)

    try:
        assert client.operation("manduo_create_project", {"path": str(project), "projectId": "trailer-test",
                                                     "name": "QA"})["ok"]
        other = launch("other", "--open", str(project))
        existing = wait_for(lambda: workspace(other))
        assert existing["projectId"] == "trailer-test"
        ok = launch("loading", "--prepare-trailer")
        started = time.monotonic()
        image = root / "prepare.png"
        # The Qt screenshot writer may still be filling its last IDAT chunk.
        wait_for(lambda: image.exists() and image.stat().st_size > 1000 and
                 image.read_bytes().endswith(bytes.fromhex("0000000049454e44ae426082")))
        assert b"[flow] prepare" in (root / "loading.log").read_bytes()
        (root / "trailer-loading.png").write_bytes(image.read_bytes())
        assert ok.poll() is None and not workspace(ok)
        print("prepare visible at", round(time.monotonic()-started, 3), "s", flush=True)
        line = json.dumps({"projectPath": str(project)}, ensure_ascii=False).encode() + b"\n"
        ok.stdin.write(line[:-1])
        ok.stdin.flush()
        time.sleep(.15)
        assert not workspace(ok) and ok.poll() is None
        ok.stdin.write(line[-1:])
        ok.stdin.close()
        ack = queue.Queue()
        threading.Thread(target=lambda: ack.put(ok.stdout.readline()), daemon=True).start()
        assert json.loads(ack.get(timeout=15)) == {"ok": True}
        opened = wait_for(lambda: workspace(ok))
        assert opened["projectId"] == "trailer-test" and Path(opened["path"]).samefile(project)
        wait_for(lambda: any(line.strip() == b"[flow]" for line in (root / "loading.log").read_bytes().splitlines()))
        print("PASS isolated preparation, split UTF-8 input, single ack, same PID", flush=True)

        for name, payload in [("eof", b""), ("bad", b"not-json\n"), ("truncated", line[:-1]),
                              ("relative", b'{"projectPath":"."}\n'), ("unknown", b'{"data":0}\n')]:
            p = launch(name, "--prepare-trailer")
            reply, _ = p.communicate(payload, timeout=15)
            assert p.returncode != 0 and json.loads(reply) == {"ok": False}, (name, reply, p.returncode)
        p = launch("timeout", "--prepare-trailer", timeout_ms=300)
        assert p.wait(timeout=15) != 0 and json.loads(p.stdout.readline()) == {"ok": False}
        p = launch("host-gone", "--prepare-trailer")
        p.stdout.close()
        p.stdin.write(line)
        p.stdin.close()
        assert p.wait(timeout=15) != 0
        p = launch("conflict", "--prepare-trailer", "--open", str(project))
        assert p.wait(timeout=15) != 0
        for p, original in [(other, existing), (ok, opened)]:
            assert p.poll() is None
            after = workspace(p)
            assert after["workspaceId"] == original["workspaceId"] and after["revision"] == original["revision"]
        print("PASS EOF, invalid, truncated, relative, unknown, timeout, conflicting launch and existing windows",
              flush=True)
        # Legacy snapshots use the same first-frame flow but no private pipe.
        media = Path(__file__).resolve().parents[2] / "prototype/media/lake.mp4"
        manifest = root / "snapshot.json"
        key = uuid.uuid4().hex * 2
        version = hashlib.sha256(b"current").hexdigest()
        manifest.write_text(json.dumps(dict(schemaVersion=1, projectId=key, canvasKind="free", canvasId="qa",
            episodeId=None, versions=[dict(assetVersionId=version, sourceNodeId="qa", alias="QA", shotIndex=1,
                isCurrent=True, mediaPath=str(media), prompt="clip")]), ensure_ascii=False), encoding="utf8")
        canvas = launch("snapshot", "--canvas-snapshot", str(manifest))
        wait_for(lambda: b"[flow] pool" in (root / "snapshot.log").read_bytes())
        canvas_state = workspace(canvas)
        assert canvas_state["projectId"] == key
        copy = Path(canvas_state["path"]) / "host-originals" / f"{version}.mp4"
        assert hashlib.sha256(copy.read_bytes()).digest() == hashlib.sha256(media.read_bytes()).digest()
        print("PASS canvas snapshot retained media and reached pool", flush=True)
    finally:
        client.close()
        for proc in procs:
            if proc.poll() is None:
                proc.terminate()
            proc.wait(timeout=10)
        for log in logs:
            log.close()


if __name__ == "__main__":
    main(*(Path(p).resolve() for p in sys.argv[1:]))
