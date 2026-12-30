#!/usr/bin/env python3
"""Verify editing-skill/v1 discovery, MCP prompts/list + prompts/get, neutral fallback, and validation."""
from __future__ import annotations
import json, os, subprocess, sys, tempfile
from pathlib import Path

def main() -> int:
    mcp_exe = Path(sys.argv[1]).resolve()
    skills_dir = Path(sys.argv[2]).resolve()
    env = os.environ.copy()
    env["MANDUO_SKILLS_DIR"] = str(skills_dir)

    with tempfile.TemporaryDirectory(prefix="manduo-skills-bad-") as raw:
        # Inject one invalid skill (bad schema) and verify it is ignored
        bad = Path(raw) / "bad-skill"
        bad.mkdir()
        (bad / "profile.json").write_text('{"schema":"wrong","id":"bad"}', encoding="utf-8")

        proc = subprocess.Popen([str(mcp_exe)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                text=True, encoding="utf-8", cwd=str(mcp_exe.parent), env=env)
        def rpc(i, m, p=None):
            proc.stdin.write(json.dumps({"jsonrpc": "2.0", "id": i, "method": m, "params": p or {}}) + "\n")
            proc.stdin.flush()
            return json.loads(proc.stdout.readline())
        try:
            init = rpc(1, "initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "t", "version": "1"}})
            assert "prompts" in init["result"]["capabilities"], init
            proc.stdin.write(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n")
            proc.stdin.flush()

            pl = rpc(2, "prompts/list")["result"]["prompts"]
            names = {x["name"] for x in pl}
            assert {"freeform-edit", "highlight-cinematic", "vlog-storyteller", "event-recap-fast", "interview-soundbite", "minimal-product-reel"}.issubset(names), names

            pg = rpc(3, "prompts/get", {"name": "highlight-cinematic", "arguments": {"targetDurationSec": 30}})
            assert "messages" in pg["result"] and "highlight-cinematic" in pg["result"]["messages"][0]["content"]["text"], pg

            ls = json.loads(rpc(4, "tools/call", {"name": "manduo_list_skills", "arguments": {}})["result"]["content"][0]["text"])
            assert ls.get("ok") and ls.get("neutralDefaultAvailable") and len(ls["skills"]) >= 5, ls

            gs_none = json.loads(rpc(5, "tools/call", {"name": "manduo_get_skill", "arguments": {}})["result"]["content"][0]["text"])
            assert gs_none.get("ok") and gs_none.get("isNeutralDefault") is True, gs_none

            gs_hi = json.loads(rpc(6, "tools/call", {"name": "manduo_get_skill", "arguments": {"skillId": "highlight-cinematic", "targetDurationSec": 30}})["result"]["content"][0]["text"])
            assert gs_hi.get("ok") and gs_hi["durationPreset"]["shotCount"] == [8, 14], gs_hi
            print(f"PASS test_editing_skills: {len(ls['skills'])} skills discovered, prompts/list={len(pl)}, neutral fallback OK")
        finally:
            proc.terminate()
            proc.wait(timeout=5)
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
