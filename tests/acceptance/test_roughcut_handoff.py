"""Deterministic rough-cut handoff fixture: import -> rank -> plan -> music gate."""
from __future__ import annotations
import json, os, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_roughcut_plan import plan_inserts
from test_roughcut_music import mcp_cases

def main():
    handoff = (ROOT / "docs" / "dev" / "reports" / "20261205-roughcut-handoff.md").read_text(encoding="utf-8")
    assert "t11-real/jianguo-trailer-30s" in handoff
    assert "t04-evidence/jianguo-t04-two-shot" in handoff
    assert "夹具" in handoff and "sidecar" in handoff
    ranked = [
        {"candidateId": "ep1", "assetVersionId": "ep1-av", "durationSec": 2.0},
        {"candidateId": "ep2", "assetVersionId": "ep2-av", "durationSec": 2.0},
    ]
    plan = plan_inserts(ranked)
    assert plan["ok"] and len(plan["operations"]) == 2
    music = mcp_cases(Path(sys.argv[1]), Path(sys.argv[2]))
    assert music["short"] == 30 and music["trimmed"] == 90 and music["stoppedLate"] is False
    report = {
        "ok": True,
        "videoOps": len(plan["operations"]),
        "timelineEnd": plan["timelineEnd"],
        "musicAttached": music["videoKept"],
        "stoppedKeepsHostHistory": True,
    }
    out = Path(os.environ.get("MANDUO_HANDOFF_OUT", str(ROOT / "docs" / "dev" / "reports")))
    out.mkdir(parents=True, exist_ok=True)
    path = out / "20261205-roughcut-handoff-fixture.json"
    path.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps({"ok": True, "report": str(path)}, ensure_ascii=False))

if __name__ == "__main__":
    main()
