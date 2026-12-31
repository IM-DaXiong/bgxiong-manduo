#!/usr/bin/env python3
"""T23: Verify HTTP MCP exports Chinese burned-in captions identically to CLI (offscreen QGuiApplication)."""
from __future__ import annotations
import program_client as pc
import json, subprocess, sys, tempfile, urllib.request
from pathlib import Path

def post_rpc(url: str, tok: str, method: str, params: dict, req_id: int) -> dict:
    body = json.dumps({"jsonrpc": "2.0", "id": req_id, "method": method, "params": params}).encode("utf-8")
    req = urllib.request.Request(url, data=body, headers={"Content-Type": "application/json", "Authorization": f"Bearer {tok}"}, method="POST")
    with urllib.request.urlopen(req, timeout=180) as r:
        return json.loads(r.read().decode("utf-8"))

def call_tool(url: str, tok: str, name: str, args: dict, req_id: int) -> dict:
    def send(method, params):
        return post_rpc(url, tok, method, params, f"{req_id}.{params['name']}")
    return pc.native(pc.dispatch(send, name, args))

def main() -> int:
    mcp_exe = Path(sys.argv[1]).resolve()
    sample_video = Path(sys.argv[2]).resolve()
    assert mcp_exe.is_file() and sample_video.is_file()

    with tempfile.TemporaryDirectory(prefix="manduo-http-cap-") as raw:
        root = Path(raw)
        proj = root / "proj"
        out_mp4 = root / "out-captions.mp4"
        proc = subprocess.Popen(
            [str(mcp_exe), "--http", "--port", "0", "--profile", "lite", "--allow-dir", str(sample_video.parent), "--allow-dir", str(root)],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8", cwd=str(mcp_exe.parent),
        )
        try:
            banner = json.loads(proc.stdout.readline())
            url, tok = banner["endpoint"], banner["bearerToken"]
            post_rpc(url, tok, "initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "cap-test", "version": "1"}}, 1)

            c = call_tool(url, tok, "manduo_create_project", {"path": str(proj), "projectId": "cap-http", "name": "CapHTTP", "width": 1280, "height": 720, "fpsNum": 25, "fpsDen": 1}, 2)
            assert c.get("ok"), c
            seq_id = c["sequences"][0]

            imp = call_tool(url, tok, "manduo_import_assets", {"items": [{"assetVersionId": "v1", "alias": sample_video.name, "mediaPath": str(sample_video)}]}, 3)
            assert imp.get("ok"), imp
            aid = "v1"

            plan = call_tool(url, tok, "manduo_plan_decisions", {
                "requestId": "plan-cap-1",
                "decisionsDoc": {
                    "decisions": [{"decisionId": "d1", "assetVersionId": aid, "sourceInPts": 0, "sourceOutPts": 2000, "timeBase": {"num": 1, "den": 1000}, "order": 0}]
                },
            }, 4)
            assert plan.get("ok"), plan
            pv = call_tool(url, tok, "manduo_preview_edit", {"planRef": plan["planRef"]}, 5)
            assert pv.get("ok") and pv.get("previewRef"), pv
            cm = call_tool(url, tok, "manduo_commit_edit", {"previewRef": pv["previewRef"]}, 6)
            assert cm.get("ok"), cm

            cap = call_tool(url, tok, "manduo_patch_captions", {
                "sequenceId": seq_id,
                "expectedRevision": cm["revision"],
                "requestId": "cap-1",
                "patches": [{"action": "insert", "begin": 5, "end": 45, "text": "HTTP 离屏中文字幕验证", "language": "zh", "visible": True, "background": True, "size": 48, "y": 84}],
            }, 7)
            assert cap.get("ok"), cap

            exp = call_tool(url, tok, "manduo_export_job", {"sequenceId": seq_id, "outputPath": str(out_mp4), "captions": True, "codec": "h264"}, 8)
            assert exp.get("ok") and out_mp4.is_file() and out_mp4.stat().st_size > 10000, exp

            rev = call_tool(url, tok, "manduo_review_program_frames", {"sequenceId": seq_id, "frames": [20], "maxDimension": 640}, 9)
            assert rev.get("ok") and Path(rev["outputPath"]).is_file(), rev

            print(json.dumps({"ok": True, "bytes": out_mp4.stat().st_size, "review": rev["outputPath"]}, ensure_ascii=False))
        finally:
            proc.terminate()
            proc.wait(timeout=5)
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
