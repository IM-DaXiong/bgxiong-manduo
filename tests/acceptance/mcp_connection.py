"""Drive the server referenced by the user's installed MCP connection manifest."""
import program_client as pc
import json
import os
from pathlib import Path
import subprocess
import sys

REQUIRED_EDIT_TOOLS = (
    "manduo_create_project",
    "manduo_open_project",
    "manduo_import_asset",
    "manduo_preview_edit",
    "manduo_commit_edit",
    "manduo_dump_sequence",
    "manduo_find_marked_clips", "manduo_map_timeline", "manduo_plan_card_replacement", "manduo_verify_card_replacement",
)
REQUIRED_ROUGHCUT_TOOLS = (
    "manduo_import_canvas",
    "manduo_run_start",
    "manduo_run_status",
    "manduo_run_observe",
    "manduo_run_stop",
    "manduo_run_finish",
)


def run_register_self_test() -> None:
    """Probe stubs and Cursor-fragment behavior without touching the installed package."""
    import tempfile
    import textwrap
    root = Path(tempfile.mkdtemp(prefix="manduo-register-"))
    stub = root / "stub.py"
    stub.write_text(textwrap.dedent('''
        import json, os, sys
        mode = os.environ.get("MANDUO_STUB_MODE", "full")
        tools = [
            "manduo_connection_status",
            "manduo_create_project", "manduo_open_project", "manduo_import_asset",
            "manduo_preview_edit", "manduo_commit_edit", "manduo_dump_sequence",
        ]
        if mode == "old16":
            tools += ["manduo_project_status", "manduo_undo", "manduo_redo", "manduo_search",
                      "manduo_save_as", "manduo_capabilities", "manduo_list_analysis",
                      "manduo_detect_cuts", "manduo_apply_cuts"]
        elif mode == "full":
            tools += ["manduo_find_marked_clips", "manduo_map_timeline", "manduo_plan_card_replacement", "manduo_verify_card_replacement", "manduo_import_canvas", "manduo_run_start", "manduo_run_status",
                      "manduo_run_observe", "manduo_run_stop", "manduo_run_finish"]
        elif mode == "sleep":
            import time
            time.sleep(30)
        sys.stdin.read()
        if mode != "sleep":
            print(json.dumps({"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18","serverInfo":{"name":"bgxiong-manduo"}}}))
            names=["manduo_"+x for x in ("find","describe","check","read","run")] if mode=="full" else tools
            print(json.dumps({"jsonrpc":"2.0","id":2,"result":{"tools":[{"name": name} for name in names]}}))
            if mode=="full":
                page=dict(catalogRev="fixture",programVersion=1,operations=[dict(operationId=n) for n in tools])
                print(json.dumps(dict(jsonrpc="2.0",id=3,result=dict(content=[dict(type="text",text=json.dumps(page))]))))
            else:
                print(json.dumps(dict(jsonrpc="2.0",id=3,error=dict(code=-32602,message="unknown tool"))))
    ''').strip() + "\n", encoding="utf-8")
    cmd = root / "stub.cmd"
    cmd.write_text('@echo off\r\npython "%~dp0stub.py"\r\n', encoding="ascii")
    guide = root / "guide.md"
    guide.write_text("bgxiong-manduo mcp-connect " + " ".join(REQUIRED_EDIT_TOOLS) + "\n", encoding="utf-8")
    script = Path(__file__).resolve().parents[2] / "scripts" / "register-mcp.ps1"
    def invoke(mode: str, extra: list[str], timeout: int = 30) -> subprocess.CompletedProcess:
        env = os.environ.copy()
        env["MANDUO_STUB_MODE"] = mode
        return subprocess.run(
            ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script),
             "-Server", str(cmd), "-Guide", str(guide), *extra],
            capture_output=True, text=True, encoding="utf-8", errors="replace", env=env, timeout=timeout,
        )
    old = invoke("old16", ["-ProbeOnly"])
    assert old.returncode != 0, old.stdout + old.stderr
    assert "MissingRoughCut" in (old.stderr + old.stdout)
    assert "manduo_run_start" in (old.stderr + old.stdout)
    assert "incompatible_program" in (old.stderr + old.stdout)
    full = invoke("full", ["-ProbeOnly"])
    assert full.returncode == 0, full.stderr
    assert "full-roughcut" in full.stdout
    cursor = root / "cursor.json"
    cursor.write_text(json.dumps({"mcpServers": {"other": {"command": "creator"}}, "keep": True}), encoding="utf-8")
    diff = invoke("full", ["-CursorConfig", str(cursor), "-ProbeOnly"])
    assert diff.returncode != 0 and "CURSOR_DIFF" in (diff.stdout + diff.stderr)
    original = cursor.read_text(encoding="utf-8")
    assert "creator" in original and "bgxiong-manduo" not in original
    denied = invoke("full", ["-CursorConfig", str(cursor), "-ApplyCursor", "-ProbeOnly"])
    assert denied.returncode != 0 and cursor.read_text(encoding="utf8")==original
    # Exercise the actual Cursor write block on a disposable file. Stop the
    # script before the machine registration section, even on success.
    source = script.read_text(encoding="utf-8-sig")
    boundary = "$guideText = Get-Content -Raw -Encoding UTF8 -LiteralPath $Guide"
    assert source.count(boundary)==1
    script = root/"probe-cursor.ps1"
    script.write_text(source.split(boundary)[0],encoding="utf-8-sig")
    applied = invoke("full", ["-CursorConfig", str(cursor), "-ApplyCursor"])
    assert applied.returncode == 0, applied.stderr
    merged = json.loads(cursor.read_text(encoding="utf-8"))
    assert "other" in merged["mcpServers"] and merged["keep"] is True
    assert "bgxiong-manduo" in merged["mcpServers"]
    again = invoke("full", ["-CursorConfig", str(cursor), "-ApplyCursor"])
    assert "CURSOR_UNCHANGED" in (again.stdout + again.stderr)
    bad = root / "bad.json"
    bad.write_text("{", encoding="utf-8")
    broken = invoke("full", ["-CursorConfig", str(bad), "-ApplyCursor"])
    assert broken.returncode != 0 and bad.read_text(encoding="utf-8") == "{"
    print("PASS: register probe rejects an old tool list, accepts a full list, and merges one Cursor entry")


