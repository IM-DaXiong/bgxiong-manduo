#!/usr/bin/env python3
"""Verify 10-bit 4:2:0 and 4:2:2 shot analysis (no 0xC0000005 crash) and JPEG frame export."""
from __future__ import annotations
import argparse, json, subprocess, tempfile, time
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
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli", type=Path)
    parser.add_argument("samples", nargs="*", type=Path)
    parser.add_argument("--vlog", type=Path, help="Additional V-Log camera clip tagged as BT.709")
    parser.add_argument("--with-audio-events", action="store_true",
                        help="Also analyze the audio and events of each camera sample")
    args = parser.parse_args()
    cli = args.cli.resolve(strict=True)
    samples = [s.resolve(strict=True) for s in args.samples]
    vlog = args.vlog.resolve(strict=True) if args.vlog else None
    if vlog and vlog not in samples:
        samples.append(vlog)
    with tempfile.TemporaryDirectory(prefix="manduo-10bit-proj-") as raw:
        # Include a contrast-rich BT.709 control even when camera footage is supplied.
        syn = Path(raw) / "syn_10bit.mp4"
        subprocess.run([
            "ffmpeg", "-nostdin", "-v", "error", "-y",
            "-f", "lavfi", "-i", "testsrc2=size=640x360:rate=50:duration=3",
            "-c:v", "libx264", "-pix_fmt", "yuv422p10le", "-color_trc", "bt709",
            "-colorspace", "bt709", "-color_primaries", "bt709",
            "-x264-params", "colorprim=bt709:transfer=bt709:colormatrix=bt709", str(syn),
        ], check=True)
        samples.append(syn)
        proj = Path(raw) / "proj"
        subprocess.run([str(cli), "create", str(proj), "t10bit", "10bit", "25", "1", "1920", "1080"],
                       cwd=str(cli.parent), check=True, capture_output=True)
        for i, s in enumerate(samples, 1):
            aid = f"av-{i}"
            imp = call_cli(cli, proj, "manduo_import_asset", {"assetVersionId": aid, "alias": s.name, "mediaPath": str(s)})
            assert imp.get("ok"), imp
            detail = call_cli(cli, proj, "manduo_asset_detail", {"assetVersionId": aid})
            assert detail["ok"], detail
            if s == vlog or s == syn:
                assert detail["colorTransfer"] == "bt709" and detail["logSuspected"] == (s == vlog), detail
                lo, hi = detail["lumaP05"], detail["lumaP95"]
                if s == vlog:
                    assert lo >= 0.07 and hi - lo <= 0.62 and detail["recommendedLut"] == "vlog_to_709", detail
                else:
                    assert hi - lo > 0.62, detail
                print(f"{s.name}: Log={detail['logSuspected']} LUT={detail['recommendedLut']} "
                      f"p05={lo:.4f} p95={hi:.4f}", flush=True)
            full_av = args.with_audio_events and s != syn
            started = time.perf_counter()
            sa = call_cli(cli, proj, "manduo_shot_analysis_start", {
                "items": [{"assetVersionId": aid, "includeAudio": full_av, "includeEvents": full_av}]
            })
            assert sa.get("ok"), f"shot_analysis_start failed on {s.name}: {sa}"
            elapsed = time.perf_counter() - started
            # A successful request can still contain a failed asset. Read the
            # persisted result, not just the job envelope or the input bounds.
            assert not sa["missingCount"] and sa["shotCount"] > 0, sa
            item, = sa["items"]
            assert item["status"] == "ok" and item["sourceInFrame"] == 0, item
            assert item["sourceOutFrame"] == item["totalFrames"] > 0, item
            if full_av:
                assert item["includeAudio"] and item["includeEvents"], item
                audio = call_cli(cli, proj, "manduo_shot_analysis_read",
                                 {"analysisRef": sa["analysisRef"], "view": "audio"})
                assert audio["ok"] and audio["items"][0]["audio"]["hasAudio"], audio
                events = call_cli(cli, proj, "manduo_shot_analysis_read",
                                  {"analysisRef": sa["analysisRef"], "view": "events"})
                assert events["ok"] and events["items"][0]["ok"], events
                index = events["items"][0]
                assert index["eventCount"] == len(index["events"]), index
                print(f"{s.name}: audio present, {index['eventCount']} indexed events", flush=True)
            probe = subprocess.check_output([
                "ffprobe", "-v", "error", "-select_streams", "v:0",
                "-show_entries", "stream=nb_frames,pix_fmt", "-of", "json", str(s)
            ], timeout=30)
            stream = json.loads(probe)["streams"][0]
            assert "10" in stream["pix_fmt"], stream
            if stream.get("nb_frames"):
                assert int(stream["nb_frames"]) == item["totalFrames"], item
            cursor, end, count = "", 0, 0
            while True:
                page = call_cli(cli, proj, "manduo_shot_analysis_read", {
                    "analysisRef": sa["analysisRef"], "view": "shots", "limit": 50, "cursor": cursor,
                })
                assert page["ok"] and page["items"], page
                for shot in page["items"]:
                    assert shot["inFrame"] == end < shot["outFrame"], shot
                    assert shot["frames"], shot
                    end = shot["outFrame"]
                    count += 1
                    assert count <= sa["shotCount"], page
                cursor = page["nextCursor"]
                if not cursor:
                    break
            assert end == item["totalFrames"] and count == sa["shotCount"], sa
            print(f"{s.name} {stream['pix_fmt']}: {end} frames, {count} shots, {elapsed:.2f}s", flush=True)
            rf = call_cli(cli, proj, "manduo_read_source_frames", {"assetVersionId": aid, "frames": [5, 25], "maxDimension": 480, "contactSheet": True})
            assert rf.get("ok") and rf["format"] == "jpeg", rf
            assert Path(rf["contactSheetPath"]).suffix.lower() in (".jpg", ".jpeg"), rf
            assert [f["requestedFrame"] for f in rf["artifacts"]] == [5, 25], rf
            for f in rf["artifacts"]:
                assert f["mimeType"] == "image/jpeg" and Path(f["path"]).read_bytes().startswith(b"\xff\xd8"), f
                assert 0 < max(f["width"], f["height"]) <= 480, f
                if not rf["source"]["rotation"]:
                    ratio = rf["source"]["width"] / rf["source"]["height"]
                    assert abs(f["width"] - f["height"] * ratio) <= max(2, 2 * ratio), f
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
