"""Compare a graded contact board to an exported frame at the identical 50 Hz source PTS."""
import json
from pathlib import Path
import subprocess
import sys
import time

import numpy as np
from PIL import Image
from test_style_delivery import Agent


def check(exe, footage, root, pattern, lut):
    source = next(footage.rglob(pattern))
    out = root / source.stem
    agent = Agent(exe, out, footage)
    try:
        create = agent("create_project", path=str(out / "project"), projectId="match", name="Match",
                       width=1920, height=1080, fpsNum=50, fpsDen=1)
        seq = create["sequences"][0]
        board = agent("read_source_frames", view="board", paths=[str(source)], samplesPerClip=1,
                      maxTiles=1, previewLut=lut, maxDimension=1920, labelTiles=False, format="png")
        tile = board["tiles"][0]
        print(tile, flush=True)
        assert tile["fps"] == 50 and tile["lutApplied"] == lut
        frame = tile["frame"]
        assert abs(tile["timeSec"] * 50 - frame) < 0.01
        agent("import_assets", items=[dict(assetVersionId="src", alias=source.name, mediaPath=str(source))])
        shot = dict(decisionId="cut", assetVersionId="src", order=0, pictureOnly=True,
                    sourceInPts=frame, sourceOutPts=frame+10, timeBase=dict(num=1, den=50))
        plan = agent("plan_decisions", requestId="match-plan", decisionsDoc=dict(lutPreset=lut, decisions=[shot]))
        preview = agent("preview_edit", planRef=plan["planRef"])
        agent("commit_edit", previewRef=preview["previewRef"])
        mp4 = out / "graded.mp4"
        job = agent("export_job", sequenceId=seq, outputPath=str(mp4), codec="h264", kbps=50000, **{"async":True})
        for _ in range(300):
            status = agent("job_status", jobId=job["jobId"])
            if status.get("done") or status["status"] in ("completed", "failed", "cancelled"):
                assert status["status"] == "completed", status
                break
            time.sleep(0.5)
        else:
            raise TimeoutError(job["jobId"])
        data = subprocess.check_output(["ffmpeg", "-v", "error", "-i", str(mp4), "-frames:v", "1",
                                        "-f", "rawvideo", "-pix_fmt", "rgb24", "-"])
        rgb = np.frombuffer(data, dtype=np.uint8).reshape(1080,1920,3)
        ref = np.asarray(Image.open(board["outputPath"]).convert("RGB"))
        assert rgb.shape == ref.shape, ref.shape
        error = np.abs(rgb.astype(np.int16)-ref)
        result = dict(file=source.name, lut=lut, sourceFrame=frame, sourceTime=tile["timeSec"],
                      exportFrame=0, size=list(rgb.shape), mae=error.mean(), channels=error.mean(axis=(0,1)).tolist(),
                      boardMean=ref.mean(axis=(0,1)).tolist(), exportMean=rgb.mean(axis=(0,1)).tolist(),
                      meanDelta=np.abs(ref.mean(axis=(0,1))-rgb.mean(axis=(0,1))).tolist(),
                      board=str(board["outputPath"]), export=str(mp4))
        print(result, flush=True)
        (out/"result.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
        return result
    finally:
        agent.close()


if __name__ == "__main__":
    exe, footage, root = map(lambda v: Path(v).resolve(), sys.argv[1:4])
    rows = [check(exe, footage, root, pattern, lut)
            for pattern,lut in [("*S33306.MP4","slog3_to_709"), ("P1000243.MOV","vlog_to_709")]]
    assert all(max(r["meanDelta"]) < 3 for r in rows), rows
