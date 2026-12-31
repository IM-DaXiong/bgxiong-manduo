#!/usr/bin/env python3
"""Verify ToolCatalog schema deduplication and --profile lite|standard|full byte budgets."""
from __future__ import annotations
import program_client as pc
import json, subprocess, sys
from pathlib import Path

def probe_profile(exe,profile):
    replies=pc.dialog(exe,[
        dict(id=1,method='initialize',params=dict(protocolVersion='2025-06-18',capabilities={})),
        dict(method='notifications/initialized'),
        dict(id=2,method='tools/list'),
        dict(id=3,method='resources/read',params=dict(uri='manduo://docs/tools.json')),
        dict(id=4,method='tools/call',params=dict(name='manduo_describe',arguments=dict(view='schema'))),
        dict(id=5,method='tools/call',params=dict(name='manduo_find',arguments={}))
    ],cwd=exe.parent,options=['--profile',profile])
    assert [t['name'] for t in replies[1]['result']['tools']]==pc.ENTRIES
    detail=json.loads(replies[2]['result']['contents'][0]['text'])
    assert detail==pc.body(replies[3])
    brief=pc.body(replies[4])
    assert [{k:v for k,v in row.items() if k not in ('inputSchema','result')}
            for row in detail['operations']]==brief['operations']
    return len(brief['operations']),len(json.dumps(replies[1],ensure_ascii=False,separators=(',',':')).encode())


def main() -> int:
    mcp_exe = Path(sys.argv[1]).resolve()
    cnt_l, b_l = probe_profile(mcp_exe, "lite")
    cnt_s, b_s = probe_profile(mcp_exe, "standard")
    cnt_f, b_f = probe_profile(mcp_exe, "full")
    print(f"Profiles: lite=({cnt_l} tools, {b_l} B), standard=({cnt_s} tools, {b_s} B), full=({cnt_f} tools, {b_f} B)")
    assert cnt_l <= 24, f"lite tool count exceeded 24: {cnt_l}"
    assert cnt_l < cnt_s < cnt_f, (cnt_l, cnt_s, cnt_f)
    assert b_l <= 18500, f"lite profile exceeded budget: {b_l} B"
    assert b_s <= 28000, f"standard profile exceeded budget: {b_s} B"
    assert b_f <= 62500, f"full profile exceeded budget: {b_f} B"
    print("PASS test_mcp_profiles")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
