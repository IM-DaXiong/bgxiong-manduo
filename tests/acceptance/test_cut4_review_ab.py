"""Recheck CUT4 A01–04 and B01–06 in combination. <runtime/manduo-cli.exe> <fresh dir> cli|render|desktop."""
import sys
import test_cut4_reliability as t


def cue(end):
    return dict(op="setCaptions", cues=[dict(id="caption", text="跨切点", begin=10, end=end,
                binding="clip", clipId="a")])


def mark(frame):
    return dict(op="setMarker", id="point", frame=frame, name="M", binding="clip", clipId="a")


def cuts():
    t.setup("speed")
    curve = dict(durationMode="ripple", keys=[dict(source=n, speed=2) for n in [0, 100]])
    clip = t.clip("a", 0, 50, speed=curve)
    clip["sourceEnd"] = t.src(100)
    audio = dict(gainDb=0, muted=False, fadeInFrames=3, fadeOutFrames=4,
                 duck=[dict(frame=f, db=d) for f, d in [(0, 0), (25, -10), (50, 0)]])
    assert t.commit(0, clip, cue(45), mark(33),
                    dict(op="setAudioParams", clipId="a-source-audio", audio=audio))["ok"]
    period = dict(begin=20, end=30)

    def splice(op, tracks=("V1", "A1")):
        return dict(op=op, timeline=period, tracks=tracks, splitPrefix="ext")

    def split(frame):
        return [dict(op="splitClip", clipId=k, atTimelineFrame=frame, rightClipId="s"+k)
                for k in ["a", "a-source-audio"]]

    def undo(name, before, applied):
        assert t.invoke("undo", t.project, applied["undoToken"], "undo"+name)["ok"]
        after = t.read()
        for k in ("videoTracks", "audioTracks", "captions", "markers"):
            assert before[k] == after[k], k
        print(name, "reopened + undo OK", flush=True)

    before = t.read()
    rejected = t.commit(1, splice("extractRange", ["V1"]), mode="preview")
    assert not rejected["ok"] and rejected["error"]["code"] == "linked_scope" and before == t.read()
    for name, ops, source, edge, finish, point in [
        ("extract", [splice("extractRange")], 60, 20, 35, 23),
        ("push", [splice("openSpace")], 40, 30, 55, 43),
        ("split", split(20), 40, 20, 45, 33),
        ("overwrite", [dict(op="overwriteClip", trackId="V1", assetVersionId="new", clipId="x",
                       timeline=period, sourceStart=t.src(0), sourceEnd=t.src(10))], 60, 30, 45, 33),
    ]:
        before = t.read()
        revision = before["revision"]
        assert t.commit(revision, *ops, mode="preview")["ok"] and before == t.read()
        applied = t.commit(revision, *ops)
        assert applied["ok"], applied
        seq = t.read()
        video, audio = [seq[lane][0]["clips"] for lane in ("videoTracks", "audioTracks")]
        for pieces in [video, audio]:
            assert pieces[0]["sourceEnd"]["pts"] == 40 and pieces[-1]["sourceStart"]["pts"] == source
            assert pieces[-1]["timeline"]["begin"] == edge
        assert video[-1]["linkGroupId"] == audio[-1]["linkGroupId"] != video[0]["linkGroupId"]
        assert audio[0]["audio"]["fadeOutFrames"] == 0 and audio[-1]["audio"]["fadeInFrames"] == 0
        assert audio[0]["audio"]["duck"][-1]["frame"] == 20
        assert audio[-1]["audio"]["duck"][0] == dict(frame=0, db=-8)
        captions = sorted(seq["captions"], key=lambda c: c["begin"])
        right = video[-1]["clipId"]
        assert [(c["begin"], c["end"], c["clipId"]) for c in captions] == [
            (10, 20, "a"), (edge, finish, right)], captions
        assert len(set(c["id"] for c in captions)) == 2
        assert [(m["clipId"], m["frame"]) for m in seq["markers"]] == [(right, point)]
        undo(name, before, applied)

    for edge, delta, points in [("start", 10, (20, 100)), ("end", -10, (0, 80))]:
        before = t.read()
        req = dict(clipId="a", mode="ripple", edge=edge, deltaFrames=delta,
                   expectedRevision=before["revision"], requestId="trim-"+edge)
        for preview in [True, False]:
            result = t.invoke("call", "manduo_precision_edit", t.project, "-",
                              data=dict(req, previewOnly=preview))
            assert result["ok"], result
            if preview:
                assert t.read() == before
        seq = t.read()
        for lane in ("videoTracks", "audioTracks"):
            c = seq[lane][0]["clips"][0]
            assert (c["sourceStart"]["pts"], c["sourceEnd"]["pts"]) == points
        assert seq["markers"][0]["frame"] == (23 if edge == "start" else 33)
        assert seq["audioTracks"][0]["clips"][0]["audio"]["duck"][0]["db"] == (-4 if edge == "start" else 0)
        undo(edge, before, result)

    t.setup("hold")
    c = t.clip("a", 0, 60, speed=dict(durationMode="keep", fixedDuration=60,
               keys=[dict(source=0, speed=1), dict(source=20, speed=0, holdFrames=10),
                     dict(source=50, speed=1)]))
    c["sourceEnd"] = t.src(50)
    assert t.commit(0, c)["ok"]
    before = t.read()
    applied = t.commit(1, *split(24))
    assert applied["ok"], applied
    for lane in ("videoTracks", "audioTracks"):
        left, right = t.read()[lane][0]["clips"]
        assert left["speed"]["keys"][-1]["holdFrames"] == 4
        assert right["speed"]["keys"][0]["holdFrames"] == 6
        assert left["speed"]["fixedDuration"] == 24 and right["speed"]["fixedDuration"] == 36
    undo("hold", before, applied)


