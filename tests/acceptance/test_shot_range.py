"""Measure a 90 s selection and race two revision writers on a real 40 min MP4."""
import concurrent.futures
import json
from pathlib import Path
import subprocess
import sys
import threading
import time

from test_reference_breakdown import McpClient


def run(exe, out, source):
    root = Path(out).resolve()
    root.mkdir(parents=True, exist_ok=False)
    sample = Path(source).resolve()
    if not sample.exists():
        subprocess.run([
            "ffmpeg", "-hide_banner", "-loglevel", "error", "-nostdin", "-n", "-f", "lavfi",
            "-i", "color=c=red:s=96x64:d=2400:r=25",
            "-vf", "drawbox=color=blue:t=fill:enable='gte(t,1200)'",
            "-threads", "1", "-c:v", "libx264", "-preset", "ultrafast", "-g", "25", str(sample)
        ], check=True)
    out_dir = root / "project"
    c = McpClient(str(exe))
    other = None
    record = {}
    try:
        assert c.operation("manduo_create_project", {"path":str(out_dir),"projectId":"long-scope"})["ok"]
        assert c.operation("manduo_import_asset", {"mediaPath":str(sample),"assetVersionId":"long","alias":"long"})["ok"]
        opts = {"requestId":"section","items":[{"assetVersionId":"long", "itemId":"clip",
                "sourceInFrame":28875, "sourceOutFrame":31125, "includeAudio":False}]}
        begin = time.perf_counter()
        reply = c.operation("manduo_shot_analysis_start",opts)
        record["readySec"] = round(time.perf_counter() - begin, 4)
        assert reply["ok"] and reply["items"][0]["totalFrames"] == 60000, reply
        ref = reply["analysisRef"]
        read = {"analysisRef":ref,"view":"shots","limit":1}
        first = c.operation("manduo_shot_analysis_read", read)
        second = c.operation("manduo_shot_analysis_read", dict(read,cursor=first["nextCursor"]))
        assert first["nextCursor"] and not second["nextCursor"], (first,second)
        record["ranges"] = [[s["inFrame"],s["outFrame"]] for s in first["items"] + second["items"]]
        assert record["ranges"] == [[28875,30000],[30000,31125]], record
        request = {"analysisRef":ref,"shotIds":["clip-001","clip-002"],"roles":["representative"]}
        begin = time.perf_counter()
        export = c.operation("manduo_shot_frames_export",request)
        record["framesSec"] = round(time.perf_counter() - begin, 4)
        assert export["ok"] and not export["failures"] and len(export["frames"]) == 2, export
        record["frames"] = [x["frame"] for x in export["frames"]]
        assert all(lo <= f < hi for (lo,hi),f in zip(record["ranges"],record["frames"]))
        begin = time.perf_counter()
        assert c.operation("manduo_shot_analysis_start",opts)["idempotentReplay"]
        record["replaySec"] = round(time.perf_counter() - begin, 4)
        record["bytes"] = sum(p.stat().st_size for p in out_dir.rglob("*") if p.is_file())
        if sys.platform == "win32":
            import ctypes
            from ctypes import wintypes

            class Counters(ctypes.Structure):
                _fields_ = [("cb",wintypes.DWORD),("faults",wintypes.DWORD),
                            ("peak",ctypes.c_size_t),("rest",ctypes.c_size_t * 7)]

            mem = Counters()
            mem.cb = ctypes.sizeof(mem)
            if ctypes.windll.psapi.GetProcessMemoryInfo(
                    wintypes.HANDLE(int(c.proc._handle)),ctypes.byref(mem),mem.cb):
                record["peakWorkingSet"] = mem.peak
        other = McpClient(str(exe))
        assert other.operation("manduo_open_project",{"path":str(out_dir)})["ok"]
        gate = threading.Barrier(2)

        def revise(client, label):
            gate.wait(timeout=5)
            return client.operation("manduo_shot_analysis_revise", {
                "analysisRef":ref,"baseRevision":1,"requestId":"race-"+label,
                "actions":[{"op":"set_label","shotId":"clip-001","label":label}]})

        with concurrent.futures.ThreadPoolExecutor(2) as workers:
            writers = [workers.submit(revise, client, label) for client,label in ((c,"first"),(other,"second"))]
            record["writers"] = [f.result() for f in writers]
        current = c.operation("manduo_shot_analysis_read", read)
        record["head"] = current["revision"]
        record["label"] = current["items"][0]["label"]
        assert current["revision"] == 2 and sum(x["ok"] for x in record["writers"]) == 1, record
        assert any(x.get("code") == "revision_conflict" and x["currentRevision"] == 2
                   for x in record["writers"]), record
        assert record["label"] == ("first" if record["writers"][0]["ok"] else "second")
        assert c.operation("manduo_shot_analysis_read",dict(read,revision=1)) == first

        def identical(client):
            gate.wait(timeout=5)
            return client.operation("manduo_shot_analysis_revise", {
                "analysisRef":ref,"baseRevision":2,"requestId":"identical",
                "actions":[{"op":"set_label","shotId":"clip-001","label":"shared"}]})

        with concurrent.futures.ThreadPoolExecutor(2) as workers:
            pair = [workers.submit(identical, client) for client in (c,other)]
            record["sameKey"] = [f.result() for f in pair]
        assert all(x["ok"] and x["revision"] == 3 for x in record["sameKey"]), record
        assert sum(x.get("idempotentReplay", False) for x in record["sameKey"]) == 1, record
        assert c.operation("manduo_shot_analysis_read", read)["revision"] == 3
    finally:
        print(json.dumps(record))
        (root / "evidence.json").write_text(json.dumps(record,indent=2),encoding="utf-8")
        if other:
            other.close()
        c.close()


if __name__ == "__main__":
    run(*sys.argv[1:4])