if "--self-test" in sys.argv:
    run_register_self_test()
    raise SystemExit(0)

directory = (Path(sys.argv[1]) if len(sys.argv) > 1 else
             Path(os.environ["LOCALAPPDATA"]) / "BGXiong/Manduo/mcp-connect")
manifest = json.loads((directory / "mcp.json").read_text(encoding="utf-8"))
entry = manifest["mcpServers"]["bgxiong-manduo"]
guide = (directory / "接入说明.md").read_text(encoding="utf-8").strip()
command = [entry["command"], *entry.get("args", [])]
cwd = entry.get("cwd") or str(Path(entry["command"]).resolve().parent)
meta = manifest.get("manduo") or {}

for version in ("2025-11-25", "2025-06-18"):
    messages = [
        {"id": 1, "method": "initialize", "params": {"protocolVersion": version, "capabilities": {},
                                                     "clientInfo": {"name": "connection-acceptance", "version": "1"}}},
        {"method": "notifications/initialized"},
        {"id": 2, "method": "tools/list"},
        pc.instruction(3,"manduo_connection_status",{}),
        {"id": 4, "method": "resources/list"},
        {"id": 5, "method": "resources/read", "params": {"uri":"manduo://docs/connect"}},
        {"id": 6, "method": "tools/call", "params": {"name": "unknown"}},
    ]
    messages.append(dict(id=7,method="tools/call",params=dict(name="manduo_find",arguments={})))
    replies=pc.dialog(command[0],messages,options=command[1:],cwd=cwd,timeout=20)
    assert [r["id"] for r in replies]==list(range(1,8))
    init, catalog, call, resources, read = [r["result"] for r in replies[:5]]
    assert init["serverInfo"]["name"]=="bgxiong-manduo" and init["protocolVersion"]==version
    assert [t["name"] for t in catalog["tools"]]==pc.ENTRIES
    names=[t["operationId"] for t in pc.body(replies[-1])["operations"]]
    assert "manduo_connection_status" in names
    missing = [name for name in (*REQUIRED_EDIT_TOOLS, *REQUIRED_ROUGHCUT_TOOLS) if name not in names]
    assert not missing, (
        f"registered MCP is missing edit tools {missing}; got {names}. "
        f"packageRoot={meta.get('packageRoot')!r} server={entry['command']!r}. "
        "Re-run scripts/register-mcp.ps1 against the current complete development package."
    )
    assert pc.native(call)["scope"] == "connection-discovery"
    guides = [r for r in resources["resources"] if r["uri"] == "manduo://docs/connect"]
    assert len(guides) == 1 and guides[0]["mimeType"] == "text/markdown"
    server_guide = read["contents"][0]["text"].strip()
    assert server_guide and "bgxiong-manduo" in server_guide and "mcp-connect" in server_guide
    for required in REQUIRED_EDIT_TOOLS:
        assert required in guide, f"registered guide must document {required}"
    # Disk guide is updated by register-mcp; embedded guide updates on rebuild. Both must stay usable.
    assert replies[5]["error"]["code"] == -32602
print("PASS: installed stdio identity, both handshakes, required edit tools by name, discovery, guide")
print("SERVER", entry["command"])
print("TOOLS", ",".join(names))