def render():
    for name, length, end, keys in [
        ("mixed", 75, 100, [dict(source=0, speed=2, preset="hold", lastPreset="hold"),
                            dict(source=50, speed=1)]),
        ("held", 60, 50, [dict(source=0, speed=1), dict(source=20, speed=0, holdFrames=10),
                          dict(source=50, speed=1)]),
    ]:
        t.setup(name)
        c = t.clip("a", 0, length, speed=dict(durationMode="ripple", preservePitch=False, keys=keys))
        c["sourceEnd"] = t.src(end)
        assert t.commit(0, c)["ok"]
        before = t.decode_frame_ids(t.export(t.read(), name + "-before"))
        if name == "mixed":
            assert before == list(range(0, 50, 2)) + list(range(50, 100))
            ops = [dict(op="extractRange", timeline=dict(begin=20, end=30),
                        tracks=["V1", "A1"], splitPrefix="extract")]
            expected = before[:20] + before[30:]
        else:
            assert before == list(range(20)) + [20] * 10 + list(range(20, 50))
            ops = [dict(op="splitClip", clipId=k, atTimelineFrame=24, rightClipId="s"+k)
                   for k in ["a", "a-source-audio"]]
            expected = before
        assert t.commit(1, *ops)["ok"]
        actual = t.decode_frame_ids(t.export(t.read(), name + "-after"))
        assert actual == expected, (name, actual, expected)
        print(name, "source frames", len(actual), actual[18:32], flush=True)


def desktop():
    for asset, color in (("red", "red"), ("blue", "blue"), ("multi", "gray")):
        path = t.root / (asset + ".mov")
        args = ["-f", "lavfi", "-i", f"color=c={color}:s=320x180:r=25:d=4",
                "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=4"]
        if asset == "multi":
            args += ["-f", "lavfi", "-i", "aevalsrc=0.12*sin(2*PI*440*t)|0.12*sin(2*PI*880*t):s=48000:d=4"]
        t.run_ffmpeg(*args, "-map", "0:v", "-map", "1:a", *(["-map", "2:a"] if asset == "multi" else []),
                     "-c:v", "mpeg4", "-ac", "2", "-c:a", "pcm_s16le", path)
        t.paths[asset] = str(path)
    t.setup("pair")
    clip = t.clip("b", 50, 100, asset="blue")
    clip.update(sourceStart=t.src(25), sourceEnd=t.src(75))
    assert t.commit(0, t.clip("a", 0, 50, asset="red"), clip, cue(30), mark(12),
                    dict(op="setAudioParams", clipId="a-source-audio",
                         audio=dict(gainDb=-2, muted=False, fadeInFrames=0, fadeOutFrames=0)))["ok"]
    assert t.invoke("call", "manduo_add_transition", t.project, "-",
                    data=dict(outgoingClipId="a", durationFrames=12, type="dissolve",
                              expectedRevision=1, requestId="fx"))["ok"]
    t.desktop("--self-test-cut4-ab-review")
    seq = t.read()
    out = t.export(seq, "route")
    t.tone(out, .5, 880)


if __name__ == "__main__":
    {"cli": cuts, "desktop": desktop, "render": render}[sys.argv[3]]()
