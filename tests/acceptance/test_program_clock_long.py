"""Two-minute mixed-rate program, independent source timing/color and audio-pulse checks."""
from bisect import bisect_right
from fractions import Fraction
from pathlib import Path
import array
import json
import subprocess
import sys

from test_reference_breakdown import McpClient


def probe(media, *what):
    return json.loads(subprocess.check_output(["ffprobe", "-v", "error", *what, "-of", "json", str(media)]))


def ffmpeg(*args):
    return subprocess.check_output(["ffmpeg", "-v", "error", "-nostdin", "-n", "-threads", "1", *map(str, args)])


def fixture(path, rate):
    # Every frame is distinguishable from its neighbors. Independent pulses are
    # spaced ten seconds apart, with a known phase on both sides of the join.
    filters = [f"drawbox=c={c}:t=fill:enable='eq(mod(n,4),{n})'"
               for n, c in enumerate(["lime", "blue", "white"], 1)]
    ffmpeg("-f", "lavfi", "-i", f"color=c=red:s=160x90:r={rate}:d=62",
           "-f", "lavfi", "-i", "aevalsrc=0.5*sin(2*PI*1000*t)*between(mod(t\\,10)\\,2\\,2.08):s=48000:d=62",
           "-vf", ",".join(filters), "-c:v", "libx264", "-threads", "1", "-g", "48",
           "-pix_fmt", "yuv420p", "-c:a", "aac", "-b:a", "96k", path)


def color(pixel):
    return {(1, 0, 0): "R", (0, 1, 0): "G", (0, 0, 1): "B", (1, 1, 1): "W"}.get(
        tuple(int(v > 148) for v in pixel), "?")


def colors(media):
    data = ffmpeg("-xerror", "-i", media, "-an", "-vf", "crop=4:4:(iw-4)/2:(ih-4)/2",
                  "-fps_mode", "passthrough", "-pix_fmt", "rgb24", "-f", "rawvideo", "-")
    return "".join(color(data[i:i+3]) for i in range(0, len(data), 48))


def ref(media, start):
    source = probe(media, "-select_streams", "v:0", "-show_entries", "frame=pts:stream=time_base")
    tick = Fraction(source["streams"][0]["time_base"])
    pts = [f["pts"] * tick for f in source["frames"]]
    decoded = colors(media)
    assert len(pts) == len(decoded) and decoded == ("RGBW" * len(pts))[:len(pts)]
    return "".join(decoded[bisect_right(pts, start + Fraction(i, 25)) - 1] for i in range(1500))


def run(exe, folder):
    root = Path(folder).resolve()
    root.mkdir(parents=True, exist_ok=False)
    client = McpClient(str(exe))
    record = {}

    def call(tool, **args):
        response = client.operation("manduo_" + tool, args)
        assert response.get("ok"), response
        return response

    def point(n):
        return {"pts": n, "timeBase": {"num": 1, "den": 1000}}

    try:
        call("create_project", path=str(root / "project"), projectId="mixed-long",
             frameRate={"num": 25, "den": 1}, width=160, height=90)
        ops = []
        expected = ""
        pulses = []
        for index, (fps, ms) in enumerate([("24", 1000), ("30000/1001", 40)]):
            key = f"source-{index}"
            media = root / f"{key}.mp4"
            fixture(media, fps)
            expected += ref(media, Fraction(ms, 1000))
            pulses.extend([index * 60 + 2 + t - ms / 1000 for t in range(0, 60, 10)])
            call("import_asset", assetVersionId=key, mediaPath=str(media), alias=key)
            ops.append(dict(op="insertClip", trackId="V1", clipId=f"clip-{index}", assetVersionId=key,
                            timeline=dict(begin=1500*index, end=1500*(index+1)),
                            sourceStart=point(ms), sourceEnd=point(ms+60000)))
        call("commit_edit", batch=dict(projectId="mixed-long", sequenceId="seq-1", requestId="mix",
                                       expectedRevision=0, operations=ops))
        checks = [0, 1, 2, 23, 24, 25, 199, 777, 1080, 1498, 1499, 1500, 1501, 1502,
                  1503, 1575, 2010, 2499, 2852, 2997, 2998, 2999]
        frames = call("review_program_frames", sequenceId="seq-1", frames=checks, maxDimension=160)
        preview = {}
        for a in frames["artifacts"]:
            w, h = a["width"], a["height"]
            k = 3*((h//2)*w + w//2)
            data = Path(a["path"]).read_bytes()[-3*w*h:]
            preview[a["frame"]] = color(data[k:k+3])
        record["preview"] = preview
        record["wanted"] = {k: expected[k] for k in checks}
        final = root / "mixed-long.mp4"
        call("export_job", sequenceId="seq-1", outputPath=str(final), requestId="long-export")
        observed = colors(final)
        streams = probe(final, "-show_entries", "stream=codec_type,duration,start_time,avg_frame_rate")["streams"]
        record.update(streams=streams, expected=expected, observed=observed,
                      wrongFrames=[i for i, (x, y) in enumerate(zip(expected, observed)) if x != y])
        raw = ffmpeg("-i", final, "-vn", "-ar", 48000, "-ac", 1, "-f", "s16le", "-")
        pcm = array.array("h", raw)
        onsets = []
        for n, value in enumerate(pcm):
            if abs(value) > 4000 and (not onsets or n - onsets[-1] > 4800):
                onsets.append(n)
        errors = [round(n/48000 - p, 6) for n, p in zip(onsets, pulses)]
        record.update(pulses=pulses, pulseSamples=onsets, errorsSec=errors)
        assert preview == record["wanted"], preview
        assert len(observed) == len(expected) == 3000 and observed == expected, record["wrongFrames"][:20]
        assert len(streams) == 2 and all(abs(float(s["duration"]) - 120) <= 1024 / 48000 for s in streams)
        assert len(onsets) == len(pulses) == 12
        assert max(abs(e) for e in errors) < 1024/48000 and max(errors) - min(errors) < 1024/48000, errors
        record["passed"] = True
    finally:
        (root/"evidence.json").write_text(json.dumps(record, indent=2), encoding="utf-8")
        client.close()
        print({k: v for k, v in record.items() if k not in ("expected", "observed", "wrongFrames")})
        print("wrong frames", len(record.get("wrongFrames", [])))


if __name__ == "__main__":
    run(*sys.argv[1:3])
