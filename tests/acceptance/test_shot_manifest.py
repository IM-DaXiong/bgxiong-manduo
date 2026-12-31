#!/usr/bin/env python3
"""M05-M10 Acceptance: shot_analysis_start/read/revise, shot_frames_export (PNG/JPEG + sha256),
RV25-03 VFR equal-average display-interval sampling (A/B/C/D vs A/C/C/D + B@[20,35)ms),
and M10/V12 two-card replacement + audio preservation + export + independent ffprobe verification."""
import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_reference_breakdown import McpClient, make_color_concat_mp4


def make_vfr_mkv(out_path: Path, frame_colors_and_durations_ms: list[tuple[str, int]]):
    """Create a real VFR video with exact millisecond PTS intervals using 1-frame MP4 segments + concat passthrough into MKV."""
    tmp_dir = out_path.parent / (out_path.stem + "_parts")
    tmp_dir.mkdir(parents=True, exist_ok=True)
    concat_file = tmp_dir / "list.txt"
    lines = []
    for idx, (color, dur_ms) in enumerate(frame_colors_and_durations_ms):
        seg = tmp_dir / f"s{idx}.mp4"
        subprocess.run([
            "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
            "-f", "lavfi", "-i", f"color=c={color}:s=160x120:r=1000/{dur_ms}:d={dur_ms / 1000:.6f}",
            "-frames:v", "1", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-g", "1",
            "-video_track_timescale", "1000", str(seg)
        ], check=True)
        lines.append(f"file '{seg.as_posix()}'")
        lines.append(f"duration {dur_ms / 1000.0:.6f}")
    concat_file.write_text("\n".join(lines) + "\n", encoding="utf-8")
    subprocess.run([
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-f", "concat", "-safe", "0", "-i", str(concat_file),
        "-fps_mode", "passthrough", "-c:v", "copy",
        str(out_path)
    ], check=True)

    # Concat's duration directive positions the NEXT packet, so the final packet
    # must have its own non-trivial duration. Check the exact fixture before MCP.
    probe = json.loads(subprocess.check_output([
        "ffprobe", "-v", "error", "-show_entries", "stream=time_base:format=duration:frame=pts,duration",
        "-of", "json", str(out_path)
    ], text=True))
    assert probe["streams"][0]["time_base"] == "1/1000", probe
    expected = []
    for _, duration in frame_colors_and_durations_ms:
        expected.append((sum(d for _, d in expected), duration))
    assert [(int(frame["pts"]), int(frame["duration"])) for frame in probe["frames"]] == expected, probe
    assert float(probe["format"]["duration"]) == 0.160, probe


def make_av_video(out_path: Path):
    """3-second 24fps video (red, white, blue) + 440Hz sine audio track."""
    subprocess.run([
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-f", "lavfi", "-i", "color=c=0xFF0000:s=320x180:r=24:d=1.0",
        "-f", "lavfi", "-i", "color=c=0xFFFFFF:s=320x180:r=24:d=1.0",
        "-f", "lavfi", "-i", "color=c=0x0000FF:s=320x180:r=24:d=1.0",
        "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=3.0",
        "-filter_complex", "[0:v][1:v][2:v]concat=n=3:v=1:a=0[v]",
        "-map", "[v]", "-map", "3:a",
        "-c:v", "libx264", "-pix_fmt", "yuv420p", "-g", "1",
        "-c:a", "aac", "-ar", "48000", "-ac", "2",
        str(out_path)
    ], check=True)


def make_card_png(out_path: Path, color: str):
    subprocess.run([
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-f", "lavfi", "-i", f"color=c={color}:s=320x180:d=0.04",
        "-frames:v", "1", str(out_path)
    ], check=True)


