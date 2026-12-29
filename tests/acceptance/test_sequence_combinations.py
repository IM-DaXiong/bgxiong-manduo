"""Cross-sequence operations that worked separately but lost their target or layer."""

from test_nested_sequences import t, read, seq, render
import sys


def layers():
    t.setup("layers")
    top = t.clip("top", 0, 25, track="V2", asset="new", pictureOnly=True)
    top.update(sourceStart=t.src(40), sourceEnd=t.src(65))
    r = t.commit(0, t.clip("base", 0, 25), top)
    assert r["ok"], r
    expected = t.decode_frame_ids(render("before"))
    assert expected == list(range(40, 65)), expected
    made = seq("compound", 1, clipIds=["base"], name="底层")
    assert made["ok"], made
    nested = t.decode_frame_ids(render("compound"))
    assert nested == expected, nested
    copy = seq("copy", 2, name="复制")["sequenceId"]
    assert t.decode_frame_ids(render("copy", copy)) == expected
    ref = read("seq-1")["nested"][0]
    assert seq("dissolve", 3, refId=ref["id"])["ok"]
    assert t.decode_frame_ids(render("flat")) == expected
    t.tone(t.root / "flat.mp4", 0.4, 440)


def ripple():
    t.setup("nested-ripple")
    assert t.commit(0, t.clip("lead", 0, 25), t.clip("tail", 25, 50))["ok"]
    assert seq("compound", 1, clipIds=["tail"], name="后段")["ok"]
    cut = dict(
        op="extractRange",
        timeline=dict(begin=0, end=25),
        tracks=["V1", "A1"],
        splitPrefix="cut",
    )
    reply = t.commit(2, cut)
    assert reply["ok"], reply

    def check(pos):
        r = read("seq-1")["nested"][0]
        assert (r["begin"], r["end"]) == (pos, pos + 25), r

    check(0)
    assert t.invoke("undo", t.project, reply["undoToken"], "undo-cut")["ok"]
    check(25)
    cut["timeline"]["end"] = 30
    for mode in ["preview", "commit"]:
        bad = t.commit(4, cut, mode=mode)
        assert not bad["ok"] and bad["error"]["code"] == "nested_boundary", bad
        check(25)


def target():
    t.setup("ambiguous")
    assert seq("new", 0, name="第二条")["ok"]

    def media(**kw):
        return t.invoke(
            "call",
            "manduo_motion_project",
            t.project,
            "-",
            data=dict(action="local.media", **kw),
        )

    assert media(sequenceId="seq-1")["ok"]
    r = media()
    assert not r["ok"] and r["code"] == "motion_target_required", r.keys()


def bitrate():
    import subprocess
    import sqlite3
    import json
    from contextlib import closing

    t.setup("bitrate")
    assert t.commit(
        0, t.clip("picture", 0, 50), t.clip("bed", 0, 50, track="A2", asset="new")
    )["ok"]
    bits = int(
        subprocess.check_output(
            [
                "ffprobe",
                "-v",
                "error",
                "-select_streams",
                "v:0",
                "-show_entries",
                "stream=bit_rate",
                "-of",
                "csv=p=0",
                t.paths["old"],
            ]
        )
    )
    auto = (bits + 500) // 1000
    assert auto > 0
    for name, settings, expected in [
        ("auto", {}, auto),
        ("manual", {"kbps": 1270}, 1270),
        ("scaled", {"width": 640, "height": 360}, 0),
    ]:
        reply = t.invoke(
            "export-job",
            t.project,
            "-",
            data=dict(
                sequenceId="seq-1", outputPath=str(t.root / (name + ".mp4")), **settings
            ),
        )
        assert reply["ok"], reply
        with closing(sqlite3.connect(t.project / "project.manduo")) as db:
            receipt = json.loads(
                db.execute(
                    "SELECT result FROM job WHERE job_id=? AND status='completed'",
                    (reply["jobId"],),
                ).fetchone()[0]
            )
        assert receipt["manifest"]["encoding"]["targetKbps"] == expected, receipt
    assert (
        t.export(t.read(), "snapshot-auto").read_bytes()
        == (t.root / "auto.mp4").read_bytes()
    )


if __name__ == "__main__":
    failures = []
    for key in sys.argv[3:] or ["layers", "ripple", "target", "bitrate"]:
        try:
            globals()[key]()
            print("PASS", key)
        except Exception as e:
            print("FAIL", key, str(e)[:300])
            failures.append(key)
    assert not failures, failures
