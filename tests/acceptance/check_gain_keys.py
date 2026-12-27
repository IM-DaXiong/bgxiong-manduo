"""Check the recorded gestures and exports of four-point gain edits (keys, segment or range)."""
import array
import json
import math
from pathlib import Path
import subprocess
import sys

from check_live_gain import BLOCK, RATE, WINDOW, levels, read_pcm


def curve(t, db, paired, selection=False):
    if selection:
        # Six frames at 24 fps. Interpolate in dB, not linear amplitude.
        u = max(0, min(1, (t - 1) * 4, (8 - t) * 4))
        return db * u * u * (3 - 2 * u)
    # The keys at 1 and 8 seconds stay at unity. Initially only the 2 s key moves.
    if t < 2:
        return db * max(0, t - 1)
    if not paired:
        return db * max(0, (7 - t) / 5)
    return db * max(0, min(1, 8 - t))


def measure(channels, reference, start):
    return [[20 * math.log10(max(amp, 1e-12) / ref)
             for amp, ref in zip(levels(channel, start), baseline)]
            for channel, baseline in zip(channels, reference)]


def check(name, measured, expected, tolerance, control):
    if any(abs(target - expected) > tolerance or abs(other) > control for target, other in measured):
        raise ValueError(f"{name}: expected 440/980 Hz {expected:.3f}/0 dB, got {measured}")
    target, other = (sum(pair) / 2 for pair in zip(*measured))
    return f"{name}: expected {expected:+.3f} dB, 440 Hz {target:+.3f} dB, 980 Hz {other:+.3f} dB"


