#!/usr/bin/env python3
"""T22 end-to-end external agent test over loopback Streamable HTTP MCP (lite profile)."""
from __future__ import annotations

import base64
import json
import os
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path


def post_json(url: str, body: dict, token: str | None = None, timeout: int = 180) -> tuple[int, dict]:
    headers = {"Content-Type": "application/json"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(
        url, data=json.dumps(body, ensure_ascii=False).encode("utf-8"), headers=headers, method="POST"
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode("utf-8") or "{}")


def call_tool(url: str, tok: str, rid: int, name: str, args: dict, timeout: int = 240) -> tuple[dict, list[dict]]:
    code, resp = post_json(
        url,
        {"jsonrpc": "2.0", "id": rid, "method": "tools/call", "params": {"name": name, "arguments": args}},
        tok,
        timeout=timeout,
    )
    assert code == 200, (name, code, resp)
    assert "error" not in resp, (name, resp)
    parts = resp["result"]["content"]
    data = json.loads(parts[0]["text"])
    return data, parts


def snapshot_dir(folder: Path) -> set[tuple[str, int]]:
    return {(str(p.relative_to(folder)), p.stat().st_size) for p in folder.rglob("*") if p.is_file()}


def main() -> int:
    mcp_exe = Path(sys.argv[1]).resolve()
    wedding_dir = Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else Path(r"F:\marry\20230618-老电车")
    skills_dir = Path(sys.argv[3]).resolve() if len(sys.argv) > 3 else Path(r"L:\00Dev\bgxiong-content-skills\skills")
    assert wedding_dir.is_dir(), wedding_dir
    assert skills_dir.is_dir(), skills_dir
    child_env = os.environ.copy()
    child_env["MANDUO_SKILLS_DIR"] = str(skills_dir)

    before_files = snapshot_dir(wedding_dir)
    with tempfile.TemporaryDirectory(prefix="manduo-e2e-") as tmp:
        root = Path(tmp)
        proj_dir = root / "proj"
        out_mp4 = root / "e2e-12s.mp4"
        proc = subprocess.Popen(
            [
                str(mcp_exe),
                "--http",
                "--port",
                "0",
                "--profile",
                "lite",
                "--allow-dir",
                str(wedding_dir),
                "--allow-dir",
                str(root),
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            cwd=str(mcp_exe.parent),
            env=child_env,
        )
        try:
            banner = json.loads(proc.stdout.readline())
            assert banner.get("ok") and banner.get("bearerToken"), banner
            url = banner["endpoint"]
            tok = banner["bearerToken"]

            # 1) /health must not leak token
            with urllib.request.urlopen(banner["health"], timeout=5) as r:
                health = json.loads(r.read().decode("utf-8"))
                assert health.get("ok") and "bearerToken" not in health, health

            # 2) Initialize + lite tools/list + prompts/list
            code, init = post_json(
                url,
                {
                    "jsonrpc": "2.0",
                    "id": 1,
                    "method": "initialize",
                    "params": {
                        "protocolVersion": "2025-06-18",
                        "capabilities": {},
                        "clientInfo": {"name": "external-e2e", "version": "1.0"},
                    },
                },
                tok,
            )
            assert code == 200 and "prompts" in init["result"]["capabilities"], init

            code, tl = post_json(url, {"jsonrpc": "2.0", "id": 2, "method": "tools/list"}, tok)
            assert code == 200, tl
            tl_bytes = len(json.dumps(tl, separators=(",", ":"), ensure_ascii=False).encode("utf-8"))
            assert len(tl["result"]["tools"]) <= 20 and tl_bytes <= 15500, (len(tl["result"]["tools"]), tl_bytes)

            code, pl = post_json(url, {"jsonrpc": "2.0", "id": 3, "method": "prompts/list"}, tok)
            assert code == 200 and len(pl["result"]["prompts"]) >= 1, pl

            # 3) Triage folder (zero full hash, excludes delivered)
            t0 = time.perf_counter()
            triage, _ = call_tool(
                url, tok, 4, "manduo_triage_folder", {"folderPath": str(wedding_dir), "recursive": True, "targetDurationSec": 30}
            )
            triage_sec = time.perf_counter() - t0
            assert triage.get("ok") and triage.get("fullFileHashingUsed") is False, triage
            assert triage["roleCounts"].get("delivered_candidate", 0) >= 1, triage["roleCounts"]
            candidates = [c for c in triage["candidates"] if c.get("role") == "raw_clip"]
            assert len(candidates) >= 4, len(candidates)
            for c in candidates:
                assert "\\deliver\\" not in c["path"].lower() and "/deliver/" not in c["path"].lower(), c["path"]

            # 4) Skills: explicit highlight-cinematic + neutral freeform fallback
            sk_explicit, _ = call_tool(url, tok, 5, "manduo_get_skill", {"skillId": "highlight-cinematic", "targetDurationSec": 30})
            assert sk_explicit.get("ok") and sk_explicit.get("skillId") == "highlight-cinematic", sk_explicit
            sk_neutral, _ = call_tool(url, tok, 6, "manduo_get_skill", {})
            assert sk_neutral.get("ok") and sk_neutral.get("isNeutralDefault") is True, sk_neutral

            # 5) Zero-import inline JPEG contact board with auto_rec709 previewLut
            picked = [c["path"] for c in candidates[:4]]
            t1 = time.perf_counter()
            board, bparts = call_tool(
                url,
                tok,
                7,
                "manduo_read_source_frames",
                {
                    "view": "board",
                    "paths": picked,
                    "samplesPerClip": 2,
                    "maxDimension": 320,
                    "previewLut": "auto_rec709",
                    "returnInline": True,
                },
            )
            board_sec = time.perf_counter() - t1
            assert board.get("ok"), board
            assert len(bparts) >= 2 and bparts[1]["type"] == "image" and bparts[1]["mimeType"] == "image/jpeg", [
                p.get("type") for p in bparts
            ]
            board_jpg = base64.b64decode(bparts[1]["data"])
            assert board_jpg[:2] == b"\xff\xd8", "invalid board JPEG"

            # 6) Long-recording fast audio highlight window scan (典礼+敬酒.mp4)
            long_clip = wedding_dir / "deliver" / "典礼+敬酒.mp4"
            assert long_clip.is_file(), long_clip
            t2 = time.perf_counter()
            aud, _ = call_tool(
                url,
                tok,
                8,
                "manduo_analyze_source_audio",
                {"filePath": str(long_clip), "topWindows": 3, "windowSec": 10},
            )
            audio_sec = time.perf_counter() - t2
            assert aud.get("ok") and len(aud.get("topWindows", [])) >= 1, aud

            # 7) Create project, import 4 clips, plan -> preview -> commit (~12s @ 25fps)
            cp, _ = call_tool(
                url,
                tok,
                9,
                "manduo_create_project",
                {"path": str(proj_dir), "projectId": "e2e-20230618", "fps": 25, "width": 1920, "height": 1080},
            )
            assert cp.get("ok"), cp

            items = [
                {"assetVersionId": f"av{i}", "alias": Path(p).stem, "mediaPath": p} for i, p in enumerate(picked)
            ]
            t3 = time.perf_counter()
            imp, _ = call_tool(url, tok, 10, "manduo_import_assets", {"items": items, "maxConcurrency": 4})
            import_sec = time.perf_counter() - t3
            assert imp.get("ok") and imp.get("succeededCount", len(items)) == 4, imp

            decisions = [
                {
                    "decisionId": f"d{i}",
                    "assetVersionId": f"av{i}",
                    "order": i,
                    "sourceInPts": 25,
                    "sourceOutPts": 100,
                    "timeBase": {"num": 1, "den": 25},
                }
                for i in range(4)
            ]
            plan, _ = call_tool(
                url,
                tok,
                11,
                "manduo_plan_decisions",
                {"requestId": "e2e-plan", "sequenceId": "seq-1", "strict": True, "decisionsDoc": {"decisions": decisions}, "view": "summary"},
            )
            assert plan.get("ok") and plan.get("planRef"), plan
            prev, _ = call_tool(url, tok, 12, "manduo_preview_edit", {"planRef": plan["planRef"], "view": "summary"})
            assert prev.get("ok") and prev.get("previewRef"), prev
            comm, _ = call_tool(url, tok, 13, "manduo_commit_edit", {"previewRef": prev["previewRef"], "view": "summary"})
            assert comm.get("ok") and comm.get("revision") == 1, comm

            # 8) Export with default hwAccel ("auto") + verify delivery + inline review frames
            t4 = time.perf_counter()
            exp, _ = call_tool(url, tok, 14, "manduo_export_job", {"outputPath": str(out_mp4), "async": False}, timeout=300)
            export_sec = time.perf_counter() - t4
            assert exp.get("ok") and out_mp4.is_file(), exp

            ver, _ = call_tool(url, tok, 15, "manduo_verify_delivery", {"filePath": str(out_mp4), "expectedFrames": 300})
            assert ver.get("ok"), ver

            rev, rparts = call_tool(
                url, tok, 16, "manduo_review_program_frames",
                {"frames": [10, 90, 170, 250], "maxDimension": 320, "contactSheet": True, "returnInline": True},
            )
            assert rev.get("ok"), rev
            assert any(p.get("type") == "image" and p.get("mimeType") == "image/jpeg" for p in rparts), [
                p.get("type") for p in rparts
            ]

            after_files = snapshot_dir(wedding_dir)
            assert after_files == before_files, "Source footage folder was modified!"

            summary = {
                "ok": True,
                "liteTools": len(tl["result"]["tools"]),
                "liteBytes": tl_bytes,
                "promptsCount": len(pl["result"]["prompts"]),
                "triageSec": round(triage_sec, 2),
                "triageFiles": triage["totalFilesScanned"],
                "boardSec": round(board_sec, 2),
                "boardJpgBytes": len(board_jpg),
                "longAudioSec": round(audio_sec, 2),
                "longAudioTopWindows": len(aud.get("topWindows", [])),
                "import4Sec": round(import_sec, 2),
                "export12sSec": round(export_sec, 2),
                "exportResult": {k: exp.get(k) for k in ("state", "hwAccelEffective", "hwAccelRequested", "bytes") if k in exp},
                "outBytes": out_mp4.stat().st_size,
            }
            print("PASS test_external_agent_e2e:", json.dumps(summary, ensure_ascii=False))
            return 0
        finally:
            proc.terminate()
            proc.wait(timeout=10)


if __name__ == "__main__":
    raise SystemExit(main())
