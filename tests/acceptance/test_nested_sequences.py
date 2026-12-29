"""Exercise one database across independent CLI processes, including stale IDs."""

import test_cut4_reliability as t
import sys


def seq(action, revision=0, root="seq-1", **params):
    return t.invoke(
        "call",
        "manduo_sequence",
        t.project,
        "-",
        data=dict(
            action=action,
            sequenceId=root,
            expectedRevision=revision,
            requestId=f"manage-{revision}",
            **params,
        ),
    )


def read(key):
    return t.invoke("dump-sequence", t.project, key)["sequence"]


def initial():
    t.setup("versions")
    assert t.commit(0, t.clip("take", 0, 50))["ok"]
    orig = read("seq-1")
    a = seq("copy", 1, name="预告")
    assert a["ok"], a
    b = seq("copy", 2, name="竖版", width=1080, height=1920, fpsNum=50, fpsDen=1)
    assert b["ok"], b
    x, y = a["sequenceId"], b["sequenceId"]
    video = lambda s: s["videoTracks"][0]["clips"][0]
    assert read("seq-1") == dict(orig, revision=3)
    assert len({video(read(k))["clipId"] for k in ["seq-1", x, y]}) == 3
    v = read(y)
    assert (v["width"], v["height"], video(v)["timeline"]["end"]) == (1080, 1920, 100)
    assert video(v)["linkGroupId"] == v["audioTracks"][0]["clips"][0]["linkGroupId"]
    assert len(seq("list")["sequences"]) == 3
    assert not t.invoke("dump-sequence", t.project).get("ok")
    assert not seq("rename", 3, "unknown", name="错误").get("ok")
    rename = seq("rename", 3, x, name="预告修订")
    assert rename["ok"]
    assert read(x)["name"] == "预告修订"
    assert t.invoke("undo", t.project, rename["undoToken"], "undo-name")["ok"]
    assert read(x)["name"] == "预告"
    assert t.invoke("undo", t.project, b["undoToken"], "undo-copy")["ok"]
    assert len(seq("list")["sequences"]) == 2
    assert t.invoke("redo", t.project, b["undoToken"], "redo-copy")["ok"]
    assert read(y) == dict(v, revision=7)
    print(
        "PASS copy, unique links, frame grid, invalid and ambiguous IDs, undo and redo"
    )

    batch = dict(
        projectId="demo",
        sequenceId=y,
        expectedRevision=7,
        requestId="portrait-transform",
        operations=[
            dict(
                op="setTransform",
                clipId=video(v)["clipId"],
                transform=dict(scale=1.5, rotationDeg=0, x=50, y=0),
            )
        ],
    )
    assert t.invoke("commit", t.project, "-", data=batch)["ok"]
    assert video(read(y))["transform"]["scale"] == 1.5
    assert (
        video(read("seq-1"))["transform"]["scale"]
        == video(read(x))["transform"]["scale"]
        == 1
    )
    assert t.invoke(
        "import-asset",
        t.project,
        "extra",
        "extra",
        t.paths["new"],
        '{"sequenceId":"' + y + '"}',
    )["ok"]
    assert seq("new", 8, name="空白版")["ok"]
    assert not seq("rename", 8, y, name="过期")["ok"]
    assert len(seq("list")["sequences"]) == 4
    for key, label, frames in [
        ("seq-1", "main", 50),
        (x, "trailer", 50),
        (y, "portrait", 100),
    ]:
        out = render(label, key)
        samples = t.run_ffmpeg(
            "-i",
            out,
            "-an",
            "-vf",
            "scale=2:2",
            "-pix_fmt",
            "gray",
            "-f",
            "rawvideo",
            "-",
        )
        assert len(samples) == frames * 4, (out, len(samples))
    print("PASS portrait reframing, explicit media import and three rendered sequences")


def render(label, root="seq-1"):
    out = t.root / (label + ".mp4")
    done = t.invoke(
        "export-job", t.project, "-", data=dict(sequenceId=root, outputPath=str(out))
    )
    assert done["ok"], done
    return out


