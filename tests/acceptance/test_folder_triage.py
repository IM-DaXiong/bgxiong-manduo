#!/usr/bin/env python3
"""Verify zero-hash manduo_triage_folder classification, budget, duplicates, and clock drift."""
from __future__ import annotations
import json, subprocess, sys, time, tempfile
from pathlib import Path

def call_cli(cli: Path, tool: str, args: dict) -> tuple[float, dict]:
    t0 = time.perf_counter()
    p = subprocess.run(
        [str(cli), "call", tool, "-", "-"],
        input=json.dumps(args, ensure_ascii=False),
        capture_output=True, text=True, encoding="utf-8", errors="replace",
        cwd=str(cli.parent), timeout=60,
    )
    return time.perf_counter() - t0, json.loads(p.stdout.strip())

def main() -> int:
    cli = Path(sys.argv[1]).resolve()
    folder = Path(sys.argv[2]).resolve()
    with tempfile.TemporaryDirectory() as tmp:
        for i in range(9):
            (Path(tmp)/f"ref{i}.jpg").write_bytes(b"fixture")
        names=[]
        for offset in range(0,9,3):
            _, page=call_cli(cli, "manduo_triage_folder", {"folderPath":tmp,"offset":offset,"limit":3})
            assert page["totalCandidates"]==9 and page["truncated"]==(offset<6)
            names.extend(c["name"] for c in page["candidates"])
        assert len(set(names))==9
    dt, res = call_cli(cli, "manduo_triage_folder", {"folderPath": str(folder), "recursive": True,
                         "targetDurationSec": 30, "limit": 2000, "includeDelivered": True})
    assert res.get("ok") is True, res
    assert res.get("fullFileHashingUsed") is False, res
    assert res["budgetPlan"]["tier"] == "standard_30s", res["budgetPlan"]
    by_name = {c["name"]: c for c in res.get("candidates", [])}
    if folder.name == "20250601-伊诺宝坻":
        assert "0601-宝坻预告.m4v" in by_name
    if folder.name == "20250419-恒大":
        assert "250419_0083_MIX.wav" in by_name
    if folder.name == "20230618-老电车":
        assert by_name["PS1_2386.MOV"]["clockDriftSuspected"]
    if folder.name == "20231003-枫林香":
        assert "20231003_S33364.MP4" in by_name
    if "20231003_S33364.MP4" in by_name:
        assert by_name["20231003_S33364.MP4"]["role"] == "raw_clip", by_name["20231003_S33364.MP4"]
    if "250419_0083_MIX.wav" in by_name:
        assert by_name["250419_0083_MIX.wav"]["role"] == "long_audio_recording", by_name["250419_0083_MIX.wav"]
    if folder.name == "20231003-枫林香":
        notes = res.get("contextNotes", [])
        assert any("previewText" in n and len(n["previewText"]) > 10 for n in notes), notes
        assert res.get("referenceGraphicCount", 0) == 16, res.get("referenceGraphicCount")
    print(f"PASS test_folder_triage ({folder.name}): {dt:.2f}s, totalFiles={res['totalFilesScanned']}, roles={res['roleCounts']}, refGfx={res.get('referenceGraphicCount', 0)}, warnings={len(res['warnings'])}, dup={len(res['duplicateSuspects'])}, long={len(res['skippedLongClips'])}")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
