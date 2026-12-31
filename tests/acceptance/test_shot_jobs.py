"""Cancel, interrupt, reopen and resume the real 40-minute fixture from test_shot_range."""
import program_client as pc
import json
from pathlib import Path
import sys
import time

from test_reference_breakdown import McpClient


def peak_bytes(client):
    if sys.platform != "win32":
        return None
    import ctypes
    from ctypes import wintypes

    class Counters(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD),
                    ("peak", ctypes.c_size_t), ("rest", ctypes.c_size_t * 7)]

    memory = Counters()
    memory.cb = ctypes.sizeof(memory)
    assert ctypes.windll.psapi.GetProcessMemoryInfo(
        wintypes.HANDLE(int(client.proc._handle)), ctypes.byref(memory), memory.cb)
    return memory.peak


def run(exe, out, source):
    root = Path(out).resolve()
    root.mkdir(parents=True, exist_ok=False)
    project = root / "project"
    sample = Path(source).resolve(strict=True)
    start = "manduo_shot_analysis_start"
    item = {"assetVersionId": "long", "itemId": "L", "includeAudio": False}
    request = {"requestId": "full", "items": [item], "async": True}
    log = {}
    client = McpClient(str(exe))
    other = None

    def size():
        return sum(p.stat().st_size for p in project.rglob("*") if p.is_file())

    def reopen():
        begin = time.perf_counter()
        new = McpClient(str(exe))
        assert new.operation("manduo_open_project", {"path": str(project)})["ok"]
        log.setdefault("openSec", []).append(round(time.perf_counter() - begin, 4))
        return new

    def status(job):
        row = client.operation("manduo_job_status", {"jobId": job["jobId"]})
        assert row["ok"] and row["kind"] == "shot_analysis" and row["async"], row
        assert row["jobId"] == job["jobId"] and row["analysisRef"] == job["analysisRef"]
        assert row["status"] in ("running", "cancelling", "cancelled", "succeeded", "failed")
        assert row["done"] == (row["status"] in ("cancelled", "succeeded", "failed"))
        return row

    def wait(job, minimum=None, preview=False):
        deadline = time.monotonic() + 45
        previous = 0
        while time.monotonic() < deadline:
            row = status(job)
            assert previous <= row["progress"] <= 100, row
            previous = row["progress"]
            if row["done"]:
                return row
            if minimum and row["currentFrame"] >= minimum:
                return row
            if preview and row.get("previewShots"):
                return row
            time.sleep(0.01)
        raise TimeoutError(job)

    try:
        assert client.operation("manduo_capabilities", {})["compile"]["asyncShotAnalysis"] is True
        tools = {t["operationId"]: t["inputSchema"] for t in pc.operations(client._rpc)}
        assert tools[start]["properties"]["async"]["type"] == "boolean"
        assert {"manduo_job_status", "manduo_job_cancel"} <= tools.keys()
        assert client.operation("manduo_create_project", {"path": str(project), "projectId": "jobs"})["ok"]
        assert client.operation("manduo_import_asset", {"mediaPath": str(sample),
                                                  "assetVersionId": "long", "alias": "long"})["ok"]
        baseline = size()
        other = reopen()
        begin = time.perf_counter()
        job = log["start"] = client.operation(start, request)
        log["returnSec"] = round(time.perf_counter() - begin, 4)
        assert job["ok"] and job["status"] == "running" and not job["done"], job
        assert client.operation(start, request)["jobId"] == job["jobId"]
        conflict = dict(request, items=[dict(item, threshold=0.6)])
        assert other.operation(start, conflict).get("code") == "request_conflict"
        assert other.operation(start, dict(conflict, **{"async": False})).get("code") == "request_conflict"
        assert other.operation(start, request)["jobId"] == job["jobId"]
        assert other.operation("manduo_job_cancel", {"jobId": job["jobId"]})["code"] == "job_owned_elsewhere"
        other.close()
        other = None
        live = log["live"] = wait(job, minimum=2048)
        assert not live["done"] and 0 < live["progress"] < 100 and live["totalFrames"] == 60000, live
        begin = time.perf_counter()
        stop = log["cancel"] = client.operation("manduo_job_cancel", {"jobId": job["jobId"]})
        assert stop["cancelRequested"] and stop["status"] in ("cancelling", "cancelled"), stop
        stopped = log["stopped"] = wait(job)
        log["stopSec"] = round(time.perf_counter() - begin, 4)
        assert stopped["status"] == "cancelled" and stopped["result"]["code"] == "cancelled", stopped
        assert stopped["completedRanges"] == [{"itemId": "L", "sourceInFrame": 0,
                                               "sourceOutFrame": stopped["currentFrame"]}], stopped
        assert not client.operation("manduo_shot_analysis_read", {"analysisRef": job["analysisRef"]})["ok"]
        client.close()
        client = reopen()
        assert status(job) == stopped
        assert client.operation(start, conflict).get("code") == "request_conflict"
        assert client.operation(start, request)["jobId"] == job["jobId"]
        progress = log["resuming"] = wait(job, minimum=stopped["currentFrame"]+2048)
        assert not progress["done"] and progress["reusedFrames"] == stopped["currentFrame"], progress
        client.proc.kill()
        client.proc.wait(timeout=5)
        client = reopen()
        interrupted = log["interrupted"] = status(job)
        assert interrupted["done"] and interrupted["result"]["code"] == "worker_interrupted", interrupted
        begin = time.perf_counter()
        assert client.operation(start, request)["jobId"] == job["jobId"]
        first = log["first"] = wait(job, preview=True)
        log["firstShotSec"] = round(time.perf_counter() - begin, 4)
        assert not first["done"] and first["previewShots"] == [
            {"itemId": "L", "inFrame": 0, "outFrame": 30000}], first
        complete = log["complete"] = wait(job)
        log["completeSec"] = round(time.perf_counter() - begin, 4)
        assert complete["status"] == "succeeded" and complete["result"]["shotCount"] == 2, complete
        assert complete["reusedFrames"] >= progress["currentFrame"]
        assert 60000 <= complete["decodedFrames"] + complete["reusedFrames"] <= 60032, complete
        assert 18 <= complete["sampleDecodedFrames"] < 500, complete
        assert complete["completedRanges"] == [{"itemId": "L", "sourceInFrame": 0, "sourceOutFrame": 60000}]
        read = {"analysisRef": job["analysisRef"], "view": "shots", "limit": 1}
        page = client.operation("manduo_shot_analysis_read", read)
        tail = client.operation("manduo_shot_analysis_read", dict(read, cursor=page["nextCursor"]))
        assert page["nextCursor"] and not tail["nextCursor"]
        ranges = [[s["inFrame"], s["outFrame"]] for s in page["items"] + tail["items"]]
        assert ranges == [[0, 30000], [30000, 60000]], ranges
        log["peakWorkingSet"] = peak_bytes(client)
        log["diskGrowth"] = size() - baseline
        client.close()
        client = reopen()
        assert status(job) == complete
        replay = log["replay"] = wait(client.operation(start, request))
        assert replay["result"]["idempotentReplay"] and replay["reusedFrames"] == 60000
        assert replay["decodedFrames"] == replay["sampleDecodedFrames"] == 0
        reuse = log["reuse"] = wait(client.operation(start, dict(request, requestId="reuse")))
        assert reuse["decodedFrames"] == 0 and reuse["reusedFrames"] == 60000
        assert reuse["sampleDecodedFrames"] == 0 and reuse["reusedSampleShots"] == 2, reuse
        assert reuse["result"]["shotCount"] == 2
        scope = dict(item, sourceInFrame=28875, sourceOutFrame=31125)
        section = dict(request, requestId="part", items=[scope])
        part = log["part"] = wait(client.operation(start, section))
        assert part["totalFrames"] == part["currentFrame"] == 2250 and part["reusedFrames"] == 0
        assert 2250 <= part["decodedFrames"] <= 2276 and part["result"]["shotCount"] == 2, part
        assert 18 <= part["sampleDecodedFrames"] < 500, part
        seam = dict(item, sourceInFrame=28976, sourceOutFrame=31125)
        seam_job = log["seam"] = wait(client.operation(start, dict(request, requestId="seam", items=[seam])))
        seam_page = client.operation("manduo_shot_analysis_read", {"analysisRef": seam_job["analysisRef"], "view": "shots"})
        assert [[s["inFrame"], s["outFrame"]] for s in seam_page["items"]] == [[28976, 30000], [30000, 31125]]
        sync = log["sync"] = client.operation(start, {"requestId": "sync", "items": [scope]})
        assert sync["status"] == "succeeded" and sync["items"] == part["result"]["items"]
        assert client.operation(start, {"requestId": "sync", "items": [scope]})["idempotentReplay"]
        via_async = wait(client.operation(start, dict(section, requestId="sync")))
        assert via_async["result"]["idempotentReplay"] and via_async["reusedFrames"] == 2250
        print("PASS", ranges, complete["decodedFrames"], complete["reusedFrames"], part["decodedFrames"])
    finally:
        (root / "evidence.json").write_text(json.dumps(log, indent=2), encoding="utf-8")
        if other:
            other.close()
        client.close()


if __name__ == "__main__":
    run(*sys.argv[1:4])
