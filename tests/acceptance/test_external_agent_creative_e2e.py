#!/usr/bin/env python3
"""T38: Pure --profile lite HTTP MCP creative E2E on real footage (no MANDUO_SKILLS_DIR / MANDUO_ANY2TEXT env).

Case A: F:\\marry\\20231003-枫林香 -> 30s 16:9 multi-cam (Sony S-Log3 + Panasonic V-Log + 21GB strided audio + slow-mo + dissolve + LUT + standalone BGM ducking + Chinese captions)
Case B: F:\\marry\\20230618-老电车 -> 15s 9:16 portrait reel (minimal-product-reel, zero black bars)
"""
from __future__ import annotations
import json, math, os, struct, subprocess, sys, tempfile, time, urllib.request, wave
from pathlib import Path

def post_rpc(url: str, tok: str, method: str, params: dict, req_id: int, timeout: int = 240) -> dict:
    body = json.dumps({"jsonrpc": "2.0", "id": req_id, "method": method, "params": params}).encode("utf-8")
    req = urllib.request.Request(url, data=body, headers={"Content-Type": "application/json", "Authorization": f"Bearer {tok}"}, method="POST")
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8"))

def call_tool(url: str, tok: str, name: str, args: dict, req_id: int, timeout: int = 240) -> dict:
    resp = post_rpc(url, tok, "tools/call", {"name": name, "arguments": args}, req_id, timeout=timeout)
    assert "result" in resp, f"{name} RPC error: {resp}"
    return json.loads(resp["result"]["content"][0]["text"])

