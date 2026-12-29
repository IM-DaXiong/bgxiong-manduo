"""Offline speaker gate. Pass the installed IndexTTS venv Python as argv[1]."""
import array
import base64
import io
import json
import math
import os
from pathlib import Path
import runpy
import subprocess
import sys
import wave


AUDIO = Path(__file__).resolve().parents[2] / "src" / "agent" / "audio"
SPEAKER = AUDIO / "speaker.py"


def signal(pitch, formants, gain=1., shift=0., frames=32000, rate=16000):
    """A synthetic two-second vowel, generated entirely in memory."""
    samples = array.array("h")
    phase = 0
    for i in range(frames):
        t = i / rate
        phase += pitch * (1 + .035 * math.sin(15*t)) / rate
        envelope = .5 + .45 * math.sin(22*t + shift)
        value = sum(math.sin(math.tau * phase * round(f / pitch)) for f in formants)
        samples.append(int(gain * envelope * value * 3900))
    if sys.byteorder != "little":
        samples.byteswap()
    buf = io.BytesIO()
    with wave.open(buf, "wb") as out:
        out.setparams((1, 2, rate, 0, "NONE", ""))
        out.writeframes(samples.tobytes())
    return base64.b64encode(buf.getvalue()).decode("ascii")


def check(python, rules):
    api = runpy.run_path(str(SPEAKER))
    classify = api["classify"]
    limits = dict(minCosine=.40, maxBehindBest=.15, minActiveMs=500)
    assert classify([.36, .38], [1000, 900], limits) == ["below_minimum", "below_minimum"]
    assert classify([.8, .55], [900, 800], limits) == ["match", "behind_best"]
    assert classify([.4, .5], [500, 500], limits) == ["match", "match"]
    assert classify([.8, .9], [480, 800], limits) == ["insufficient_audio", "match"]
    try:
        api["checkpoint"](AUDIO)
    except api["Refusal"] as exc:
        assert str(exc) == "weights_unavailable"
    else:
        raise AssertionError("missing local checkpoint accepted")

    def compare(clips, expect_error=None):
        process = subprocess.run(
            [python, "-I", "-B", "-S", SPEAKER],
            env=dict(os.environ, HF_HUB_OFFLINE="1", TRANSFORMERS_OFFLINE="1", CUDA_VISIBLE_DEVICES=""),
            input=json.dumps(dict(wav=clips, rules=rules)).encode(), capture_output=True, timeout=60)
        assert process.stdout, process.stderr[-500:]
        reply = json.loads(process.stdout)
        if expect_error:
            assert process.returncode and reply == {"error": expect_error}, reply
        else:
            assert process.returncode == 0 and reply["model"] == "CAMPPlus", reply
            assert reply["weightsSha256"] == api["SHA256"] and reply["rules"] == rules
            assert len(reply["scores"]) == 2 and "embeddings" not in reply
        return reply

    anchor = signal(108, [110, 510, 890, 2450])
    similar = signal(108, [110, 510, 890, 2450], .75, .01)
    different = signal(281, [281, 820, 1800, 3900])
    silent = signal(100, [])
    short = signal(108, [110, 510, 890], frames=1200)
    compare([anchor, similar], "bad_request")
    compare([anchor, similar, signal(125, [125], rate=8000)], "bad_pcm")
    compare([silent, similar, different], "anchor_unusable")
    first = compare([anchor, similar, different])
    assert first["eligible"] == [True, False] and first["scores"][0] > first["scores"][1], first
    second = compare([anchor, different, similar])
    assert second["eligible"] == [False, True], second
    assert all(abs(a-b) < 1e-5 for a, b in zip(first["scores"], reversed(second["scores"])))
    rejected = compare([anchor, different, different])
    assert rejected["eligible"] == [False, False], rejected
    inaudible = compare([anchor, silent, short])
    assert inaudible["reasons"] == ["insufficient_audio"] * 2 and not any(inaudible["eligible"])
    print("PASS offline CAMPPlus synthetic vowels", first["scores"], first["reasons"],
          "reversed order, both rejected, short/silent, invalid input, missing checkpoint")


if __name__ == "__main__":
    rules = (json.loads(Path(sys.argv[2]).read_text(encoding="utf-8-sig")) if len(sys.argv) > 2 else
             json.loads((AUDIO / "director.zh-CN.json").read_text(encoding="utf-8-sig"))["voiceMatch"])
    check(Path(sys.argv[1]).resolve(), rules)
