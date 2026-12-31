"""CUT4 C02 C03 C06. Pass manduo-cli.exe, a new scratch directory and optional speech/captions/desktop cases."""
import array
import cmath
import json
import math
import os
from pathlib import Path
import sys
import wave


def serve(case):
    """Only a deterministic Any2Text test double. Inspect actual selected PCM before responding."""
    wav = Path(os.environ["ANY2TEXT_INPUT_ROOT"]) / "clip.wav"
    with wave.open(str(wav)) as data:
        assert data.getframerate() == 16000 and data.getnchannels() == 1
        length = data.getnframes()
        samples = array.array("h", data.readframes(4000))

    def level(hz):
        return abs(sum(s * cmath.exp(-2j * math.pi * hz * i / 16000)
                       for i, s in enumerate(samples))) / len(samples)

    target = 660 if case == "left" else 880
    assert level(target) > 1000
    assert max(level(x) for x in (440, 660, 880) if x != target) < 0.01 * level(target)
    dst = Path(os.environ["ANY2TEXT_OUTPUT_ROOT"]) / "clip.wav.srt"
    for line in sys.stdin.buffer:
        req = json.loads(line)
        if "id" not in req:
            continue
        if req["method"] == "initialize":
            reply = dict(capabilities={"tools": {}})
        else:
            assert req["params"]["name"] == "any2text_start"
            receipt = dict(batchId="fixture", total=1, running=False, modelId="test",
                           modelName="Test", modelSelection="default", timing="segmentTimed")
            if case == "empty":
                receipt["files"] = [dict(status="failed", error="未识别到语音")]
            elif case == "partial" and length == 32000:
                receipt["files"] = [dict(status="failed", error="offline")]
            else:
                if length == 160000:
                    stamp = "00:00:08,000 --> 00:00:09,000"
                elif length == 32000:
                    stamp = "00:00:00,400 --> 00:00:01,200"
                else:
                    raise AssertionError(length)
                dst.write_text("1\n" + stamp + "\n尾词\n\n", encoding="utf8")
                receipt["files"] = [dict(status="saved", output=str(dst))]
            reply = dict(isError=False, content=[dict(type="text", text=json.dumps(receipt))])
        print(json.dumps(dict(jsonrpc="2.0", id=req["id"], result=reply)), flush=True)


def mcp(project):
    client = t.McpClient(t.cli.with_name("manduo-mcp.exe"))
    assert client.operation("manduo_open_project", dict(path=str(project)))["ok"]
    return client


def speech():
    path = t.root / "double.mov"
    t.run_ffmpeg("-f", "lavfi", "-i", "color=c=black:s=320x180:d=10:r=25", "-f", "lavfi",
                 "-i", "sine=frequency=440:duration=10:sample_rate=48000", "-f", "lavfi",
                 "-i", "aevalsrc=0.25*sin(2*PI*660*t)|0.25*sin(2*PI*880*t):d=10:s=48000",
                 "-map", "0:v", "-map", "1:a", "-map", "2:a", "-c:v", "mpeg4", "-c:a", "pcm_s16le", path)
    t.paths["dual"] = str(path)
    t.setup("speech")
    curve = dict(durationMode="ripple", preservePitch=False, keys=[
        dict(source=0, speed=2), dict(source=250, speed=2)])
    a = t.clip("a", 0, 125, asset="dual", speed=curve)
    b = t.clip("b", 150, 275, "A1", "dual", speed=curve)
    a["sourceEnd"] = b["sourceEnd"] = t.src(250)
    hold = t.clip("hold", 360, 635, "A1", "dual", speed=dict(durationMode="ripple", keys=[
        dict(source=0, speed=1), dict(source=100, speed=0, holdFrames=25), dict(source=250, speed=1)]))
    hold["sourceEnd"] = t.src(250)
    params = dict(gainDb=0, fadeInFrames=0, fadeOutFrames=0, muted=False, audioStreamIndex=1, channel="right")
    ops = [a, b, t.clip("short", 300, 350, "A1", "dual"), hold, t.clip("bed", 0, 100, "A2"),
           dict(op="setCaptions", cues=[dict(text="保留原稿", begin=0, end=8)])]
    for clip_id in ("a-source-audio", "b", "short", "hold"):
        ops.append(dict(op="setAudioParams", clipId=clip_id, audio=params))
    assert t.commit(0, *ops)["ok"]
    original = t.read()
    client = mcp(t.project)

    def call(case, **kwargs):
        args = dict(asrCommand=sys.executable, asrArgs=["-B", str(Path(__file__).resolve()), "--serve", case])
        args.update(kwargs)
        response = client.operation("manduo_transcribe_source", args)
        print(case, response, flush=True)
        return response

    try:
        args = dict(scope="clip", clipId="a", expectedRevision=1)
        draft = call("full", **args)
        assert draft["ok"] and [(s["begin"], s["end"]) for s in draft["cues"]] == [(100, 113)]
        args["scope"] = "range"
        cut = call("range", **args, beginFrame=100, endFrame=125)
        assert cut["ok"] and [(s["begin"], s["end"]) for s in cut["cues"]] == [(105, 115)]
        freeze = call("freeze", **args, beginFrame=460, endFrame=485)
        assert not freeze["ok"] and freeze["code"] == "empty_transcript"
        args["scope"] = "track"
        part = call("partial", **args)
        assert part["ok"] and [s["begin"] for s in part["cues"]] == [100, 250, 585]
        ids = [s["clipId"] for s in part["failures"]]
        assert ids == ["short"]
        retry = call("retry", **args, retryClipIds=ids)
        assert retry["ok"] and [s["begin"] for s in retry["cues"]] == [310]
        silent = call("empty", **args, retryClipIds=ids)
        assert not silent["ok"] and silent["code"] == "empty_transcript"
        stale = call("stale", **dict(args, expectedRevision=0))
        assert not stale["ok"] and stale["code"] == "revision_conflict"
        source = dict(assetVersionId="dual", audioStreamIndex=1, durationSec=2)
        right = call("right", **source, channel="right")
        left = call("left", **source, channel="left")
        assert right["ok"] and left["ok"] and right["analysisId"] != left["analysisId"]
        bad = call("invalid", **dict(source, audioStreamIndex=2))
        assert not bad["ok"] and bad["code"] == "audio_extract_failed"
    finally:
        client.close()
    assert t.read() == original
    receipt = t.commit(1, dict(op="setCaptions", cues=original["captions"] + part["cues"] + retry["cues"]))
    assert receipt["ok"] and len(t.read()["captions"]) == 5
    assert t.invoke("undo", t.project, receipt["undoToken"], "restore")["ok"]
    assert t.read()["captions"] == original["captions"]
    print("PASS scoped ASR fixture, channel PCM, retime, reuse, hold, retry and undo", flush=True)


