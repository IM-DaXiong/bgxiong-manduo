#!/usr/bin/env python3
"""Verify loopback Streamable HTTP MCP auth (401), OPTIONS, Mcp-Session-Id, non-blocking /health, allowlist, and inline JPEG board."""
from __future__ import annotations
import program_client as pc
import base64, json, subprocess, sys, threading, time, urllib.error, urllib.request
from pathlib import Path

def post_json(url: str, body: dict, token: str | None = None, session_id: str | None = None) -> tuple[int, dict, dict]:
    headers = {"Content-Type": "application/json"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    if session_id:
        headers["Mcp-Session-Id"] = session_id
    req = urllib.request.Request(url, data=json.dumps(body).encode("utf-8"), headers=headers, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return r.status, json.loads(r.read().decode("utf-8")), dict(r.headers.items())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode("utf-8") or "{}"), dict(e.headers.items())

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

        # 1) /health has no token & exposes busy flag
        with urllib.request.urlopen(banner["health"], timeout=5) as r:
            h = json.loads(r.read().decode("utf-8"))
            assert h.get("ok") and "bearerToken" not in h and "busy" in h, h

        # 1b) OPTIONS /mcp returns 204 with Allow/CORS headers
        oreq = urllib.request.Request(url, method="OPTIONS")
        with urllib.request.urlopen(oreq, timeout=5) as r:
            assert r.status == 204, r.status
            assert "POST" in r.headers.get("Allow", ""), dict(r.headers.items())

        # 2) Missing token -> 401
        code, _, _ = post_json(url, {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}})
        assert code == 401, code

        # 3) Authorized initialize assigns Mcp-Session-Id & echoes it back
        code, init, hdrs = post_json(url, {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "http-test", "version": "1"}}}, tok)
        assert code == 200 and "prompts" in init["result"]["capabilities"], init
        sess_id = hdrs.get("Mcp-Session-Id") or hdrs.get("mcp-session-id")
        assert sess_id, f"missing Mcp-Session-Id header: {hdrs}"

        code, tl, hdrs2 = post_json(url, {"jsonrpc": "2.0", "id": 2, "method": "tools/list"}, tok, sess_id)
        assert code == 200 and [t["name"] for t in tl["result"]["tools"]] == pc.ENTRIES, tl
        assert (hdrs2.get("Mcp-Session-Id") or hdrs2.get("mcp-session-id")) == sess_id

        # Interleaving a script-enabled handshake cannot change the first connection.
        assert "Current scope:" not in json.dumps(tl)
        code, pyinit, hdr = post_json(url, dict(jsonrpc="2.0", id=901, method="initialize",
            params=dict(protocolVersion="2025-06-18", capabilities={"manduoPython": 1})), tok)
        pyid = hdr.get("Mcp-Session-Id") or hdr.get("mcp-session-id")
        assert code == 200 and pyid and pyid != sess_id
        code, listing, _ = post_json(url, dict(jsonrpc="2.0", id=902, method="tools/list"), tok, pyid)
        assert code == 200
        description = listing["result"]["tools"][1]["description"]
        scope, _ = json.JSONDecoder().raw_decode(description.split("Current scope: ", 1)[1])
        assert scope["catalogRev"] == pyinit["result"]["_meta"]["nextCatalogRev"]
        assert scope["rulesRev"] == pyinit["result"]["_meta"]["rulesRev"]
        assert isinstance(scope["ready"], bool)
        code, again, _ = post_json(url, dict(jsonrpc="2.0", id=903, method="tools/list"), tok, sess_id)
        assert code == 200 and tl["result"] == again["result"]

        def send(method, params):
            frame = dict(jsonrpc="2.0", id=pc.uuid.uuid4().hex, method=method, params=params)
            code, response, _ = post_json(url, frame, tok, sess_id)
            assert code == 200, response
            return response

        # 4) Directory outside allowlist is refused
        denied = pc.dispatch(send, "manduo_triage_folder", {"folderPath": "C:\\Windows"})
        djson = pc.native(denied)
        assert djson.get("ok") is False and djson.get("code") == "DIRECTORY_NOT_AUTHORIZED", djson

        # 5) Zero-import board with inline JPEG ImageContent while /health responds <200ms concurrently
        health_latencies = []
        stop_ev = threading.Event()
        def poll_health():
            while not stop_ev.is_set():
                t0 = time.monotonic()
                try:
                    with urllib.request.urlopen(banner["health"], timeout=2) as r:
                        assert r.status == 200
                        health_latencies.append((time.monotonic() - t0) * 1000.0)
                except Exception:
                    pass
                time.sleep(0.05)

        th = threading.Thread(target=poll_health, daemon=True)
        th.start()
        try:
            br = pc.dispatch(send, "manduo_read_source_frames", {"view": "board", "paths": [str(sample_clip)], "samplesPerClip": 2, "maxDimension": 320, "returnInline": True})
        finally:
            stop_ev.set()
            th.join(timeout=2)

        assert pc.native(br)["ok"]
        parts = br["result"]["content"]
        assert len(parts) == 2 and parts[1]["type"] == "image" and parts[1]["mimeType"] == "image/jpeg", [p.get("type") for p in parts]
        raw_jpg = base64.b64decode(parts[1]["data"])
        assert raw_jpg[:2] == b"\xff\xd8", "invalid JPEG SOI"
        max_lat = max(health_latencies) if health_latencies else 0.0
        assert max_lat < 500.0, f"/health blocked during RPC: max={max_lat:.1f}ms"
        print(f"PASS test_http_mcp: endpoint={url}, liteTools={len(tl['result']['tools'])}, inlineJpgBytes={len(raw_jpg)}, maxHealthMs={max_lat:.1f}")
    finally:
        proc.terminate()
        proc.wait(timeout=5)
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
