"""C01–06 review. Pass staged manduo-cli.exe and an unused Windows scratch path."""
import json
from pathlib import Path
from PIL import Image
import test_cut4_reliability as t


def open_client():
    client = t.McpClient(t.cli.with_name("manduo-mcp.exe"))
    assert client.operation("manduo_open_project", dict(path=str(t.project)))["ok"]
    return client


def prepare():
    # Stream 0 is always audible. Stream 1 R has a silent first second.
    video = t.root / "video.mov"
    sound = t.root / "only-audio.mka"
    t.run_ffmpeg("-i", t.paths["old"], "-f", "lavfi", "-i",
                 r"aevalsrc=0.13*sin(2*PI*440*t)*lt(t\,2)|0.13*sin(2*PI*880*t)*gt(t\,1):s=48000:d=4",
                 "-map", "0:v", "-map", "0:a", "-map", "1:a", "-c:v", "copy", "-c:a", "pcm_s16le", video)
    t.run_ffmpeg("-i", video, "-vn", "-map", "0:a", "-c:a", "copy", sound)
    t.paths.update(two=str(sound), video=str(video))
    t.setup("sound-review")
    voice = t.clip("speech", 0, 125, "A1", "old", speed=dict(durationMode="ripple", keys=[
        dict(source=0, speed=1), dict(source=50, speed=0, holdFrames=25), dict(source=100, speed=1)]))
    voice["sourceEnd"] = t.src(100)
    cues = [dict(id="en", text="alpha\nbeta", language="en", begin=25, end=50),
            dict(id="name", text="人名", role="name", layer=2, align="left", x=8, y=76, begin=30, end=70)]
    assert t.commit(0, voice, t.clip("music", 0, 100, "A2", "new"), dict(op="setCaptions", cues=cues))["ok"]
    client = open_client()
    try:
        result = client.operation("manduo_sequence", dict(sequenceId="seq-1", action="copy", name="50fps",
                                                   expectedRevision=1, requestId="duplicate", fpsNum=50))
        assert result["ok"] and result["sequenceId"] == "seq-3", result
        for sequence, scale in [("seq-1", 1), ("seq-3", 2)]:
            args = dict(sequenceId=sequence, previewOnly=True, expectedRevision=2, fadeFrames=3*scale)
            preview = client.operation("manduo_duck_audio", args)
            print("hold", sequence, preview, flush=True)
            assert preview["ok"] and preview["activeRanges"] == [
                dict(begin=0, end=50*scale), dict(begin=75*scale, end=125*scale)]
            assert not client.operation("manduo_duck_audio", {**args, "dialogueTrackId":"missing"})["ok"]
            (t.root / (sequence + ".json")).write_text(json.dumps(preview))
    finally:
        client.close()


def verify():
    client = open_client()
    try:
        def read(key):
            return client.operation("manduo_dump_sequence", dict(sequenceId=key))["sequence"]
        old, new = read("seq-1"), read("seq-3")
        assert old["revision"] == new["revision"] == 4
        assert old.get("masterGainDb", 0) == 0 and abs(new["masterGainDb"]+6) < .5
        assert "duck" not in old["audioTracks"][1]["clips"][0]["audio"]
        music = new["audioTracks"][1]["clips"][0]
        preview = json.loads((t.root / "seq-3.json").read_text())
        assert music["audio"]["duck"] == preview["envelopes"][music["clipId"]]
        for a,b in zip(old["captions"], new["captions"]):
            assert a["id"] != b["id"] and a["text"] == b["text"]
            assert 2*a["begin"] == b["begin"] and 2*a["end"] == b["end"]
    finally:
        client.close()
    for fmt,sep in (("srt", ","), ("vtt", ".")):
        body = (t.root / ("rate50." + fmt)).read_text(encoding="utf8")
        assert f"00:00:01{sep}000 --> 00:00:02{sep}000\nalpha\nbeta" in body and "人名" not in body
    proxies = [json.loads(p.read_text()) for p in (t.project / "cache/proxy").glob("*.mdp.json")]
    assert {item["route"] for item in proxies} == {"|audio-1-left", "|audio-1-right"}
    first = Image.open(t.root/"wave.png")
    later = Image.open(t.root/"wave-again.png")
    assert first.tobytes() == later.tobytes()
    print("PASS 50fps active sequence, silent hold, protected drafts, sidecars, mixer, two proxy routes, audio-only waveform after restart")


def verify_wave():
    # Keep the selected stream in the source monitor, then simulate a replacement with only one stream.
    video = t.root / "video.mov"
    backup = video.read_bytes()
    try:
        video.write_bytes((t.root / "old.mov").read_bytes())
        t.desktop("--self-test-cut4-sound-wave")
    finally:
        video.write_bytes(backup)
    with Image.open(t.root / "hold-wave.png") as wave:
        rgba = wave.convert("RGBA")
        assert all((rgba.getpixel((x,32))[3] > 0) == (x < 100 or x >= 150) for x in range(250))
    print("PASS 50fps timeline waveform and tile match, hold silent, unavailable stream reported")


if __name__ == "__main__":
    prepare()
    t.desktop("--self-test-cut4-sound-review")
    t.desktop("--self-test-cut4-sound-reopen")
    verify()
    verify_wave()
