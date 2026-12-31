"""Native and MCP precision checks. Pass the runtime CLI and a new evidence directory."""

import os
from test_cut4_reliability import (
    paths,
    root,
    run_ffmpeg,
    setup,
    commit,
    clip,
    src,
    cli,
    McpClient,
    desktop,
    invoke,
)


def fixture(name):
    movie = root / "long.mov"
    if not movie.exists():
        run_ffmpeg("-stream_loop", "1", "-i", paths["old"], "-c", "copy", movie)
    paths["long"] = str(movie)
    setup(name)
    ops = []
    for key, start, end in [("a", 0, 125), ("b", 125, 200), ("c", 225, 300)]:
        op = clip(key, start, end, asset="long")
        if key == "b":
            op.update(sourceStart=src(25), sourceEnd=src(100))
        ops.append(op)
    ops += [
        clip("music", 100, 200, "A2", "old"),
        dict(op="setMarker", frame=135, name="stay"),
    ]
    assert commit(0, *ops)["ok"]


def mcp():
    fixture("tool")
    client = McpClient(cli.with_name("manduo-mcp.exe"))

    def call(name, **kw):
        out = client.operation("manduo_" + name, kw)
        assert out.get("ok"), out
        return out

    try:
        call("open_project", path=str(root / "tool"))
        for i, (mode, edge, delta, expected) in enumerate(
            [
                ("ripple", "end", 25, 150),
                ("ripple", "end", -25, 125),
                ("ripple", "start", 25, 100),
                ("ripple", "start", -25, 125),
                ("lj_cut", "start", -8, 117),
                ("lj_cut", "start", 20, 137),
                ("lj_cut", "start", -12, 125),
            ]
        ):
            args = dict(
                clipId="a" if mode == "ripple" else "b",
                mode=mode,
                edge=edge,
                deltaFrames=delta,
                expectedRevision=i + 1,
                requestId="edit" + str(i),
            )
            pre = call("precision_edit", previewOnly=True, **args)
            ret = call("precision_edit", **args)
            assert pre["batch"] == ret["batch"]
            seq = call("dump_sequence")["sequence"]
            assert seq["markers"][0]["frame"] == 135
            assert seq["audioTracks"][1]["clips"][0]["timeline"] == dict(
                begin=100, end=200
            )
            for lane in ["audioTracks", "videoTracks"]:
                a, b, c = seq[lane][0]["clips"]
                e = expected if mode == "ripple" or lane == "audioTracks" else 125
                assert (
                    a["timeline"] == dict(begin=0, end=e)
                    and b["timeline"]["begin"] == e
                ), (mode, edge, a, b)
                assert c["timeline"]["begin"] - b["timeline"]["end"] == 25
                assert a["linkGroupId"] and b["linkGroupId"]
            print(mode, edge, delta, expected, flush=True)
    finally:
        client.close()


def effects():
    from test_cut4_reliability import tone, export, read

    for key, color, hz in [("red", "red", 440), ("blue", "blue", 880)]:
        path = root / (key + ".mov")
        run_ffmpeg(
            "-f",
            "lavfi",
            "-i",
            f"color=c={color}:s=320x180:d=4:r=25",
            "-f",
            "lavfi",
            "-i",
            f"sine=frequency={hz}:duration=4:sample_rate=48000",
            "-ac",
            "2",
            "-c:v",
            "mpeg4",
            "-c:a",
            "pcm_s16le",
            path,
        )
        paths[key] = str(path)
    for mode in ["video", "audio", "av"]:
        setup("replace-" + mode)
        assert commit(0, clip("a", 0, 75, asset="red"))["ok"]
        assert commit(
            1,
            dict(
                op="replaceClip",
                clipId="a",
                component=mode,
                assetVersionId="blue",
                sourceStart=src(0),
                sourceEnd=src(75),
            ),
        )["ok"]
        seq = read()
        out = export(seq, "replace-" + mode)
        tone(out, 0.5, 440 if mode == "video" else 880)
        r, _, b = run_ffmpeg(
            "-i",
            out,
            "-frames:v",
            "1",
            "-vf",
            "scale=1:1",
            "-pix_fmt",
            "rgb24",
            "-f",
            "rawvideo",
            "-",
        )
        assert b > 200 if mode != "audio" else r > 200
    setup("fx")
    right = clip("b", 50, 100, asset="blue")
    right.update(sourceStart=src(25), sourceEnd=src(75))
    assert commit(0, clip("a", 0, 50, asset="red"), right)["ok"]
    client = McpClient(cli.with_name("manduo-mcp.exe"))
    try:
        assert client.operation("manduo_open_project", dict(path=str(root / "fx")))["ok"]
        original = read()
        key = None
        result = client.operation(
            "manduo_add_transition",
            dict(outgoingClipId="a", durationFrames=26, expectedRevision=1),
        )
        assert not result["ok"] and result["availableFrames"] == 25, result
        for i, (kind, n) in enumerate(
            [
                ("dissolve", 6),
                ("dissolve", 12),
                ("black", 12),
                ("white", 12),
                ("wipe", 12),
                ("audio", 12),
                ("remove", 0),
            ]
        ):
            ret = client.operation(
                "manduo_add_transition",
                dict(
                    outgoingClipId="a",
                    durationFrames=n,
                    type=kind,
                    expectedRevision=i + 1,
                    requestId="tr-" + str(i),
                ),
            )
            assert ret["ok"], ret
            seq = read()
            for lane in ["videoTracks", "audioTracks"]:
                assert len(seq[lane]) == len(original[lane])
            if kind == "remove":
                assert (
                    seq["videoTracks"] == original["videoTracks"]
                    and seq["audioTracks"] == original["audioTracks"]
                )
                continue
            if kind != "audio":
                if not key:
                    key = ret["transitionId"]
                assert key == ret["transitionId"]
            path = export(seq, kind + str(n))
            rgb = run_ffmpeg(
                "-i", path, "-an", "-pix_fmt", "rgb24", "-f", "rawvideo", "-"
            )

            def pix(frame, side=0):
                p = 3 * ((180 * frame + 90) * 320 + (240 if side else 80))
                return tuple(rgb[p : p + 3])

            assert pix(50 - n)[0] > 210 and pix(50)[2] > 210
            mid = 50 - n // 2
            r, g, b = pix(mid)
            print(kind, n, pix(mid), pix(mid, 1), pix(49), flush=True)
            if kind == "dissolve":
                assert r > 55 and b > 55 and pix(49)[2] > 210
            if kind == "white":
                assert min(r, g, b) > 170
            if kind == "black":
                assert max(r, g, b) < 90
            if kind == "wipe":
                assert b > 200 and pix(mid, 1)[0] > 150
            if kind == "audio":
                assert r > 210
    finally:
        client.close()


if __name__ == "__main__":
    mcp()
    effects()
    fixture("drag")
    desktop("--self-test-cut4-precision")
    desktop("--self-test-cut4-actions")