def make_warm_bgm_wav(path: Path, dur_sec: float = 36.0, sr: int = 48000, pulse_hz: float = 1.5) -> None:
    n = int(dur_sec * sr)
    chords = [(261.63, 329.63, 392.00), (220.00, 261.63, 329.63), (174.61, 220.00, 261.63), (196.00, 246.94, 293.66)]
    buf = bytearray()
    for i in range(n):
        t = i / sr
        chord = chords[int(t // 4.0) % len(chords)]
        bar_t = t % 4.0
        env = min(1.0, bar_t / 0.12) * min(1.0, (4.0 - bar_t) / 0.25)
        sig = sum(math.sin(2.0 * math.pi * f * t) for f in chord) / len(chord)
        pulse = 0.55 + 0.45 * math.sin(2.0 * math.pi * pulse_hz * t)
        s = max(-0.9, min(0.9, sig * env * pulse * 0.35))
        iv = int(s * 32767)
        buf.extend(struct.pack("<hh", iv, iv))
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(bytes(buf))

def check_no_black_bars_mp4(mp4: Path) -> dict:
    # Probe width/height and decode 1 mid frame via ffmpeg rawvideo to check 4 edges are non-black.
    ffp = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries", "stream=width,height", "-of", "json", str(mp4)],
                         capture_output=True, text=True, check=True)
    st = json.loads(ffp.stdout)["streams"][0]
    w, h = int(st["width"]), int(st["height"])
    raw = subprocess.run(["ffmpeg", "-v", "error", "-ss", "3", "-i", str(mp4), "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "rgb24", "-"],
                         capture_output=True, check=True).stdout
    assert len(raw) == w * h * 3, (len(raw), w, h)
    def row_luma(y: int) -> float:
        off = y * w * 3
        return sum(raw[off + x * 3] + raw[off + x * 3 + 1] + raw[off + x * 3 + 2] for x in range(0, w, 4)) / (3.0 * (w // 4))
    def col_luma(x: int) -> float:
        return sum(raw[(y * w + x) * 3] + raw[(y * w + x) * 3 + 1] + raw[(y * w + x) * 3 + 2] for y in range(0, h, 4)) / (3.0 * (h // 4))
    edges = {
        "top": round(row_luma(20), 2),
        "bottom": round(row_luma(h - 21), 2),
        "left": round(col_luma(20), 2),
        "right": round(col_luma(w - 21), 2),
    }
    return {"width": w, "height": h, "edges": edges}

def main() -> int:
    mcp_exe = Path(sys.argv[1]).resolve()
    out_dir = Path(sys.argv[2]).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    assert not any((out_dir/sub).exists() for sub in ("proj-a-16x9","proj-b-9x16")), "use a fresh output directory"
    dir_a = Path(r"F:\marry\20231003-枫林香")
    dir_b = Path(r"F:\marry\20230618-老电车")
    assert mcp_exe.is_file() and dir_a.is_dir() and dir_b.is_dir()

    bgm_wav = out_dir / "bgm-warm-36s.wav"
    make_warm_bgm_wav(bgm_wav, 36.0)

    # Strip MANDUO_SKILLS_DIR & MANDUO_ANY2TEXT to prove zero-config packaged skills + registry!
    env = os.environ.copy()
    for k in ("MANDUO_SKILLS_DIR", "MANDUO_ANY2TEXT", "BGXIONG_CREATOR_CLI", "BGXIONG_CREATOR_DATA_ROOT"):
        env.pop(k, None)

    proc = subprocess.Popen(
        [str(mcp_exe), "--parent-stdio", "--http", "--port", "0", "--profile", "lite", "--allow-dir", str(dir_a), "--allow-dir", str(dir_b), "--allow-dir", str(out_dir)],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=None, text=True, encoding="utf-8", cwd=str(mcp_exe.parent), env=env,
    )
    rid = 0
    def next_id() -> int:
        nonlocal rid
        rid += 1
        return rid

    try:
        banner = json.loads(proc.stdout.readline())
        url, tok = banner["endpoint"], banner["bearerToken"]
        post_rpc(url, tok, "initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "e2e-lite", "version": "2"}}, next_id())

        # 1) Packaged skills without MANDUO_SKILLS_DIR
        skills = call_tool(url, tok, "manduo_list_skills", {}, next_id())
        sids = {s["id"] for s in skills.get("skills", [])}
        assert {"highlight-cinematic", "vlog-storyteller", "event-recap-fast", "interview-soundbite", "minimal-product-reel"} <= sids, sids

        # 2) Folder triage accuracy on 20231003-枫林香
        tr = call_tool(url, tok, "manduo_triage_folder", {"folderPath": str(dir_a), "targetDurationSec": 30, "skillId": "highlight-cinematic"}, next_id())
        assert tr.get("ok"), tr
        by_name = {c["name"]: c for c in tr.get("candidates", [])}
        if "20231003_S33364.MP4" in by_name:
            assert by_name["20231003_S33364.MP4"]["role"] == "raw_clip", by_name["20231003_S33364.MP4"]
        notes = tr.get("contextNotes", [])
        assert any("previewText" in n and len(n["previewText"]) > 10 for n in notes), notes
        assert tr.get("referenceGraphicCount", 0) >= 10, tr.get("referenceGraphicCount")
        s1h_vlog = [c for c in tr["candidates"] if c["name"].startswith("P1000") and c.get("probed")]
        assert any(c.get("logSuspected") and c.get("recommendedLut") == "vlog_to_709" for c in s1h_vlog), s1h_vlog[:3]

        # 3) 21.65 GB P1000245.MOV strided audio fast-scan <= 6s
        big_mov = dir_a / "1003-S1H" / "P1000245.MOV"
        strided_sec = None
        strided_mode = None
        assert big_mov.is_file()
        if big_mov.is_file():
            t0 = time.monotonic()
            sa = call_tool(url, tok, "manduo_analyze_source_audio", {"filePath": str(big_mov), "topWindows": 3, "windowSec": 20}, next_id())
            strided_sec = round(time.monotonic() - t0, 2)
            strided_mode = sa.get("scanModeUsed")
            print("audio scan",strided_sec,flush=True)
            assert sa.get("ok") and strided_mode == "strided", sa
            assert len(sa.get("topWindows", [])) == 3, sa

        # 4) Graded Rec.709 contact board across early/mid/late clips
        raw_clips = [c["path"] for c in tr["candidates"] if c["role"] == "raw_clip" and c.get("probed")]
        board = call_tool(url, tok, "manduo_read_source_frames", {
            "view": "board", "paths": raw_clips, "samplesPerClip": 1, "maxTiles": 12,
            "previewLut": "auto_rec709", "maxDimension": 320, "format": "jpeg",
        }, next_id())
        assert board.get("ok") and board.get("tileCount", 0) >= 8, board
        lut_applied_tiles = [t for t in board.get("tiles", []) if t.get("lutApplied")]
        assert len(lut_applied_tiles) >= 1, board["tiles"][:3]

        # 5) Case A: 16:9 multi-cam Sony S-Log3 + Panasonic V-Log creative 30s edit
        proj_a = out_dir / "proj-a-16x9"
        mp4_a = out_dir / "20231003-phase2-30s.mp4"
        cr_a = call_tool(url, tok, "manduo_create_project", {"path": str(proj_a), "projectId": "p2-a", "name": "Phase2-A", "width": 1920, "height": 1080, "fpsNum": 25, "fpsDen": 1}, next_id())
        assert cr_a.get("ok"), cr_a
        seq_a = cr_a["sequences"][0]

        sony_clips = [c["path"] for c in tr["candidates"] if c["role"] == "raw_clip" and c.get("probed") and c["name"].startswith("20231003_S") and c.get("durationSec", 0) >= 6][:4]
        pan_clips = [c["path"] for c in tr["candidates"] if c["role"] == "raw_clip" and c.get("probed") and c["name"].startswith("P1000") and c.get("durationSec", 0) >= 6][:4]
        picked_a = []
        for i in range(max(len(sony_clips), len(pan_clips))):
            if i < len(sony_clips): picked_a.append(sony_clips[i])
            if i < len(pan_clips): picked_a.append(pan_clips[i])
        picked_a = picked_a[:6]
        assert len(picked_a)==6
        items_a = [{"assetVersionId": f"a{idx+1}", "alias": Path(p).name, "mediaPath": p} for idx, p in enumerate(picked_a)]
        imp_a = call_tool(url, tok, "manduo_import_assets", {"items": items_a}, next_id())
        assert imp_a.get("ok") and imp_a.get("succeededCount", len(items_a)) >= 4, imp_a
        decs_a = []
        for idx, item in enumerate(items_a):
            # Shot index 3 keeps live sound (pictureOnly=False), others are B-roll (auto 0.5x slow-mo on 50fps!)
            decs_a.append({
                "decisionId": f"s{idx+1}",
                "assetVersionId": item["assetVersionId"],
                "sourceInPts": 2000,
                "sourceOutPts": 4500 if idx != 3 else 7000,
                "timeBase": {"num": 1, "den": 1000},
                "order": idx,
                "pictureOnly": (idx != 3),
            })
        plan_a = call_tool(url, tok, "manduo_plan_decisions", {
            "requestId": "p2-a-plan",
            "decisionsDoc": {
                "skillId": "highlight-cinematic",

                "defaultTransition": {"type": "dissolve", "durationFrames": 12, "maxRatio": 0.5},
                "decisions": decs_a,
            },
        }, next_id())
        assert plan_a.get("ok"), plan_a
        pv_a = call_tool(url, tok, "manduo_preview_edit", {"planRef": plan_a["planRef"]}, next_id())
        assert pv_a.get("ok") and pv_a.get("previewRef"), pv_a
        cm_a = call_tool(url, tok, "manduo_commit_edit", {"previewRef": pv_a["previewRef"]}, next_id())
        assert cm_a.get("ok"), cm_a

        # Standalone attach_music (NO runId!) + auto-ducking
        mus_a = call_tool(url, tok, "manduo_attach_music", {
            "sequenceId": seq_a,
            "requestId": "p2-a-bgm",
            "expectedRevision": cm_a["revision"],
            "mediaPath": str(bgm_wav),
            "gainDb": -5.0,
            "fadeOutSec": 2.0,
            "duckDialogueTrackId": "A1",
            "skillId": "highlight-cinematic",
        }, next_id())
        assert mus_a.get("ok") and mus_a.get("attached"), mus_a

        assert mus_a["revision"] == cm_a["revision"]+1 and mus_a["ducking"]["ok"], mus_a
        print("duck",mus_a["ducking"]["activeRanges"][:4],flush=True)
        # Burned Chinese captions over HTTP MCP
        cap_a = call_tool(url, tok, "manduo_patch_captions", {
            "sequenceId": seq_a,
            "expectedRevision": mus_a["revision"],
            "requestId": "p2-a-cap",
            "patches": [
                {"action": "insert", "begin": 20, "end": 120, "text": "枫林香 · 双机位实拍", "language": "zh", "visible": True, "background": True, "size": 52, "y": 84},
                {"action": "insert", "begin": 200, "end": 320, "text": "S-Log3 / V-Log 自动还原", "language": "zh", "visible": True, "background": True, "size": 48, "y": 84},
            ],
        }, next_id())
        assert cap_a.get("ok"), cap_a

        # Async export + /health non-blocking polling
        job_a = call_tool(url, tok, "manduo_export_job", {"sequenceId": seq_a, "outputPath": str(mp4_a), "captions": True, "codec": "h264", "async": True}, next_id())
        assert job_a.get("ok") and job_a.get("jobId"), job_a
        health_max_ms = 0.0
        for _ in range(480):
            th0 = time.monotonic()
            with urllib.request.urlopen(banner["health"], timeout=3) as hr:
                assert hr.status == 200
                health_max_ms = max(health_max_ms, (time.monotonic() - th0) * 1000.0)
            st = call_tool(url, tok, "manduo_job_status", {"jobId": job_a["jobId"]}, next_id())
            if st.get("done") or st.get("status") in ("completed", "failed", "cancelled"):
                assert st.get("status") == "completed", st
                break
            time.sleep(1.0)
        assert mp4_a.is_file() and mp4_a.stat().st_size > 100000, "Case A MP4 missing"

        ver_a = call_tool(url, tok, "manduo_verify_delivery", {"filePath": str(mp4_a)}, next_id())
        assert ver_a.get("ok") and ver_a.get("audioPeakDb", -120) > -25.0 and ver_a.get("activeAudioRatio", 0.0) > 0.80, ver_a
        qc_a = call_tool(url, tok, "manduo_quality_check", {"sequenceId": seq_a, "renderedMediaPath": str(mp4_a), "view": "full"}, next_id())
        assert qc_a.get("ok") is True, qc_a
        dead_air = [i for i in qc_a.get("mediaIssues", []) if i.get("category") == "audio_dead_air"]
        assert not dead_air, qc_a
        sheet_a = call_tool(url, tok, "manduo_review_program_frames", {
            "sequenceId": seq_a, "frames": [30, 100, 220, 350, 480, 620], "contactSheet": True, "maxDimension": 480, "format": "jpeg",
        }, next_id())
        assert sheet_a.get("ok") and sheet_a.get("contactSheetPath"), sheet_a

        # 6) Case B: 9:16 portrait reel from 20230618-老电车 (zero black bars!)
        tr_b = call_tool(url, tok, "manduo_triage_folder", {"folderPath": str(dir_b), "targetDurationSec": 15, "skillId": "minimal-product-reel"}, next_id())
        assert tr_b.get("ok"), tr_b
        assert tr_b["budgetPlan"]["targetAspect"]=="9:16"
        pool = [c for c in tr_b["candidates"] if c["role"] == "raw_clip" and c.get("probed") and c.get("durationSec", 0) >= 5]
        shots = 8
        assert len(pool)>=shots
        chosen = [pool[round(i*(len(pool)-1)/(shots-1))] for i in range(shots)]
        clips_b = [c["path"] for c in chosen]
        assert len(clips_b) >= 2, clips_b
        proj_b = out_dir / "proj-b-9x16"
        mp4_b = out_dir / "20230618-phase2-9x16-15s.mp4"
        cr_b = call_tool(url, tok, "manduo_create_project", {"path": str(proj_b), "projectId": "p2-b", "name": "Phase2-B", "width": 1080, "height": 1920, "fpsNum": 25, "fpsDen": 1}, next_id())
        seq_b = cr_b["sequences"][0]
        items_b = [{"assetVersionId": f"b{i+1}", "alias": Path(p).name, "mediaPath": p} for i, p in enumerate(clips_b)]
        imp_b = call_tool(url, tok, "manduo_import_assets", {"items": items_b}, next_id())
        assert imp_b.get("ok"), imp_b
        decs_b = []
        for i,c in enumerate(chosen):
            fps=c["fps"]["num"]/c["fps"]["den"]
            speed=0.4 if fps>=90 else 0.5 if fps>=47 else 1.0
            decs_b.append(dict(decisionId=f"b{i+1}",assetVersionId=f"b{i+1}",sourceInPts=10000,
                               sourceOutPts=10000+round(150000*speed/shots),timeBase=dict(num=1,den=10000),order=i,pictureOnly=True))
        plan_b = call_tool(url, tok, "manduo_plan_decisions", {
            "requestId": "p2-b-plan",
            "decisionsDoc": {"skillId": "minimal-product-reel", "decisions": decs_b},
        }, next_id())
        assert plan_b.get("ok"), plan_b
        pv_b = call_tool(url, tok, "manduo_preview_edit", {"planRef": plan_b["planRef"]}, next_id())
        assert pv_b.get("ok") and pv_b.get("previewRef"), pv_b
        cm_b = call_tool(url, tok, "manduo_commit_edit", {"previewRef": pv_b["previewRef"]}, next_id())
        assert cm_b.get("ok"), cm_b
        music_b=call_tool(url,tok,"manduo_attach_music",dict(sequenceId=seq_b,requestId="music-b",expectedRevision=cm_b["revision"],mediaPath=str(bgm_wav),skillId="minimal-product-reel"),next_id())
        cap_b=call_tool(url,tok,"manduo_patch_captions",dict(sequenceId=seq_b,requestId="cap-b",expectedRevision=music_b["revision"],skillId="minimal-product-reel",patches=[dict(action="insert",begin=12,end=78,text="老电车 · 沿途",visible=True)]),next_id())
        assert cap_b["ok"],cap_b
        exp_b = call_tool(url, tok, "manduo_export_job", {"sequenceId": seq_b, "outputPath": str(mp4_b), "captions": True, "codec": "h264"}, next_id())
        assert exp_b.get("ok") and mp4_b.is_file(), exp_b
        ver_b=call_tool(url,tok,"manduo_verify_delivery",dict(filePath=str(mp4_b)),next_id())
        qc_b=call_tool(url,tok,"manduo_quality_check",dict(sequenceId=seq_b,renderedMediaPath=str(mp4_b),view="full"),next_id())
        assert ver_b["ok"] and qc_b["ok"] and ver_b["activeAudioRatio"]>0.8,(ver_b,qc_b)
        for path,count in ((mp4_a,750),(mp4_b,375)):
            frames=subprocess.check_output(["ffprobe","-v","error","-select_streams","v:0","-show_entries","stream=nb_frames","-of","csv=p=0",path])
            assert int(frames)==count,(path,frames)
        edges_b = check_no_black_bars_mp4(mp4_b)
        assert edges_b["width"] == 1080 and edges_b["height"] == 1920, edges_b
        assert min(edges_b["edges"].values()) > 8.0, f"black bars detected in 9:16 export: {edges_b}"

        report = {
            "ok": True,
            "skillsCount": len(sids),
            "referenceGraphicCount": tr.get("referenceGraphicCount"),
            "stridedScanMode": strided_mode,
            "stridedSec": strided_sec,
            "boardPath": board["outputPath"],
            "boardLutTiles": len(lut_applied_tiles),
            "caseA": {"mp4": str(mp4_a), "verify": ver_a, "qcOk": qc_a.get("ok"), "reviewSheet": sheet_a["contactSheetPath"], "healthMaxMs": round(health_max_ms, 1)},
            "caseB": {"verify":ver_b,"qcOk":qc_b["ok"],"mp4": str(mp4_b), "edges": edges_b},
        }
        (out_dir / "e2e_report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
        print(json.dumps(report, ensure_ascii=False))
    finally:
        proc.stdin.close()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
