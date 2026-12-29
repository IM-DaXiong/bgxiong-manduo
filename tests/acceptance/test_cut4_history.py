"""Open 50 edits from the previous runtime and undo across the v9 migration."""

import sqlite3
import sys
from contextlib import closing
from pathlib import Path
import test_cut4_reliability as t

current = t.cli
t.cli = Path(sys.argv[3]).resolve()
t.setup("v6")
assert t.commit(0, t.clip("v", 0, 75))["ok"]
tokens = []
for i in range(1, 51):
    ret = t.commit(i, dict(op="setMarker", frame=i, name=str(i)))
    assert ret["ok"], ret
    tokens.append(ret["undoToken"])
db = t.project / "project.manduo"


def check(path, version):
    with closing(sqlite3.connect(path)) as sql:
        assert sql.execute("PRAGMA quick_check").fetchone() == ("ok",)
        assert not sql.execute("PRAGMA foreign_key_check").fetchall()
        assert sql.execute("SELECT schema_version FROM project").fetchone() == (
            version,
        )
        assert sql.execute("SELECT count(*) FROM history_stack").fetchone() == (50,)
        assert sql.execute("SELECT count(*) FROM clip").fetchone() == (2,)


check(db, 6)
t.cli = current
assert len(t.read()["markers"]) == 50
check(db, 9)
(backup,) = list(t.project.glob("pre-v9-*.manduo"))
check(backup, 6)

# Old edit_detail stored marker names and no clip effects or transition fields.
def revert(request, mode="preview", **opts):
    payload = dict(mode=mode, targetRequestId=request, expectedRevision=t.read()["revision"],
                   requestId="revert-" + request, **opts)
    return t.invoke("revert-edit", t.project, "-", data=payload)


assert revert("req50")["previewRef"] and len(t.read()["markers"]) == 50
for i, token in reversed(list(enumerate(tokens))):
    r = t.invoke("undo", t.project, token, "rollback-" + str(i))
    assert r["ok"], r
    assert len(t.read()["markers"]) == i
check(db, 9)
assert not t.read()["markers"]
assert len(list(t.project.glob("pre-v9-*.manduo"))) == 1
print("PASS v6 -> v9, foreign keys, 50 undo steps, original linked pair and backup")

preview = revert("req0")
removed = revert("req0", "commit", previewRef=preview["previewRef"])
assert removed["ok"] and not any(track["clips"] for track in t.read()["videoTracks"] + t.read()["audioTracks"])
assert t.invoke("undo", t.project, removed["undoToken"], "restore-pair")["ok"]
seq = t.read()
clip = next(c for track in seq["videoTracks"] for c in track["clips"] if c["clipId"] == "v")
clip["transform"]["effects"]["blend"] = "multiply"
assert t.commit(seq["revision"], dict(op="setTransform", clipId="v", transform=clip["transform"]))["ok"]
after = t.read()
assert not revert("req0")["ok"] and t.read() == after
print("PASS legacy marker and clip reversal, new effects remain protected")