def captions():
    t.setup("captions")
    cues = [
        dict(id="a", text="同文", begin=0, end=25, binding="fixed", language="zh"),
        dict(id="b", text="同文", begin=10, end=30, language="zh", visible=False),
        dict(id="en", text="Second\nline", begin=5, end=30, language="en", y=45, layer=3),
        dict(id="name", text="姓名", begin=2, end=35, role="name", layer=2, align="left", x=8,
             y=76, color="#FF0000", backgroundColor="#FF004488", outlineColor="#0000FF", size=110),
        dict(id="text", text="包装", begin=5, end=30, role="text", x=95, align="right", y=12),
        dict(id="title", text="片头", begin=2, end=35, title=True, y=30),
    ]
    assert t.commit(0, t.clip("v", 0, 60), dict(op="setCaptions", cues=cues))["ok"]
    before = t.read()
    client = mcp(t.project)
    try:
        def patch(req, patches):
            return client.operation("manduo_patch_captions", dict(expectedRevision=1, requestId=req, patches=patches))

        for key, invalid in [("negative", dict(begin=-1)), ("flat", dict(begin=30)),
                             ("style", dict(color="red")), ("missing", dict(id="unknown"))]:
            result = patch(key, [dict(id="a", text="rollback"), dict({"id":"b"}, **invalid)])
            assert not result["ok"] and t.read() == before, result
        result = patch("edit", [dict(id="b", begin=29, end=30, text="改后\n两行")])
        assert result["ok"], result
        seq = t.read()
        expected = before["captions"]
        expected[1].update(begin=29, end=30, text="改后\n两行")
        assert seq["captions"] == expected
        for fmt, separator in [("srt", ","), ("vtt", ".")]:
            output = t.root / ("captions." + fmt)
            result = client.operation("manduo_export_captions", dict(format=fmt, outputPath=str(output)))
            assert result["ok"], result
            text = output.read_text(encoding="utf8")
            assert "改后\n两行" in text and "Second\nline" in text and "同文" in text, text
            assert not any(item in text for item in ("片头", "姓名", "包装"))
            assert "00:00:01" + separator + "160 --> 00:00:01" + separator + "200" in text
    finally:
        client.close()

    for width, height in [(320, 180), (180, 320)]:
        name = f"layers-{width}"
        data = dict(sequence=dict(seq, width=width, height=height), beginFrame=15, endFrame=16,
                    media={"old":dict(path=t.paths["old"],kind="video",hasAudio=True)})
        rgb = []
        for fmt in ("png", "mp4"):
            out = t.root / (name+"."+fmt)
            assert t.invoke("export-snapshot", "-", out, data=data)["ok"]
            rgb.append(t.run_ffmpeg("-i",out,"-frames:v","1","-pix_fmt","rgb24","-f","rawvideo","-"))
        def anchor(buf):
            assert len(buf) == width * height * 3
            pts = [(i%width, i//width) for i in range(width*height)
                   if buf[3*i] > 140 and buf[3*i] - max(buf[3*i+1:3*i+3]) > 80]
            assert pts, name
            return min(x for x,y in pts), min(y for x,y in pts)
        x,y = anchor(rgb[0])
        xx,yy = anchor(rgb[1])
        assert x < .22*width and .5*height < y < .85*height, (x,y)
        assert abs(x-xx) <= 1 and abs(y-yy) <= 1, ((x,y),(xx,yy))
        print("PASS", name, (x,y), (xx,yy))
    print("PASS stable cue edits, rollback, hidden sidecars, layered titles")


def desktop():
    t.desktop("--self-test-cut4-captions")
    t.desktop("--self-test-cut4-caption-presets")


if __name__ == "__main__":
    if sys.argv[1] == "--serve":
        serve(sys.argv[2])
    else:
        import test_cut4_reliability as t
        for name in sys.argv[3:] or ["speech", "captions"]:
            {"speech":speech, "captions":captions, "desktop":desktop}[name]()
