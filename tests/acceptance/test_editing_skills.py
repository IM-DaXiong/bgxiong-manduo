#!/usr/bin/env python3
"""Verify editing-skill/v1 discovery, MCP prompts/list + prompts/get, neutral fallback, and validation."""
from __future__ import annotations
import program_client as pc
import json, os, shutil, subprocess, sys, tempfile
from pathlib import Path

def main() -> int:
    mcp_exe = Path(sys.argv[1]).resolve()
    skills_dir = Path(sys.argv[2]).resolve()
    env = os.environ.copy()
    env["MANDUO_SKILLS_DIR"] = str(skills_dir)

    with tempfile.TemporaryDirectory(prefix="manduo-skills-bad-") as raw:
        # Scope all mutable profiles to the test. Never edit a signed install.
        env["MANDUO_SKILLS_DIR"] = raw
        for src in skills_dir.iterdir():
            if (src/"profile.json").is_file():
                shutil.copytree(src, Path(raw)/src.name)
        demo = Path(raw) / "demo-style"
        demo.mkdir()
        profile = json.loads((skills_dir/"highlight-cinematic"/"profile.json").read_text(encoding="utf-8"))
        profile["id"] = "demo-style"
        def write_profile(value):
            (demo/"profile.json").write_text(json.dumps(value),encoding="utf-8")
        write_profile(profile)
        # Also inject a bad schema in the actual discovery root.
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

            ls = pc.native(pc.dispatch(lambda m,p: rpc(4,m,p),"manduo_list_skills",{}))
            assert ls.get("ok") and ls.get("neutralDefaultAvailable") and len(ls["skills"]) >= 5, ls

            gs_none = pc.native(pc.dispatch(lambda m,p: rpc(5,m,p),"manduo_get_skill",{}))
            assert gs_none.get("ok") and gs_none.get("isNeutralDefault") is True, gs_none

            gs_hi = pc.native(pc.dispatch(lambda m,p: rpc(6,m,p),"manduo_get_skill",{"skillId": "highlight-cinematic", "targetDurationSec": 30}))
            assert gs_hi.get("ok") and gs_hi["durationPreset"]["shotCount"] == [8, 14], gs_hi
            def inspect(i):
                result=pc.dispatch(lambda m,p:rpc(i,m,p),"manduo_get_skill",{"skillId":"demo-style","targetDurationSec":30})
                return pc.native(result)
            assert inspect(7)["durationPreset"]["shotSec"] == [1.5,4.0]
            profile["durationPresets"]["30"]["shotSec"] = [1.7,3.8]
            write_profile(profile)
            assert inspect(8)["durationPreset"]["shotSec"] == [1.7,3.8]
            write_profile(dict(profile,assets={"lut":"../outside.cube"}))
            assert not inspect(9)["ok"]
            del profile["version"]
            write_profile(profile)
            assert not inspect(10)["ok"]
            print(f"PASS test_editing_skills: {len(ls['skills'])} skills discovered, prompts/list={len(pl)}, neutral fallback OK")
        finally:
            proc.terminate()
            proc.wait(timeout=5)
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
