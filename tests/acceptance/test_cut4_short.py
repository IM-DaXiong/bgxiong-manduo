"""Compose a routed 2x shot with the actual host transcript and export from a reopened store."""

from pathlib import Path
import json, sys
import test_cut4_reliability as t

source = Path(sys.argv[3])
t.paths["dialogue"] = str(source / "dialogue.mov")
cues = json.loads((source / "real/draft.json").read_text(encoding="utf-8"))["cues"]
operations = json.loads((source / "real/spoken/commit0.json").read_text())["operations"]
bed = t.root / "bed.mov"
t.run_ffmpeg(
    "-f",
    "lavfi",
    "-i",
    "color=s=320x180:r=25:d=6",
    "-f",
    "lavfi",
    "-i",
    "sine=frequency=220:sample_rate=48000:duration=6",
    "-c:v",
    "mpeg4",
    "-ac",
    "2",
    "-c:a",
    "pcm_s16le",
    bed,
)
t.paths["bed"] = str(bed)
t.setup("cut")
assert t.commit(0, *operations, t.clip("bed", 0, 150, "A2", "bed"))["ok"]
effects = dict(
    shape="rect", local="mosaic", points=[[0.12, 0.1], [0.34, 0.4]], radius=6
)
tx = dict(scale=1, x=0, y=0, rotationDeg=0, effects=effects)
cues.append(
    dict(
        role="name",
        title=True,
        x=7,
        align="left",
        begin=1,
        end=146,
        text="漫朵",
        layer=1,
        y=68,
    )
)
assert t.commit(
    1,
    dict(op="setCaptions", cues=cues),
    dict(op="setTransform", clipId="shot", transform=tx),
    dict(op="setMasterGain", gainDb=-3),
)["ok"]
client = t.McpClient(t.cli.with_name("manduo-mcp.exe"))
try:
    assert client.operation("manduo_open_project", dict(path=str(t.project)))["ok"]
    args = dict(
        dialogueTrackId="A1",
        musicTrackId="A2",
        duckGainDb=-9,
        fadeFrames=5,
        expectedRevision=2,
        requestId="duck",
    )
    pre = client.operation("manduo_duck_audio", dict(**args, previewOnly=True))
    print(pre.get("activeRanges"), pre.get("message"))
    assert pre["ok"] and pre["activeRanges"]
    result = client.operation("manduo_duck_audio", args)
    assert result["ok"] and result["revision"] == 3
finally:
    client.close()
seq = t.read()
assert len(seq["captions"]) == 3 and seq["masterGainDb"] == -3
assert seq["audioTracks"][1]["clips"][0]["audio"]["duck"]
assert seq["videoTracks"][0]["clips"][0]["transform"]["effects"]["shape"] == "rect"
out = t.export(seq, "short")
rgb = t.run_ffmpeg("-i", out, "-an", "-pix_fmt", "rgb24", "-f", "rawvideo", "-")
assert len(rgb) == 150 * 320 * 180 * 3
pcm = t.run_ffmpeg("-i", out, "-vn", "-ac", "2", "-ar", "48000", "-f", "f32le", "-")
assert len(pcm) >= 6 * 48000 * 8 and any(pcm)
t.run_ffmpeg("-ss", "4.2", "-i", out, "-frames:v", "1", t.root / "tail.png")
print(
    "PASS 150 frames, Chinese host draft, name, original video plus mosaic, routed speech and ducked bed"
)
