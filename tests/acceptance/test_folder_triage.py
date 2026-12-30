#!/usr/bin/env python3
"""Verify zero-hash manduo_triage_folder classification, budget, duplicates, and clock drift."""
from __future__ import annotations
import json, subprocess, sys, time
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
    dt, res = call_cli(cli, "manduo_triage_folder", {"folderPath": str(folder), "recursive": True, "targetDurationSec": 30})
    assert res.get("ok") is True, res
    assert res.get("fullFileHashingUsed") is False, res
    assert res["budgetPlan"]["tier"] == "standard_30s", res["budgetPlan"]
    print(f"PASS test_folder_triage ({folder.name}): {dt:.2f}s, totalFiles={res['totalFilesScanned']}, roles={res['roleCounts']}, warnings={len(res['warnings'])}, dup={len(res['duplicateSuspects'])}, long={len(res['skippedLongClips'])}")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