def main():
    if len(sys.argv) < 3:
        print("Usage: test_shot_manifest.py <MCP_EXE> <OUT_DIR>")
        sys.exit(2)
    mcp_exe = sys.argv[1]
    out_dir = Path(sys.argv[2])
    out_dir.mkdir(parents=True, exist_ok=True)

    av_mp4 = out_dir / "source_av.mp4"
    card1_png = out_dir / "card_yellow.png"
    card2_png = out_dir / "card_cyan.png"
    vfr_a_mkv = out_dir / "vfr_a.mkv"
    vfr_b_mkv = out_dir / "vfr_b.mkv"

    make_av_video(av_mp4)
    make_card_png(card1_png, "0xFFFF00")
    make_card_png(card2_png, "0x00FFFF")
    # RV25-03: A transitions at 20, 75, 90 ms (durations 20, 55, 15, 70 ms -> total 160ms, avg 25fps)
    make_vfr_mkv(vfr_a_mkv, [("0xFF0000", 20), ("0x00FF00", 55), ("0x0000FF", 15), ("0xFFFFFF", 70)])
    # RV25-03: B transitions at 20, 35, 90 ms (durations 20, 15, 55, 70 ms -> total 160ms, avg 25fps)
    make_vfr_mkv(vfr_b_mkv, [("0xFF0000", 20), ("0x00FF00", 15), ("0x0000FF", 55), ("0xFFFFFF", 70)])

    cli = McpClient(mcp_exe)
    try:
        proj = out_dir / "proj_manifest"
        if proj.exists():
            shutil.rmtree(proj)
        assert cli.operation("manduo_create_project", {
            "path": str(proj), "projectId": "p-man", "name": "ManifestTest", "frameRate": {"num": 24, "den": 1}
        })["ok"]

        imp_src = cli.operation("manduo_import_asset", {"assetVersionId": "av-src", "mediaPath": str(av_mp4), "alias": "src"})
        imp_dup = cli.operation("manduo_import_asset", {"assetVersionId": "av-dup", "mediaPath": str(av_mp4), "alias": "dup"})
        imp_va = cli.operation("manduo_import_asset", {"assetVersionId": "av-vfr-a", "mediaPath": str(vfr_a_mkv), "alias": "vfr-a"})
        imp_vb = cli.operation("manduo_import_asset", {"assetVersionId": "av-vfr-b", "mediaPath": str(vfr_b_mkv), "alias": "vfr-b"})
        assert all(x["ok"] for x in [imp_src, imp_dup, imp_va, imp_vb])

        # 1. Start multi-source analysis: valid + duplicate + missing asset
        sa = cli.operation("manduo_shot_analysis_start", {
            "requestId": "req-sa-1",
            "items": [
                {"itemId": "A", "assetVersionId": "av-src", "includeAudio": True, "includeEvents": True},
                {"itemId": "A_dup", "assetVersionId": "av-dup", "includeAudio": False},
                {"itemId": "BROKEN", "assetVersionId": "av-nonexistent"},
            ]
        })
        assert sa["ok"] and sa["shotCount"] == 3 and sa["missingCount"] == 1, sa
        statuses = {x["itemId"]: x["status"] for x in sa["items"]}
        assert statuses == {"A": "ok", "A_dup": "deduplicated", "BROKEN": "failed"}, statuses
        ref = sa["analysisRef"]
        print("PASS M07 startShotAnalysis (multi-source + dedup + partial failure):", statuses)

        # Idempotent replay
        sa_replay = cli.operation("manduo_shot_analysis_start", {
            "requestId": "req-sa-1",
            "items": [
                {"itemId": "A", "assetVersionId": "av-src", "includeAudio": True, "includeEvents": True},
                {"itemId": "A_dup", "assetVersionId": "av-dup", "includeAudio": False},
                {"itemId": "BROKEN", "assetVersionId": "av-nonexistent"},
            ]
        })
        assert sa_replay["ok"] and sa_replay.get("idempotentReplay") is True, sa_replay

        # 2. Paged read + cursor scope binding
        p1 = cli.operation("manduo_shot_analysis_read", {"analysisRef": ref, "view": "shots", "limit": 1})
        assert p1["ok"] and len(p1["items"]) == 1 and p1["nextCursor"], p1
        p2 = cli.operation("manduo_shot_analysis_read", {"analysisRef": ref, "view": "shots", "limit": 2, "cursor": p1["nextCursor"]})
        assert p2["ok"] and len(p2["items"]) == 2 and p2["nextCursor"] == "", p2
        # Cross-view cursor rejection
        bad_cur = cli.operation("manduo_shot_analysis_read", {"analysisRef": ref, "view": "audio", "cursor": p1["nextCursor"]})
        assert not bad_cur["ok"] and bad_cur.get("code") == "cursor_scope_mismatch", bad_cur
        # Audio/rhythm read
        aud = cli.operation("manduo_shot_analysis_read", {"analysisRef": ref, "view": "audio"})
        assert aud["ok"] and len(aud["items"]) == 1 and aud["items"][0]["audio"]["hasAudio"] is True, aud
        print("PASS M06+M07 readShotAnalysis (paging + cursor scope + audio/rhythm)")

        # 3. Revise: lock_frame, split_shot, conflict on stale baseRevision
        rev2 = cli.operation("manduo_shot_analysis_revise", {
            "analysisRef": ref, "baseRevision": 1, "requestId": "rev-1",
            "actions": [
                {"op": "lock_frame", "shotId": "A-001", "frame": 12, "role": "representative"},
                {"op": "set_label", "shotId": "A-001", "review": "approved", "label": "opening"},
                {"op": "split_shot", "shotId": "A-002", "splitFrame": 36}
            ]
        })
        assert rev2["ok"] and rev2["revision"] == 2 and "A-002a" in rev2["affectedShotIds"], rev2
        # Stale baseRevision must fail
        locked = cli.operation("manduo_shot_frames_export", {
            "analysisRef": ref, "revision": 2, "shotIds": ["A-001"], "roles": ["representative"]
        })
        assert locked["ok"] and [x["frame"] for x in locked["frames"]] == [12], locked
        edited = cli.operation("manduo_shot_analysis_read", {"analysisRef": ref, "revision": 2, "view": "shots"})
        assert [s["shotId"] for s in edited["items"]] == ["A-001", "A-002a", "A-002b", "A-003"], edited
        assert edited["items"][0]["review"] == "approved" and edited["items"][0]["label"] == "opening"
        assert edited["items"][1]["outPts"] == edited["items"][2]["inPts"]

        stale_rev = cli.operation("manduo_shot_analysis_revise", {
            "analysisRef": ref, "baseRevision": 1, "actions": [{"op": "set_label", "shotId": "A-001", "review": "rejected"}]
        })
        assert not stale_rev["ok"] and stale_rev.get("code") == "revision_conflict", stale_rev
        # Old cursor from rev 1 rejected when reading rev 2
        stale_cur = cli.operation("manduo_shot_analysis_read", {"analysisRef": ref, "revision": 2, "view": "shots", "cursor": p1["nextCursor"]})
        assert not stale_cur["ok"] and stale_cur.get("code") == "cursor_scope_mismatch", stale_cur
        print("PASS M07 reviseShotAnalysis (lock_frame + split lineage + revision_conflict)")

        # 4. Export lossless PNG + preview JPEG with sha256 verification
        exp_png = cli.operation("manduo_shot_frames_export", {
            "analysisRef": ref, "revision": 1, "shotIds": ["A-001"], "roles": ["representative"], "format": "png"
        })
        assert exp_png["ok"] and exp_png["exportedCount"] == 1, exp_png
        f_png = exp_png["frames"][0]
        png_bytes = Path(f_png["exportPath"]).read_bytes()
        assert png_bytes[:8] == b"\x89PNG\r\n\x1a\n", "Not valid PNG"
        assert hashlib.sha256(png_bytes).hexdigest() == f_png["sha256"], "PNG sha256 mismatch"

        exp_jpg = cli.operation("manduo_shot_frames_export", {
            "analysisRef": ref, "revision": 1, "shotIds": ["A-001"], "roles": ["representative"], "format": "jpeg"
        })
        assert exp_jpg["ok"] and exp_jpg["exportedCount"] == 1, exp_jpg
        jpg_bytes = Path(exp_jpg["frames"][0]["exportPath"]).read_bytes()
        assert jpg_bytes[:2] == b"\xff\xd8", "Not valid JPEG"
        print("PASS M05 shot_frames_export (PNG + JPEG + sha256 + artifactRef):", f_png["artifactRef"])

        # 5. RV25-03 / V23 Equal-average VFR display-interval query (A: A/B/C/D, B: A/C/C/D, B@25ms -> frame 1 [20,35)ms)
        sa_vfr = cli.operation("manduo_shot_analysis_start", {
            "requestId": "req-vfr-1",
            "items": [
                {"itemId": "VA", "assetVersionId": "av-vfr-a", "includeAudio": False},
                {"itemId": "VB", "assetVersionId": "av-vfr-b", "includeAudio": False},
            ]
        })
        assert sa_vfr["ok"], sa_vfr
        vfr_ref = sa_vfr["analysisRef"]
        qa = cli.operation("manduo_shot_frames_export", {
            "analysisRef": vfr_ref, "itemId": "VA", "explicitTimesMs": [0, 40, 80, 120], "format": "png"
        })
        qb = cli.operation("manduo_shot_frames_export", {
            "analysisRef": vfr_ref, "itemId": "VB", "explicitTimesMs": [0, 40, 80, 120], "format": "png"
        })
        qb_b = cli.operation("manduo_shot_frames_export", {
            "analysisRef": vfr_ref, "itemId": "VB", "explicitTimesMs": [25], "format": "png"
        })
        for result in (qa, qb, qb_b):
            assert result["ok"] and not result["failures"], result
            for target in result["frames"]:
                start, end = target["displayIntervalMs"]
                assert start <= target["requestedMs"] < end, target
        outside = cli.operation("manduo_shot_frames_export", {
            "analysisRef": vfr_ref, "itemId": "VA", "explicitTimesMs": [160], "format": "png"
        })
        assert not outside["ok"] and outside["code"] == "time_out_of_range", outside
        frames_a = [x["frame"] for x in qa["frames"]]
        frames_b = [x["frame"] for x in qb["frames"]]
        assert frames_a == [0, 1, 2, 3], f"RV25-03 Source A expected [0,1,2,3] (A/B/C/D), got {frames_a} ({qa})"
        assert frames_b == [0, 2, 2, 3], f"RV25-03 Source B expected [0,2,2,3] (A/C/C/D), got {frames_b} ({qb})"
        assert qb_b["frames"][0]["frame"] == 1, f"RV25-03 Source B @ 25ms expected frame 1 (B), got {qb_b}"
        iv = qb_b["frames"][0]["displayIntervalMs"]
        assert 19.0 <= iv[0] <= 21.0 and 34.0 <= iv[1] <= 36.0, f"Expected [20,35)ms, got {iv}"
        print("PASS RV25-03 / V23 VFR equal-average sampling: VA=", frames_a, "VB=", frames_b, "VB@25ms=", iv)

        # 6. M10 / V12: Two-card replacement + preserve middle video & full original audio + export + independent ffprobe
        imp_c1 = cli.operation("manduo_import_asset", {"assetVersionId": "av-card1", "mediaPath": str(card1_png), "alias": "card1"})
        imp_c2 = cli.operation("manduo_import_asset", {"assetVersionId": "av-card2", "mediaPath": str(card2_png), "alias": "card2"})
        assert imp_c1["ok"] and imp_c2["ok"]
        edit = cli.operation("manduo_commit_edit", {"batch": {
            "projectId": "p-man", "sequenceId": "seq-1", "requestId": "v12-assemble", "expectedRevision": 0,
            "operations": [
                {"op": "insertClip", "trackId": "V1", "clipId": "seg-1-card", "assetVersionId": "av-card1",
                 "timeline": {"begin": 0, "end": 24},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 24, "timeBase": {"num": 1, "den": 24}}},
                {"op": "insertClip", "trackId": "V1", "clipId": "seg-2-orig", "assetVersionId": "av-src",
                 "timeline": {"begin": 24, "end": 48},
                 "sourceStart": {"pts": 24, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}},
                {"op": "insertClip", "trackId": "V1", "clipId": "seg-3-card", "assetVersionId": "av-card2",
                 "timeline": {"begin": 48, "end": 72},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 24, "timeBase": {"num": 1, "den": 24}}},
                {"op": "insertClip", "trackId": "A1", "clipId": "orig-audio", "assetVersionId": "av-src",
                 "timeline": {"begin": 0, "end": 72},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 72, "timeBase": {"num": 1, "den": 24}}},
            ]
        }})
        assert edit["ok"], edit

        export_mp4 = out_dir / "v12_delivered.mp4"
        if export_mp4.exists():
            export_mp4.unlink()
        exp_job = cli.operation("manduo_export_job", {
            "sequenceId": "seq-1", "outputPath": str(export_mp4), "requestId": "exp-v12"
        })
        assert exp_job["ok"], exp_job
        assert export_mp4.exists() and export_mp4.stat().st_size > 1000

        # Independent ffprobe verification
        probe = json.loads(subprocess.check_output([
            "ffprobe", "-v", "error", "-show_streams", "-show_format", "-of", "json", str(export_mp4)
        ], text=True))
        v_streams = [s for s in probe["streams"] if s["codec_type"] == "video"]
        a_streams = [s for s in probe["streams"] if s["codec_type"] == "audio"]
        assert len(v_streams) == 1 and len(a_streams) == 1, probe
        nb_frames = int(v_streams[0].get("nb_frames", "0"))
        assert 70 <= nb_frames <= 74, f"Expected ~72 frames, got {nb_frames}"
        print("PASS M10/V12 two-card replacement + audio preservation + independent ffprobe:", nb_frames, "frames, audio=", a_streams[0]["codec_name"])

        # All three spans are solid colours. The decoder must also return the
        # delayed tail; a partial card declaration cannot hide another freeze.
        def check_stills(*spans):
            return cli.operation("manduo_quality_check", {
                "view": "full", "renderedMediaPath": str(export_mp4),
                "intentionalStills": [{"begin": a, "end": b, "reason": "card"} for a, b in spans],
            })

        expected = [(0, 24), (24, 48), (48, 72)]
        baseline = check_stills()
        assert not baseline["ok"]
        assert [(i["range"]["begin"], i["range"]["end"]) for i in baseline["mediaIssues"]
                if i["category"] == "freeze_frame"] == expected, baseline
        for last in [[(49, 72)], [(48, 71)], [(48, 60), (61, 72)], [(71, 80)]]:
            partial = check_stills(*expected[:2], *last)
            assert not partial["ok"] and partial["mediaIssues"][-1]["disposition"] == "open", partial
        for last in [[(48, 72)], [(60, 72), (48, 60)]]:
            covered = check_stills(*expected[:2], *last)
            assert covered["ok"] and len(covered["mediaIssues"]) == 3, covered
            assert all(i["evidence"]["intentionalStill"] for i in covered["mediaIssues"]), covered

        # The first card ends at frame 50, between samples 48 and 52.
        unaligned = out_dir / "two-cards-25.mp4"
        make_color_concat_mp4(unaligned, [("red", 2), ("blue", 2)], fps=25)
        edge = cli.operation("manduo_quality_check", {
            "view": "full", "renderedMediaPath": str(unaligned),
            "intentionalStills": [{"begin": 0, "end": 50, "reason": "opening"}],
        })
        assert not edge["ok"] and len(edge["mediaIssues"]) == 2, edge
        head, tail = edge["mediaIssues"]
        assert head["range"] == {"begin": 0, "end": 50} and head["disposition"] == "intentional", edge
        assert tail["category"] == "freeze_frame" and tail["disposition"] == "open", edge
        print("PASS M10 delayed tail and exact intentional still coverage")

        print("ALL M05-M10 + RV25-03 VFR CHECKS PASSED!")
    finally:
        cli.close()


if __name__ == "__main__":
    main()
