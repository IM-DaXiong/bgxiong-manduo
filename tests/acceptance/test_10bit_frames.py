#!/usr/bin/env python3
"""Verify 10-bit yuv422p10le shot analysis (no 0xC0000005 crash) and JPEG frame export."""
from __future__ import annotations
import json, shutil, subprocess, sys, tempfile
from pathlib import Path

def call_cli(cli: Path, proj: Path, tool: str, args: dict) -> dict:
    p = subprocess.run(
        [str(cli), "call", tool, str(proj), "-"],
        input=json.dumps(args, ensure_ascii=False),
        capture_output=True, text=True, encoding="utf-8", errors="replace",
        cwd=str(cli.parent), timeout=120,
    )
    assert p.returncode == 0 or p.stdout.strip(), f"{tool} crashed rc={p.returncode}: {p.stderr[:500]}"
    return json.loads(p.stdout.strip())

def main() -> int:
    cli = Path(sys.argv[1]).resolve()
    samples = [Path(s) for s in sys.argv[2:]]
    if not samples:
        # Generate a synthetic 10-bit 4:2:2 H.264 clip if no camera files supplied
        tmp = Path(tempfile.mkdtemp(prefix="manduo-10bit-"))
        ffmpeg = shutil.which("ffmpeg")
        assert ffmpeg
        syn = tmp / "syn_10bit.mp4"
        subprocess.run([
            ffmpeg, "-nostdin", "-v", "error", "-y",
            "-f", "lavfi", "-i", "testsrc2=size=640x360:rate=50:duration=3",
            "-c:v", "libx264", "-pix_fmt", "yuv422p10le", str(syn),
        ], check=True)
        samples = [syn]
    with tempfile.TemporaryDirectory(prefix="manduo-10bit-proj-") as raw:
        proj = Path(raw) / "proj"
        subprocess.run([str(cli), "create", str(proj), "t10bit", "10bit", "25", "1", "1920", "1080"],
                       cwd=str(cli.parent), check=True, capture_output=True)
        for i, s in enumerate(samples, 1):
            aid = f"av-{i}"
            imp = call_cli(cli, proj, "manduo_import_asset", {"assetVersionId": aid, "alias": s.name, "mediaPath": str(s)})
            assert imp.get("ok"), imp
            sa = call_cli(cli, proj, "manduo_shot_analysis_start", {"items": [{"assetVersionId": aid, "includeAudio": False, "includeEvents": False}]})
            assert sa.get("ok"), f"shot_analysis_start failed on {s.name}: {sa}"
            rf = call_cli(cli, proj, "manduo_read_source_frames", {"assetVersionId": aid, "frames": [5, 25], "maxDimension": 480, "contactSheet": True})
            assert rf.get("ok") and rf["format"] == "jpeg", rf
            assert Path(rf["contactSheetPath"]).suffix.lower() in (".jpg", ".jpeg"), rf
            # Deprecated ppm must be rejected
            bad = call_cli(cli, proj, "manduo_read_source_frames", {"assetVersionId": aid, "frames": [5], "format": "ppm"})
            assert bad.get("ok") is False and bad.get("code") == "invalid_arguments", bad
        # Check real version (never 0.0.0) and verify_delivery clean error
        upd = call_cli(cli, proj, "manduo_update_status", {})
        assert upd.get("currentVersion") != "0.0.0", upd
        vd_bad = call_cli(cli, proj, "manduo_verify_delivery", {})
        assert vd_bad.get("ok") is False and vd_bad.get("code") == "invalid_arguments", vd_bad
    print(f"PASS test_10bit_frames ({len(samples)} clips, version={upd.get('currentVersion')})")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