def nested():
    t.setup("nested")
    assert t.commit(0, t.clip("take", 0, 50))["ok"]
    r = seq("compound", 1, clipIds=["take"], name="子序列")
    assert r["ok"], r
    child = r["sequenceId"]
    assert not read("seq-1")["videoTracks"][0]["clips"]
    assert not seq("delete", 2, childId=child).get("ok")
    assert not seq("insert", 2, child, childId="seq-1", begin=50).get("ok")
    assert not seq("insert", 2, child, childId=child, begin=50).get("ok")
    assert not seq("insert", 2, childId="missing", begin=50).get("ok")
    assert seq("insert", 2, childId=child, begin=50)["ok"]
    old = render("first")
    assert t.decode_frame_ids(old) == list(range(50)) * 2
    t.tone(old, 0.4, 440)
    t.tone(old, 2.4, 440)
    assert seq("configure", 3, child, fpsNum=50, fpsDen=1)["ok"]
    batch = dict(
        projectId="demo",
        sequenceId=child,
        expectedRevision=4,
        requestId="child-change",
        operations=[dict(op="setMasterGain", gainDb=-6)],
    )
    assert t.invoke("commit", t.project, "-", data=batch)["ok"]
    after = render("edited")

    def levels(out):
        import array, math

        pcm = array.array(
            "f",
            t.run_ffmpeg(
                "-i", out, "-vn", "-ac", "1", "-ar", "48000", "-f", "f32le", "-"
            ),
        )
        return [
            10 * math.log10(sum(x * x for x in pcm[i : i + 24000]) / 24000)
            for i in [24000, 120000]
        ]

    print("levels", levels(old), levels(after))
    assert all(abs(x - y - 6) < 0.5 for x, y in zip(levels(old), levels(after)))
    assert t.decode_frame_ids(after) == list(range(50)) * 2
    a, b = read("seq-1")["nested"]
    d = seq("dissolve", 5, refId=a["id"])
    assert d["ok"] and read("seq-1")["nested"] == [b]
    dissolved = render("dissolved")
    assert t.decode_frame_ids(dissolved) == list(range(50)) * 2
    assert all(abs(x - y) < 0.1 for x, y in zip(levels(after), levels(dissolved)))
    assert t.invoke("undo", t.project, d["undoToken"], "undo-dissolve")["ok"]
    assert read("seq-1")["nested"] == [a, b]
    assert t.invoke("redo", t.project, d["undoToken"], "redo-dissolve")["ok"]
    assert seq("remove", 8, refId=b["id"])["ok"]
    deletion = seq("delete", 9, childId=child)
    assert deletion["ok"]
    assert len(seq("list")["sequences"]) == 1
    assert t.invoke("undo", t.project, deletion["undoToken"], "undo-delete")["ok"]
    assert read(child)["name"] == "子序列"
    print(
        "PASS nested, dual reference and mix, cycles, dissolve, remove, delete and undo"
    )

    childseq = read(child)
    new = t.clip("append", 100, 150, track=childseq["videoTracks"][0]["trackId"])
    new["sourceEnd"] = t.src(25)
    batch = dict(
        projectId="demo",
        sequenceId=child,
        expectedRevision=11,
        requestId="extend",
        operations=[new],
    )
    assert t.invoke("commit", t.project, "-", data=batch)["ok"]
    more = seq("insert", 12, childId=child, begin=50)
    assert more["ok"] and read("seq-1")["nested"][0]["end"] == 125
    linked = read(child)
    last = linked["videoTracks"][0]["clips"][-1]
    shift = dict(
        op="moveClip", clipId=last["clipId"], toTrackId=last["trackId"], toBegin=150
    )
    batch.update(expectedRevision=13, requestId="shift", operations=[shift])
    assert t.invoke("commit", t.project, "-", data=batch)["ok"]
    assert read("seq-1")["nested"][0]["end"] == 150
    print("PASS nested duration updates after child edit")


def compare_captions():
    import hashlib

    def inspect(name):
        movie = t.root / (name + ".mp4")
        frame_size = 160 * 90 * 3
        rgb = t.run_ffmpeg(
            "-i",
            movie,
            "-an",
            "-vf",
            "scale=160:90",
            "-pix_fmt",
            "rgb24",
            "-f",
            "rawvideo",
            "-",
        )
        assert len(rgb) == 192 * frame_size, len(rgb)
        red = [
            sum(
                rgb[i] > 110 and rgb[i] - rgb[i + 1] > 55 and rgb[i] - rgb[i + 2] > 55
                for i in range(frame, frame + frame_size, 3)
            )
            for frame in range(0, len(rgb), frame_size)
        ]
        pcm = t.run_ffmpeg(
            "-i", movie, "-vn", "-ac", "1", "-ar", "48000", "-f", "s16le", "-"
        )
        return red, hashlib.sha256(pcm).hexdigest()

    frozen, first = inspect("frozen")
    live, last = inspect("live")
    print(
        "red counts",
        max(frozen),
        min(live[:48]),
        max(live[48:96]),
        min(live[96:144]),
        max(live[144:]),
        first,
        last,
    )
    assert first == last and max(frozen) == 0
    assert all((n > 0) == (i % 96 < 48) for i, n in enumerate(live))
    print(
        "PASS both 192-frame queued versions, two nested subtitle ranges, PCM identical"
    )


if __name__ == "__main__":
    for mode in sys.argv[3:] or ["initial", "nested"]:
        {
            "compare": compare_captions,
            "freeze": lambda: t.desktop("--self-test-cut4-freeze"),
            "initial": initial,
            "nested": nested,
            "desktop": lambda: t.desktop("--self-test-cut4-sequences"),
        }[mode]()
