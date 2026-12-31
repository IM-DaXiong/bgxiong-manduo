"""Check streaming bin registration and recovery in an isolated native workspace."""
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

from test_agent_workspace import wait_for
from test_reference_breakdown import McpClient, make_color_concat_mp4


def peak_working_set(proc):
    if sys.platform != "win32":
        return "not sampled"
    import ctypes
    from ctypes import wintypes

    class Counters(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("page_faults", wintypes.DWORD),
                    ("peak", ctypes.c_size_t), ("rest", ctypes.c_size_t * 7)]

    counters = Counters()
    counters.cb = ctypes.sizeof(counters)
    if not ctypes.windll.psapi.GetProcessMemoryInfo(wintypes.HANDLE(int(proc._handle)),
                                                     ctypes.byref(counters), counters.cb):
        return "not available"
    return f"{counters.peak/1024/1024:.1f} MiB"


def run(app, mcp, out, count=68):
    out.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="import-live-", dir=out))
    os.environ.update(MANDUO_TEST_ROOT=str(root), QT_LOGGING_TO_CONSOLE="1")
    os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
    os.environ.setdefault("QT_QUICK_BACKEND", "software")
    print("evidence", root, flush=True)
    slow = root / "两镜"
    slow.mkdir()
    for n, color in enumerate(["red", "blue"]):
        make_color_concat_mp4(slow / f"{n}.mp4", [(color, 1)], fps=25)
    mixed = root / "跨页"
    mixed.mkdir()
    empty = root / "空目录"
    empty.mkdir()
    for args, file in [(["-i", "sine=duration=1"], "00.wav"),
                       (["-i", "color=c=yellow:s=320x180", "-frames:v", "1"], "01.png")]:
        subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-f", "lavfi",
                        *args, str(mixed / file)], check=True)
    for i in range(2, count):
        # Distinct files can have the same contents. One importId may not
        # duplicate an item but identical media must not be silently discarded.
        (mixed / f"clip-{i:03}.mp4").write_bytes((slow / f"{i%2}.mp4").read_bytes())
    (mixed / "broken.mp4").write_bytes(b"invalid video")
    originals = {f: hashlib.sha256(f.read_bytes()).digest()
                 for d in [slow, mixed] for f in d.iterdir()}
    if count == 68:
        with (root / "slow.log").open("wb") as log:
            subprocess.run([str(app), "--self-test-live-import", str(slow)], cwd=app.parent,
                           stdout=log, stderr=subprocess.STDOUT, check=True, timeout=45)
        assert (root / "first-live.png").stat().st_size > 1000
        print("PASS first landing before second probe, cancellation and reopen", flush=True)
    logfile = root / "mixed.log"
    with logfile.open("wb") as log:
        editor = subprocess.Popen([str(app)], cwd=app.parent, stdout=log, stderr=subprocess.STDOUT)
        client = None
        try:
            client = McpClient(str(mcp))
            call = client.operation

            def current():
                assert editor.poll() is None, editor.returncode
                return next((w for w in call("manduo_list_workspaces", {})["workspaces"]
                             if w["pid"] == editor.pid), None)

            args = {"workspaceId": wait_for(current)["workspaceId"], "importId": "mixed"}
            assert not call("manduo_import_directory", {**args, "importId": "empty", "directory": str(empty)})["ok"]
            began = time.monotonic()
            result = call("manduo_import_directory", {**args, "directory": str(mixed)})
            assert result["ok"], result.get("code")
            registered = time.monotonic()
            summary = result["importSummary"]
            assert summary["registered"] == count and summary["discovered"] == count+1, summary
            assert summary["skipped"] == 1 and summary["cancelled"] == 0, summary
            assert summary["issues"] == [{"index": 2, "code": "unreadable_media"}], summary
            assert call("manduo_import_status", args)["importSummary"] == summary
            duplicate = call("manduo_import_directory", {**args, "directory": str(mixed)})
            assert duplicate["path"] == result["path"] and duplicate["projectId"] == result["projectId"]
            assert not call("manduo_import_directory", {**args, "directory": str(slow)})["ok"]

            def finished():
                assert editor.poll() is None, editor.returncode
                lines = [line for line in logfile.read_text(encoding="utf8", errors="replace").splitlines()
                         if line.startswith("[flow]")]
                totals = [int(m[1]) for line in lines if (m := re.match(r"^\[flow\] pool .*?(\d+) / \d+$", line))]
                if not totals or totals[-1] != count or lines[-1].strip() != "[flow]":
                    return False
                assert [n for n in totals if n > 0] == list(range(1, count + 1)), totals
                return True

            wait_for(finished, timeout=40+count*.75)
            print(f"registration {registered-began:.3f}s, drain {time.monotonic()-registered:.3f}s", flush=True)
            print("peak working set", peak_working_set(editor), flush=True)
            assert (root / "pool-next.png").stat().st_size > 1000
            assert current()["projectId"] == result["projectId"]
            if count >= 500:
                again = call("manduo_import_directory", {**args, "directory": str(slow), "importId": "after-stress"})
                assert again["ok"] and again["projectId"] != result["projectId"]
                assert again["importSummary"]["registered"] == 2
                wait_for(lambda: "2 / 2" in logfile.read_text(encoding="utf8", errors="replace")
                         .split(f"{count} / {count}")[-1])
                assert current()["projectId"] == again["projectId"]
            assert all(hashlib.sha256(f.read_bytes()).digest() == h for f, h in originals.items())
            print("PASS", count, "cross-page mixed media, invalid clip, empty, replay, source hashes", flush=True)
        finally:
            if client:
                client.close()
            if editor.poll() is None:
                editor.terminate()
            editor.wait(timeout=10)


if __name__ == "__main__":
    run(*(Path(p).resolve() for p in sys.argv[1:4]), *map(int, sys.argv[4:]))
