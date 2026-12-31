"""Exercise source stream vs audio ordinal, selected channels and v6 upgrade."""

import sys
from pathlib import Path
import test_cut4_reliability as t


def assets(name):
    twin = t.root / "two.mov"
    # Distinct pulses make a wrong channel visible in the waveform, too.
    t.run_ffmpeg(
        "-i",
        t.paths["old"],
        "-f",
        "lavfi",
        "-i",
        "aevalsrc=0.13*sin(2*PI*440*t)*lt(t\\,2)|0.13*sin(2*PI*880*t)*gt(t\\,1):s=48000:d=4",
        "-map",
        "0:v",
        "-map",
        "0:a",
        "-map",
        "1:a",
        "-c:v",
        "copy",
        "-c:a",
        "pcm_s16le",
        twin,
    )
    t.paths["two"] = str(twin)
    t.setup(name)
    assert t.commit(0, t.clip("v", 0, 100, asset="two"))["ok"]


def mix(index, channel):
    return dict(
        op="setAudioParams",
        clipId="v-source-audio",
        audio=dict(
            gainDb=0,
            fadeInFrames=0,
            fadeOutFrames=0,
            muted=False,
            audioStreamIndex=index,
            channel=channel,
        ),
    )


def test_route():
    assets("routing")
    before = t.read()
    for index, channel in [(2, "right"), (-1, "stereo"), (1, "side")]:
        for mode in ("preview", "commit"):
            assert not t.commit(1, mix(index, channel), mode=mode)["ok"]
            assert t.read() == before
    op = mix(1, "right")
    assert t.commit(1, op, mode="preview")["ok"] and t.read() == before
    result = t.commit(1, op)
    assert result["ok"], result
    seq = t.read()
    route = seq["audioTracks"][0]["clips"][0]["audio"]
    assert route["audioStreamIndex"] == 1 and route["channel"] == "right"
    t.tone(t.export(seq, "only-right"), 1.5, 880)
    client = t.McpClient(t.cli.with_name("manduo-mcp.exe"))
    try:
        assert client.operation("manduo_open_project", dict(path=str(t.project)))["ok"]
        for side, hz in [("right", 880), ("left", 440)]:
            args = dict(
                assetVersionId="two",
                audioStreamIndex=2,
                channel=side,
                startSec=0,
                durationSec=4,
            )
            wav = client.operation("manduo_read_source_audio", args)
            assert wav["ok"] and wav["channels"] == 1 and wav["streamIndex"] == 2, wav
            t.tone(Path(wav["artifacts"][0]["path"]), 1.5, hz)
            stats = client.operation("manduo_analyze_source_audio", dict(**args, buckets=16))
            assert stats["ok"] and stats["channels"] == 1, stats
            print("wave", side, stats["silenceIntervals"])
            peaks = [x["peakDb"] for x in stats["waveform"]]
            assert (
                (peaks[0] < -60 and peaks[-1] > -25)
                if side == "right"
                else (peaks[-1] < -60 and peaks[0] > -25)
            )
    finally:
        client.close()
    assert t.commit(2, mix(1, "left"))["ok"]
    t.tone(t.export(t.read(), "only-left"), 1.5, 440)
    assert t.commit(3, mix(0, "stereo"))["ok"]
    t.tone(t.export(t.read(), "first-stream"), 1.5, 440)
    print("PASS stream routes, waveform, WAV, project and export")


if __name__ == "__main__":
    if "gui" in sys.argv:
        assets("gui")
        import os, array, math

        os.environ["SDL_AUDIODRIVER"] = "disk"
        t.desktop("--self-test-cut4-audio")
        for stem, hz in [("source", 880), ("program", 880), ("changed", 440)]:
            pcm = array.array("f", (t.root / (stem + ".raw")).read_bytes())
            for side in range(2):
                window = pcm[side::2]
                i = next(n for n, x in enumerate(window) if abs(x) > 0.003) + 2400
                samples = window[i : i + 12000]

                def amp(freq):
                    return (
                        abs(
                            sum(
                                s
                                * complex(
                                    math.cos(t * freq * math.pi / 24000),
                                    math.sin(t * freq * math.pi / 24000),
                                )
                                for t, s in enumerate(samples)
                            )
                        )
                        * 2
                        / len(samples)
                    )

                good, bad = amp(hz), amp(1320 - hz)
                print(stem, side, hz, good, bad)
                assert len(samples) == 12000 and good > 0.05 and bad < 0.01 * good
    else:
        test_route()
