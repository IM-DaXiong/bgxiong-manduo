"""CUT4 C04/C05. Usage: test_cut4_mix.py <runtime/manduo-cli.exe> <new-directory> [gui|speech]."""
import array
import json
import math
import sys
import test_cut4_reliability as t


def fixture(name):
    # The default stream and left channel never stop. Only the selected right
    # channel of stream ordinal 1 has two known speech regions.
    for asset, hz in (("dialogue", 990), ("bed", 220), ("foley", 660)):
        file = t.root / (asset + ".mov")
        a = ["-f", "lavfi", "-i", "color=c=gray:s=320x180:r=25:d=9",
             "-f", "lavfi", "-i", f"sine=frequency={hz}:sample_rate=48000:duration=9"]
        if asset == "dialogue":
            a.extend(["-f", "lavfi", "-i",
                      r"aevalsrc=0.10*sin(2*PI*880*t)|0.10*sin(2*PI*440*t)*(lt(t\,2)+gte(t\,5)*lt(t\,7)):s=48000:d=9"])
        t.run_ffmpeg(*a, "-map", "0:v", "-map", "1:a",
                     *(["-map", "2:a"] if asset == "dialogue" else []),
                     "-c:v", "mpeg4", "-ac", "2", "-c:a", "pcm_s16le", file)
        t.paths[asset] = str(file)
    t.setup(name)
    result = t.commit(
        0, t.clip("dialog", 0, 225, "A1", "dialogue"),
        t.clip("music", 0, 225, "A2", "bed"),
        t.clip("fx", 0, 225, "A3", "foley"),
        dict(op="setAudioParams", clipId="dialog",
             audio=dict(gainDb=0, fadeInFrames=0, fadeOutFrames=0, muted=False,
                        audioStreamIndex=1, channel="right")),
        dict(op="editTrack", trackId="A1", action="pan", value="-1"),
        dict(op="editTrack", trackId="A3", action="pan", value="1"),
        dict(op="setTransform", clipId="music",
             transform=dict(scale=1, rotationDeg=0, x=0, y=0, keys=[
                 dict(frame=0, gainDb=-2), dict(frame=96, gainDb=-5), dict(frame=224, gainDb=-3)])))
    assert result["ok"], result


def read_mix(sequence, name, **options):
    wav = t.root / (name + ".wav")
    snap = dict(sequence=sequence, output=options,
                media={k: dict(kind="video", hasAudio=True, path=v) for k, v in t.paths.items()})
    (t.root / (name + ".json")).write_text(json.dumps(snap))
    result = t.invoke("export-snapshot", "-", wav, data=snap)
    assert result["ok"], result
    pcm = array.array("f", t.run_ffmpeg("-i", wav, "-ac", "2", "-ar", "48000", "-f", "f32le", "-"))
    assert len(pcm) == 2*9*48000, len(pcm)
    return pcm


def tone(samples, hz, second, side):
    # Lock-in measurement on an integer number of cycles to reject the other two tracks.
    start = int(second*48000)*2+side
    window = samples[start:start+48000:2]
    return 2*abs(sum(x*complex(math.cos(i*hz*math.pi/24000), math.sin(i*hz*math.pi/24000))
                     for i, x in enumerate(window)))/len(window)


def compare(pcm, baseline, expected):
    for second, db in zip((0.75, 3.25, 5.75, 8), expected):
        for side in (0, 1):
            ref = tone(baseline, 220, second, side)
            assert ref > 0.01
            measured = 20*math.log10(tone(pcm, 220, second, side)/ref)
            print("music", second, side, "dB", round(measured, 3), flush=True)
            assert abs(measured-db) <= .5, (second, side, measured, db)


def bed(seq):
    return seq["audioTracks"][1]["clips"][0]


