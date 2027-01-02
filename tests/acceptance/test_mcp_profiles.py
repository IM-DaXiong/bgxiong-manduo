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
    assert [{k:v for k,v in row.items() if k not in ('inputSchema','result','example')}
            for row in detail['operations']]==brief['operations']
    examples=[row for row in detail['operations'] if row['operationId'] in (
        'manduo_dump_sequence','manduo_transcribe_source','manduo_read_source_audio','manduo_read_source_frames')]
    assert examples and all('example' in row and row['example']['op']==row['operationId'] for row in examples)
    reads=pc.dialog(exe,[
        dict(id=1,method='initialize',params=dict(protocolVersion='2025-06-18',capabilities={})),
        dict(method='notifications/initialized'),
        dict(id=2,method='tools/call',params=dict(name='manduo_find',arguments=dict(effect='read',limit=200)))
    ],cwd=exe.parent,options=['--profile',profile])
    found=pc.body(reads[1])['operations']
    expected=[row['operationId'] for row in detail['operations'] if row['effect']=='read']
    assert [row['operationId'] for row in found]==expected[:len(found)]
    assert all(row['effect']=='read' for row in found)
    live=pc.dialog(exe,[
        dict(id=1,method='initialize',params=dict(protocolVersion='2025-06-18',capabilities={})),
        dict(method='notifications/initialized'),
        dict(id=2,method='tools/call',params=dict(name='manduo_describe',arguments=dict(view='version')))
    ],cwd=exe.parent,options=['--profile',profile])
    catalog=pc.body(live[1])['catalogRev']
    status=pc.dialog(exe,[
        dict(id=1,method='initialize',params=dict(protocolVersion='2025-06-18',capabilities={})),
        dict(method='notifications/initialized'),
        dict(id=2,method='tools/call',params=dict(name='manduo_read',arguments=dict(
            programVersion=1,programId='conn',catalogRev=catalog,
            steps=[dict(id='s',op='manduo_connection_status',args={})],**{'return':{'$ref':'s#'}})))
    ],cwd=exe.parent,options=['--profile',profile])
    conn=pc.body(status[1])
    assert conn['state']=='succeeded' and conn['output']['transport']=='stdio' and conn['output']['binding']=={'kind':'host'}
    assert 'list_workspaces' in conn['output']['nextStep']
    for row in examples:
        checked=pc.dialog(exe,[
            dict(id=1,method='initialize',params=dict(protocolVersion='2025-06-18',capabilities={})),
            dict(method='notifications/initialized'),
            dict(id=2,method='tools/call',params=dict(name='manduo_check',arguments=dict(
                programVersion=1,programId='ex-'+row['operationId'],catalogRev=catalog,
                steps=[row['example']],**{'return':{'$ref':row['example']['id']+'#'}})))
        ],cwd=exe.parent,options=['--profile',profile])
        assert pc.body(checked[1])['state']=='checked', (profile, row['operationId'], pc.body(checked[1]))
    return len(brief['operations']),len(json.dumps(replies[1],ensure_ascii=False,separators=(',',':')).encode())


def main() -> int:
    mcp_exe = Path(sys.argv[1]).resolve()
    cnt_l, b_l = probe_profile(mcp_exe, "lite")
    cnt_s, b_s = probe_profile(mcp_exe, "standard")
    cnt_f, b_f = probe_profile(mcp_exe, "full")
    print(f"Profiles: lite=({cnt_l} tools, {b_l} B), standard=({cnt_s} tools, {b_s} B), full=({cnt_f} tools, {b_f} B)")
    assert (cnt_l, cnt_s, cnt_f) == (28, 52, 92), (cnt_l, cnt_s, cnt_f)
    assert b_l <= 18500, f"lite profile exceeded budget: {b_l} B"
    assert b_s <= 28000, f"standard profile exceeded budget: {b_s} B"
    assert b_f <= 62500, f"full profile exceeded budget: {b_f} B"
    print("PASS test_mcp_profiles")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