def stereo(samples, start, end, check_from=0):
    if len(samples) % 2 or start + end > len(samples) // 2:
        raise ValueError("Incomplete stereo output")
    channels = [samples[2 * start + c:2 * (start + end):2] for c in (0, 1)]
    for c, channel in enumerate(channels):
        quiet = 0
        for i, value in enumerate(channel):
            if not math.isfinite(value):
                raise ValueError(f"Non-finite sample at {i / RATE:.4f} s on channel {c}")
            quiet = quiet + 1 if abs(value) < 1e-7 else 0
            if i >= check_from and quiet >= RATE // 1000:
                raise ValueError(f"Silent gap at {i / RATE:.4f} s on channel {c}")
    reference = [levels(ch, RATE // 4) for ch in channels]
    if min(min(pair) for pair in reference) < .001:
        raise ValueError(f"Missing reference tones: {reference}")
    return channels, reference


def check_range(channels, reference, db, live):
    # Playback starts before the user draws the range. Only its exit ramp
    # is heard live, whereas the export must contain both ramps.
    for edge, direction in ((1, 1), (8, -1)):
        readings = []
        for u in (-.2, .2, .5, .8):
            if live and edge == 1 and u > 0:
                continue
            t = edge + direction * .25 * u
            reading = measure(channels, reference, round(t * RATE) - WINDOW // 2)
            expected = curve(t, db, True, selection=True)
            print(check(f"{'live' if live else 'export'} {t:.3f}s", reading, expected,
                        .3 if live else .65, .2 if live else .5))
            if u in (.2, .8):
                readings.append(reading)
        if readings:
            # Smoothstep rises from .104 to .896. A straight fade spans only .6.
            for (early, _), (late, _) in zip(*readings):
                delta = late - early
                if abs(delta - .792 * db) >= abs(delta - .6 * db):
                    raise ValueError(f"Expected smoothstep at {edge}s, measured span {delta:.3f} dB")


def playback(samples, events, segment=False, selection=False):
    expected_names = ["unity", "pull", "cancel", "lower", "commit"]
    if not segment and not selection:
        expected_names += ["lowerPair", "commitPair"]
    if [e["name"] for e in events] != expected_names:
        raise ValueError("Incomplete key gestures")
    db = [e["db"] for e in events]
    at = [e["sample"] for e in events]
    if (not all(math.isfinite(x) for x in db) or db[0] != 0 or db[2] != 0 or
            db[1] >= 0 or db[3] >= 0 or any(value != db[3] for value in db[4:])):
        raise ValueError(f"Unexpected key levels: {db}")
    if (at[0] < 0 or at[1] < 2 * RATE or at[-1] + 7 * WINDOW > 7 * RATE or
            any(b - a < 7 * WINDOW for a, b in zip(at, at[1:]))):
        raise ValueError(f"Invalid gesture timing: {at}")
    first = next((i // 2 for i, value in enumerate(samples) if value != 0), None)
    if first is None:
        raise ValueError("No SDL output")
    # The edit clock excludes silent blocks emitted before decoding starts.
    origin = first // BLOCK * BLOCK
    end = int(9.15 * RATE)
    channels, reference = stereo(samples, origin, end)
    for i, event in enumerate(events):
        name, sample, gain = event["name"], event["sample"], event["db"]
        paired = segment or name in ("lowerPair", "commitPair")
        response = "-"
        if name in ("pull", "cancel", "lower", "lowerPair"):
            for ms in range(50, 180, 5):
                start = sample + ms * RATE // 1000 - WINDOW
                expected = curve((start + WINDOW / 2) / RATE, gain, paired, selection)
                if all(abs(value - expected) <= .5 for value, _ in measure(channels, reference, start)):
                    response = f"{ms} ms"
                    break
            else:
                raise ValueError(f"{name}: no audible response within 180 ms")
        # Once settled, follow the changing dB curve up to the next mouse event.
        stop = at[i + 1] if i + 1 < len(events) else end
        for start in range(sample + 4 * WINDOW, stop - WINDOW + 1, WINDOW):
            t = (start + WINDOW / 2) / RATE
            result = check(f"{name} {t:.3f}s", measure(channels, reference, start),
                           curve(t, gain, paired, selection), .3, .2)
            if start == sample + 4 * WINDOW:
                print(result, "response", response)
    if selection:
        check_range(channels, reference, db[-1], live=True)
    print(f"PASS continuous SDL mix, skipped {origin} startup frames")
    return db[-1]


def exported(path, db, selection=False):
    data = subprocess.check_output(["ffmpeg", "-v", "error", "-i", str(path), "-map", "0:a:0",
                                    "-ar", str(RATE), "-ac", "2", "-f", "f32le", "pipe:1"], timeout=30)
    samples = array.array("f", data)
    if sys.byteorder != "little":
        samples.byteswap()
    if abs(len(samples) // 2 - 10 * RATE) > WINDOW:
        raise ValueError(f"Expected 10 s, decoded {len(samples) / (2 * RATE):.3f} s")
    # Ignore AAC priming and tail padding when checking continuity.
    channels, reference = stereo(samples, 0, int(9.9 * RATE), check_from=WINDOW)
    for t in (.5, 1.5, 4, 7.5, 9):
        reading = measure(channels, reference, int(t * RATE) - WINDOW // 2)
        print(check(f"export {t:.1f}s", reading, curve(t, db, True, selection), .65, .5))
    if selection:
        check_range(channels, reference, db, live=False)
    print("PASS exported ramps, plateau and recovery")


if __name__ == "__main__":
    root = Path(sys.argv[1])
    found = False
    for prefix, log in (("keys", "key-events.json"), ("segment", "segment-events.json"),
                        ("range", "range-events.json")):
        event_file, raw, video = root / log, root / f"{prefix}.raw", root / f"{prefix}.mp4"
        if not any(path.exists() for path in (event_file, raw, video)):
            continue
        found = True
        print(f"Checking {prefix} gesture")
        events = json.loads(event_file.read_text(encoding="utf-8"))
        selection = prefix == "range"
        db = playback(read_pcm(raw), events, segment=prefix == "segment", selection=selection)
        exported(video, db, selection=selection)
    if not found:
        raise FileNotFoundError(f"No keys, segment or range recording in {root}")