def test_audio():
    fixture("mix")
    baseline = t.read()
    raw = read_mix(baseline, "before")
    assert tone(raw, 440, .5, 0) > .04 and tone(raw, 440, .5, 1) < .001
    assert tone(raw, 660, .5, 1) > .04 and tone(raw, 660, .5, 0) < .001
    for db in (-97, 25):
        assert not t.commit(1, dict(op="setMasterGain", gainDb=db), mode="preview")["ok"]
    client = t.McpClient(t.cli.with_name("manduo-mcp.exe"))
    try:
        assert client.operation("manduo_open_project", dict(path=str(t.project)))["ok"]

        def duck(rev, depth=-9, ramp=5, **kwargs):
            return client.operation("manduo_duck_audio", dict(
                dialogueTrackId="A1", musicTrackId="A2", duckGainDb=depth, fadeFrames=ramp,
                expectedRevision=rev, requestId=f"duck-{rev}-{depth}-{len(kwargs)}", **kwargs))

        preview = duck(1, -12, 3, previewOnly=True)
        assert preview["ok"] and t.read() == baseline, preview
        assert preview["activeRanges"] == [{"begin": 0, "end": 50}, {"begin": 125, "end": 175}], preview
        assert preview["envelopes"]["music"][:3] == [
            dict(frame=0, db=-12), dict(frame=50, db=-12), dict(frame=53, db=0)]
        done = duck(1, -12, 3)
        assert done["ok"] and done["envelopes"] == preview["envelopes"] and done["revision"] == 2
        assert not duck(1)["ok"] and t.read()["revision"] == 2
        assert t.invoke("undo", t.project, done["undoToken"], "restore")["ok"]
        restored = t.read()
        assert bed(restored) == bed(baseline)
        rev = restored["revision"]
        assert t.commit(rev, dict(op="setTrackMute", trackId="A1", muted=True))["ok"]
        silent = duck(rev+1)
        assert silent["ok"] and not silent["duckedClips"] and t.read()["revision"] == rev+1
        assert t.commit(rev+1, dict(op="setTrackMute", trackId="A1", muted=False))["ok"]
        actual = duck(rev+2)
        assert actual["ok"] and actual["revision"] == rev+3, actual
        seq = t.read()
        assert bed(seq)["transform"] == bed(baseline)["transform"]
        assert bed(seq)["audio"]["duck"] == actual["envelopes"]["music"]
        assert duck(rev+3)["ok"] and t.read() == seq
        # Older clients must not implicitly select the first stream or erase the duck.
        legacy = dict(gainDb=0, fadeInFrames=0, fadeOutFrames=0, muted=False)
        assert t.commit(rev+3, *(dict(op="setAudioParams", clipId=c, audio=legacy)
                                 for c in ("music", "dialog")), dict(op="setMasterGain", gainDb=-6))["ok"]
        master = t.read()
        assert master["masterGainDb"] == -6 and master["audioTracks"] == seq["audioTracks"]
        bypass = duck(rev+4, bypass=True)
        assert bypass["ok"] and bed(t.read()) == bed(baseline), bypass
    finally:
        client.close()
    compare(read_mix(seq, "duck"), raw, [-9, 0, -9, 0])
    compare(read_mix(master, "master"), raw, [-15, -6, -15, -6])
    compare(read_mix(master, "master-50", fps=50), raw, [-15, -6, -15, -6])
    print("PASS selected speech, preserved manual curve, preview, stale reject, undo, mute, bypass, stereo and master")


def test_gui():
    fixture("gui-mix")
    before = t.read()
    t.desktop("--self-test-cut4-mix")
    after = t.read()
    assert abs(after["masterGainDb"]+6) <= .5 and len(bed(after)["audio"]["duck"]) > 4
    assert bed(before)["transform"] == bed(after)["transform"]
    assert not any(t["muted"] or t["solo"] for t in after["audioTracks"])
    full = (t.root / "full-monitor.wav").read_bytes()
    assert full == (t.root / "silent-monitor.wav").read_bytes()
    original = read_mix(before, "monitor-original")
    rendered = read_mix(after, "monitor-muted")
    assert full == (t.root / "monitor-muted.wav").read_bytes()
    compare(rendered, original, [-15, -6, -15, -6])
    print("PASS async duck, one gesture one revision, mixer solo/mute, monitor independence and pause")


