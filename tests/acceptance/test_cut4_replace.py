"""CUT4 B04. python -B test_cut4_replace.py <cli> <new directory> [speed|negative|embedded]"""

import json
import sys
from copy import deepcopy

import test_cut4_reliability as t


def replace(component, end=90, asset="new"):
    return dict(
        op="replaceClip",
        clipId="a",
        component=component,
        assetVersionId=asset,
        sourceStart=t.src(10),
        sourceEnd=t.src(end),
    )


def assert_history(token, before, after):
    for action, expected in [("undo", before), ("redo", after)]:
        receipt = t.invoke(action, t.project, token, "replace-" + action)
        assert receipt["ok"], receipt
        actual = t.read()
        for lane in ("videoTracks", "audioTracks"):
            assert actual[lane] == expected[lane], (action, lane, actual[lane])


def speed():
    curve = dict(
        durationMode="ripple",
        preservePitch=False,
        keys=[
            dict(source=0, speed=2, preset="hold", lastPreset="hold"),
            dict(source=40, speed=1, preset="linear", lastPreset="linear"),
        ],
    )
    for mode in ("video", "audio", "av"):
        name = "speed-" + mode
        t.setup(name)
        assert t.commit(
            0,
            t.clip("a", 0, 80),
            dict(op="setSpeedCurve", clipId="a", speed=curve, durationMode="ripple"),
            dict(
                op="setTransform",
                clipId="a",
                transform=dict(scale=1, rotationDeg=0, x=0, y=1),
            ),
            t.clip("bed", 0, 10, "A2", asset="new"),
        )["ok"]
        before = t.read()
        group = before["videoTracks"][0]["clips"][0]["linkGroupId"]
        assert group and before["audioTracks"][0]["clips"][0]["linkGroupId"] == group
        batch = dict(
            projectId="demo",
            sequenceId="seq-1",
            expectedRevision=1,
            requestId=name,
            operations=[replace(mode)],
        )
        (t.project / "request.json").write_text(json.dumps(batch))
        client = t.McpClient(t.cli.with_name("manduo-mcp.exe"))
        try:
            assert client.operation("manduo_open_project", dict(path=str(t.project)))["ok"]
            preview = client.operation("manduo_preview_edit", dict(batch=batch))
            assert preview["ok"] and t.read() == before, preview
            result = client.operation("manduo_commit_edit", dict(batch=batch))
            assert result["ok"], result
        finally:
            client.close()
        seq = t.read()
        assert seq["audioTracks"][1] == before["audioTracks"][1]
        for kind in ("video", "audio"):
            lane = kind + "Tracks"
            expected = deepcopy(before[lane][0]["clips"][0])
            if mode in ("av", kind):
                expected.update(
                    assetVersionId="new", sourceStart=t.src(10), sourceEnd=t.src(90)
                )
                for key in expected["speed"]["keys"]:
                    key["source"] += 10
            assert seq[lane][0]["clips"] == [expected], (
                mode,
                lane,
                seq[lane],
                expected,
            )
        out = t.export(seq, name)
        offset = 0 if mode == "audio" else 10
        frames = t.decode_frame_ids(out)
        assert frames == [offset + n for n in [*range(0, 40, 2), *range(40, 80)]], (
            frames
        )
        t.tone(out, 1.4, 440 if mode == "video" else 880)
        assert_history(result["undoToken"], before, seq)
        print("PASS", name, len(frames), frames[0], frames[20], frames[-1], flush=True)


def negative():
    silent = t.root / "silent.mov"
    t.run_ffmpeg("-i", t.paths["new"], "-an", "-c:v", "copy", silent)
    t.paths["silent"] = str(silent)
    t.setup("negative")
    del t.paths["silent"]
    assert t.commit(0, t.clip("a", 0, 80))["ok"]
    before = t.read()
    for label, op in [
        ("silent-audio", replace("audio", asset="silent")),
        ("silent-av", replace("av", asset="silent")),
        ("bad-component", replace("other")),
        ("null-component", replace(None)),
        ("empty-component", replace("")),
    ]:
        batch = dict(
            projectId="demo",
            sequenceId="seq-1",
            requestId=label,
            expectedRevision=1,
            operations=[dict(op="setMarker", frame=4, name="rollback"), op],
        )
        (t.project / (label + ".json")).write_text(json.dumps(batch))
        for action in ("preview", "commit"):
            result = t.invoke(action, t.project, "-", data=batch)
            assert not result["ok"], (label, action, result)
            assert t.read() == before
        print("PASS reject", label, flush=True)


def embedded():
    for mode in ("video", "audio", "av"):
        name = "embedded-" + mode
        t.setup(name)
        # Reconstruct a legacy clip with audible embedded sound through the public editor.
        assert t.commit(
            0,
            t.clip("a", 0, 75, pictureOnly=True),
            dict(op="setClipMembership", clipId="a", enabled=True, pictureOnly=False),
        )["ok"]
        before = t.read()
        assert all(not track["clips"] for track in before["audioTracks"])
        t.tone(t.export(before, name + "-before"), 0.5, 440)
        op = replace(mode, 85)
        assert t.commit(1, op, mode="preview")["ok"] and t.read() == before
        result = t.commit(1, op)
        assert result["ok"], result
        seq = t.read()
        out = t.export(seq, name)
        offset = 0 if mode == "audio" else 10
        assert t.decode_frame_ids(out) == list(range(offset, offset + 75))
        t.tone(out, 0.5, 440 if mode == "video" else 880)
        assert_history(result["undoToken"], before, seq)
        print("PASS", name, flush=True)


if __name__ == "__main__":
    for case in sys.argv[3:] or ["speed", "negative", "embedded"]:
        {"speed": speed, "negative": negative, "embedded": embedded}[case]()
