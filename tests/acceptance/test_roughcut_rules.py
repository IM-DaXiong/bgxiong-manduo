"""EditingSkills unified loader: packaged skills discovery + read-only SQL contract."""
from __future__ import annotations

import json
import os
import sqlite3
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SKILL_SRC = Path(os.environ.get(
    "MANDUO_ROUGHCUT_SKILL",
    ROOT.parent / "bgxiong-content-skills" / "skills" / "story-trailer-roughcut",
))
CLI = Path(sys.argv[1] if len(sys.argv) > 1 else ROOT / "build" / "windows-msvc-x64-release" / "manduo-cli.exe")
EXPECTED_PACKAGED = {
    "highlight-cinematic",
    "vlog-storyteller",
    "event-recap-fast",
    "interview-soundbite",
    "minimal-product-reel",
}


def main():
    assert CLI.is_file(), f"missing CLI: {CLI}"
    env = os.environ.copy()
    env.pop("MANDUO_SKILLS_DIR", None)
    p = subprocess.run(
        [str(CLI), "call", "manduo_list_skills", "-", "-"],
        input="{}",
        capture_output=True,
        text=True,
        encoding="utf-8",
        cwd=str(CLI.parent),
        env=env,
    )
    assert p.returncode == 0, (p.returncode, p.stdout, p.stderr)
    data = json.loads(p.stdout)
    assert data.get("ok") is True, data
    ids = {s["id"] for s in data.get("skills", [])}
    missing = EXPECTED_PACKAGED - ids
    assert not missing, f"missing packaged editing skills: {sorted(missing)}; got {sorted(ids)}"

    # Verify story-trailer-roughcut SQL contract still ranks properly when present
    assert (SKILL_SRC / "SKILL.md").is_file(), SKILL_SRC
    defaults = json.loads((SKILL_SRC / "resources" / "defaults.json").read_text(encoding="utf-8"))
    sql = (SKILL_SRC / "resources" / "select-candidates.sql").read_text(encoding="utf-8")
    assert ":target_duration_sec" in sql and "FROM candidates" in sql
    con = sqlite3.connect(":memory:")
    con.execute(
        "CREATE TABLE candidates(candidate_id TEXT PRIMARY KEY, asset_version_id TEXT, source_node_id TEXT,"
        " duration_sec REAL, is_current INT, available INT, description TEXT, tags_json TEXT)"
    )
    con.executemany(
        "INSERT INTO candidates VALUES(?,?,?,?,?,?, '', '[]')",
        [("c1", "av1", "n1", 2.0, 1, 1), ("c2", "av2", "n2", 3.0, 1, 1), ("c3", "av3", "n3", 10.0, 1, 0), ("c0", "av0", "n0", 2.4, 1, 1)],
    )
    q = sql.replace(":target_duration_sec", "30").replace(":tolerance_sec", "3").replace(":limit", "10")
    ranked = list(con.execute(q))
    assert ranked and ranked[0][0] == "c2", ranked

    # Verify neutral fallback via manduo_get_skill
    p_get = subprocess.run(
        [str(CLI), "call", "manduo_get_skill", "-", "-"],
        input=json.dumps({"skillId": "highlight-cinematic", "targetDurationSec": 30}),
        capture_output=True,
        text=True,
        encoding="utf-8",
        cwd=str(CLI.parent),
        env=env,
    )
    g = json.loads(p_get.stdout)
    assert g.get("ok") is True and g.get("skillId") == "highlight-cinematic", g
    print(json.dumps({"ok": True, "skills": sorted(ids), "top": ranked[0][0], "legacySkillId": defaults["skillId"]}, ensure_ascii=False))


if __name__ == "__main__":
    main()