def test_speech():
    # The synthetic pulses provide exact reference boundaries. This independent
    # fixture uses a spoken sentence with natural stops and a long silent gap.
    from win32com.client.dynamic import Dispatch
    line = t.root / "line.wav"
    voice = Dispatch("SAPI.SpVoice")
    stream = Dispatch("SAPI.SpFileStream")
    stream.Open(str(line), 3, False)
    try:
        voice.AudioOutputStream = stream
        for token in voice.GetVoices():
            if "Huihui" in token.GetDescription():
                voice.Voice = token
                break
        voice.Speak("你听见远处的钟声了吗？")
    finally:
        stream.Close()
    speech, bed_file = t.root / "lines.mov", t.root / "bed.mov"
    t.run_ffmpeg("-f", "lavfi", "-i", "color=s=320x180:r=25:d=9", "-i", line,
                 "-af", "aresample=48000,atrim=end=2,apad=whole_dur=5,aloop=loop=1:size=240000,atrim=end=9",
                 "-ac", "2", "-ar", "48000", "-c:v", "mpeg4", "-c:a", "pcm_s16le", speech)
    t.run_ffmpeg("-f", "lavfi", "-i", "color=s=320x180:r=25:d=9", "-f", "lavfi", "-i",
                 "sine=frequency=220:sample_rate=48000:duration=9",
                 "-ac", "2", "-c:v", "mpeg4", "-c:a", "pcm_s16le", bed_file)
    t.paths.update(spoken=str(speech), bed=str(bed_file))
    t.setup("speech")
    assert t.commit(0, t.clip("line", 0, 225, "A1", "spoken"), t.clip("music", 0, 225, "A2", "bed"),
                    dict(op="editTrack", trackId="A1", action="pan", value="-1"))["ok"]
    original = t.read()
    client = t.McpClient(t.cli.with_name("manduo-mcp.exe"))
    try:
        assert client.operation("manduo_open_project", dict(path=str(t.project)))["ok"]
        args = dict(dialogueTrackId="A1", musicTrackId="A2", expectedRevision=1,
                    duckGainDb=-12, fadeFrames=3)
        pre = client.operation("manduo_duck_audio", dict(args, previewOnly=True, requestId="speech-preview"))
        assert pre["ok"] and t.read() == original, pre
        spans = pre["activeRanges"]
        print("spoken activity", spans)
        assert any(r["begin"] < 50 for r in spans) and any(125 <= r["begin"] < 175 for r in spans)
        assert not any(r["begin"] < 100 and r["end"] > 75 for r in spans)
        result = client.operation("manduo_duck_audio", dict(args, requestId="speech-apply"))
        assert result["ok"] and result["envelopes"] == pre["envelopes"]
        assert not client.operation("manduo_duck_audio", dict(args, requestId="speech-stale"))["ok"]
        applied = t.read()
        assert applied["revision"] == 2
        assert t.invoke("undo", t.project, result["undoToken"], "speech-undo")["ok"]
        assert t.read()["audioTracks"] == original["audioTracks"]
    finally:
        client.close()
    reference = read_mix(original, "speech-reference")
    rendered = read_mix(applied, "speech-duck")
    stable = max(spans, key=lambda r: r["end"] - r["begin"])
    assert stable["end"] - stable["begin"] >= 13
    for second, expected in ((stable["begin"]/25, -12), (3.25, 0)):
        db = 20*math.log10(tone(rendered, 220, second, 1)/tone(reference, 220, second, 1))
        print("speech", second, db)
        assert abs(db-expected) <= .5
    print("PASS spoken sentence, natural pauses, -12 dB, 3-frame ramp, stale rejection and undo")


if __name__ == "__main__":
    if "gui" in sys.argv:
        test_gui()
    elif "speech" in sys.argv:
        test_speech()
    else:
        test_audio()
