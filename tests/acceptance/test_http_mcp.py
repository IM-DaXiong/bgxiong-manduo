#!/usr/bin/env python3
"""Verify loopback Streamable HTTP MCP auth (401), directory allowlist, and inline JPEG board."""
from __future__ import annotations
import base64, json, subprocess, sys, tempfile, urllib.error, urllib.request
from pathlib import Path

def post_json(url: str, body: dict, token: str | None = None) -> tuple[int, dict]:
    headers = {"Content-Type": "application/json"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(url, data=json.dumps(body).encode("utf-8"), headers=headers, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return r.status, json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode("utf-8") or "{}")

def main() -> int:
    mcp_exe = Path(sys.argv[1]).resolve()
    allow_dir = Path(sys.argv[2]).resolve()
    sample_clip = Path(sys.argv[3]).resolve()

    proc = subprocess.Popen(
        [str(mcp_exe), "--http", "--port", "0", "--profile", "lite", "--allow-dir", str(allow_dir)],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8", cwd=str(mcp_exe.parent),
    )
    try:
        banner = json.loads(proc.stdout.readline())
        assert banner.get("ok") and banner.get("bearerToken"), banner
        url = banner["endpoint"]
        tok = banner["bearerToken"]

        # 1) /health has no token
        with urllib.request.urlopen(banner["health"], timeout=5) as r:
            h = json.loads(r.read().decode("utf-8"))
            assert h.get("ok") and "bearerToken" not in h, h

        # 2) Missing token -> 401
        code, _ = post_json(url, {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}})
        assert code == 401, code

        # 3) Authorized initialize + tools/list + prompts/list
        code, init = post_json(url, {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "http-test", "version": "1"}}}, tok)
        assert code == 200 and "prompts" in init["result"]["capabilities"], init

        code, tl = post_json(url, {"jsonrpc": "2.0", "id": 2, "method": "tools/list"}, tok)
        assert code == 200 and len(tl["result"]["tools"]) <= 20, tl

        # 4) Directory outside allowlist is refused
        code, denied = post_json(url, {"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {"name": "manduo_triage_folder", "arguments": {"folderPath": "C:\\Windows"}}}, tok)
        djson = json.loads(denied["result"]["content"][0]["text"])
        assert djson.get("ok") is False and djson.get("code") == "directory_not_authorized", djson

        # 5) Zero-import board with inline JPEG ImageContent
        code, br = post_json(url, {"jsonrpc": "2.0", "id": 4, "method": "tools/call", "params": {"name": "manduo_read_source_frames", "arguments": {"view": "board", "paths": [str(sample_clip)], "samplesPerClip": 2, "maxDimension": 320, "returnInline": True}}}, tok)
        assert code == 200, br
        parts = br["result"]["content"]
        assert len(parts) == 2 and parts[1]["type"] == "image" and parts[1]["mimeType"] == "image/jpeg", [p.get("type") for p in parts]
        raw_jpg = base64.b64decode(parts[1]["data"])
        assert raw_jpg[:2] == b"\xff\xd8", "invalid JPEG SOI"
        print(f"PASS test_http_mcp: endpoint={url}, liteTools={len(tl['result']['tools'])}, inlineJpgBytes={len(raw_jpg)}")
    finally:
        proc.terminate()
        proc.wait(timeout=5)
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
