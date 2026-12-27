"""Check a captured two-track gain gesture. Pass the directory containing events.json and playback.raw."""
import array
import cmath
import json
import math
from pathlib import Path
import sys


RATE = 48000
BLOCK = 512
WINDOW = RATE // 20  # 50 ms contains exactly 22 and 49 periods, respectively.
TONES = [[cmath.exp(-2j * math.pi * hz * i / RATE) for i in range(WINDOW)]
         for hz in (440, 980)]


def levels(channel, start):
    window = channel[start:start + WINDOW]
    return [abs(sum(x * y for x, y in zip(window, tone))) * 2 / WINDOW for tone in TONES]


def verify(samples, events):
    if len(samples) % 2 or len(events) < 2 or events[0]["name"] != "unity" or events[0]["db"] != 0:
        raise ValueError("Expected stereo samples and a gain gesture starting at unity")
    # SDL can emit silent callbacks before the decoder is ready. The edit clock
    # counts stereo frames consumed, not those initial device blocks.
    first = next((i // 2 for i, x in enumerate(samples) if x != 0), None)
    if first is None:
        raise ValueError("No signal in playback.raw")
    origin = first // BLOCK * BLOCK
    end = events[-1]["sample"] + 7 * WINDOW
    if origin + end > len(samples) // 2:
        raise ValueError("Incomplete capture after final gesture")
    channels = [samples[2 * origin + c:2 * (origin + end):2] for c in (0, 1)]
    for c, channel in enumerate(channels):
        silent = 0
        for i, x in enumerate(channel):
            if not math.isfinite(x):
                raise ValueError(f"Invalid signal at channel {c}, sample {i}")
            silent = silent + 1 if abs(x) < 1e-7 else 0
            if silent >= RATE // 1000:
                raise ValueError(f"Silent gap at channel {c}, sample {i}")

    baseline = [levels(ch, events[0]["sample"]) for ch in channels]
    if min(min(pair) for pair in baseline) < .001:
        raise ValueError(f"Missing 440/980 Hz reference tones: {baseline}")

    def relative(offset):
        return [[20 * math.log10(max(1e-12, amp) / ref) for amp, ref in zip(levels(ch, offset), pair)]
                for ch, pair in zip(channels, baseline)]

    previous = None
    for event in events:
        name, at, db = event["name"], event["sample"], event["db"]
        if not math.isfinite(db) or at < 0 or (previous and at - previous["sample"] < 7 * WINDOW):
            raise ValueError(f"Invalid or overlapping event: {event}")
        steady = [pair for n in (4, 5, 6) for pair in relative(at + n * WINDOW)]
        if any(abs(gain - db) > .25 or abs(control) > .2 for gain, control in steady):
            raise ValueError(f"{name}: expected {db}/0 dB, got {steady}")
        response = "-"
        if previous and db != previous["db"]:
            for ms in range(50, 180, 5):
                window = relative(at + ms * RATE // 1000 - WINDOW)
                if all(abs(gain - db) <= .5 for gain, _ in window):
                    response = f"{ms} ms"
                    break
            else:
                raise ValueError(f"{name}: 440 Hz response did not settle within 180 ms")
        target, control = (sum(values) / len(steady) for values in zip(*steady))
        print(f"{name}: 440 Hz {target:+.3f} dB, 980 Hz {control:+.3f} dB, response {response}")
        previous = event
    print(f"PASS continuous stereo output, {end} frames, {origin} startup frames skipped")
    return baseline


def read_pcm(path):
    pcm = array.array("f", path.read_bytes())
    if sys.byteorder != "little":
        pcm.byteswap()
    return pcm


if __name__ == "__main__":
    root = Path(sys.argv[1])
    events = json.loads((root / "events.json").read_text(encoding="utf-8"))
    if [e["name"] for e in events] != ["unity", "up", "down", "cancel", "preview", "commit"]:
        raise ValueError("Incomplete gain gesture")
    reference = verify(read_pcm(root / "playback.raw"), events)
    for action, expected in (("replay", events[-1]["db"]), ("undo", 0)):
        pcm = read_pcm(root / (action + ".raw"))
        if len(pcm) < 12 * WINDOW:
            raise ValueError(f"{action}: short capture")
        for channel in (0, 1):
            amps = levels(pcm[channel::2], len(pcm) // 2 - 2 * WINDOW)
            gain, other = [20 * math.log10(a / ref) for a, ref in zip(amps, reference[channel])]
            if abs(gain - expected) > .25 or abs(other) > .2:
                raise ValueError(f"{action}: expected {expected}/0 dB, got {gain}/{other}")
        print(f"PASS {action} {expected} dB")
