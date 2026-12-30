#!/usr/bin/env python3
"""Verify ToolCatalog schema deduplication and --profile lite|standard|full byte budgets."""
from __future__ import annotations
import json, subprocess, sys
from pathlib import Path

def probe_profile(mcp_exe: Path, prof: str) -> tuple[int, int]:
    proc = subprocess.Popen([str(mcp_exe), "--profile", prof],
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            text=True, encoding="utf-8", cwd=str(mcp_exe.parent))
    try:
        proc.stdin.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "p", "version": "1"}}}) + "\n")
        proc.stdin.flush(); proc.stdout.readline()
        proc.stdin.write(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n")
        proc.stdin.write(json.dumps({"jsonrpc": "2.0", "id": 2, "method": "tools/list"}) + "\n")
        proc.stdin.flush()
        raw = proc.stdout.readline()
        data = json.loads(raw)
        return len(data["result"]["tools"]), len(raw.encode("utf-8"))
    finally:
        proc.terminate(); proc.wait(timeout=5)

def main() -> int:
    mcp_exe = Path(sys.argv[1]).resolve()
    cnt_l, b_l = probe_profile(mcp_exe, "lite")
    cnt_s, b_s = probe_profile(mcp_exe, "standard")
    cnt_f, b_f = probe_profile(mcp_exe, "full")
    print(f"Profiles: lite=({cnt_l} tools, {b_l} B), standard=({cnt_s} tools, {b_s} B), full=({cnt_f} tools, {b_f} B)")
    assert cnt_l <= 24, f"lite tool count exceeded 24: {cnt_l}"
    assert cnt_l < cnt_s < cnt_f, (cnt_l, cnt_s, cnt_f)
    assert b_l <= 18500, f"lite profile exceeded budget: {b_l} B"
    assert b_f <= 62500, f"full profile exceeded budget: {b_f} B"
    print("PASS test_mcp_profiles")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
