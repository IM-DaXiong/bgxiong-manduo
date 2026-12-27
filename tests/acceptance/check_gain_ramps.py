"""Check independent gain ramp edits in ramps.raw, ramp-events.json and ramps.mp4."""
import array
import json
import math
from pathlib import Path
import subprocess
import sys

from check_gain_keys import BLOCK, RATE, WINDOW, check, measure, read_pcm, stereo


# Seconds occupied by each ramp after the event. The outer keys stay at 1 and 8 s.
RAMPS = {
    "start": (.25, .25), "enter": (3, .25), "cancel": (.25, .25),
    "again": (3, .25), "commitIn": (3, .25), "exit": (3, 2), "commitOut": (3, 2),
}


def expected(t, name, db):
    left, right = RAMPS[name]
    u = max(0, min(1, (t - 1) / left, (8 - t) / right))
    return db * u * u * (3 - 2 * u)


def playback(samples, events):
    if [event["name"] for event in events] != list(RAMPS):
        raise ValueError("Incomplete ramp gestures")
    if any(not math.isclose(event["db"], -9.4, abs_tol=1e-6) for event in events):
        raise ValueError("Changing ramp length must preserve the -9.4 dB plateau")
    at = [event["sample"] for event in events]
    schedule = (1.55, 2, 2.45, 2.9, 6.9, 7.35)
    if (not 0 <= at[0] < RATE or any(b - a < 7 * WINDOW for a, b in zip(at, at[1:]))
            or any(abs(sample / RATE - t) > .25 for sample, t in zip(at[1:], schedule))):
        raise ValueError(f"Unexpected ramp gesture timing: {at}")
    first = next((i // 2 for i, value in enumerate(samples) if value != 0), None)
    if first is None:
        raise ValueError("No sound in ramps.raw")
    origin = first // BLOCK * BLOCK
    end = int(9.15 * RATE)
    channels, reference = stereo(samples, origin, end)
    for i, event in enumerate(events):
        name, db, sample = event["name"], event["db"], event["sample"]
        stop = at[i + 1] if i + 1 < len(at) else end
        response = "-"
        start = sample
        if name in ("enter", "cancel", "again", "exit"):
            # Check the actual evolving curve while the pointer is still held.
            for ms in range(50, 180, 5):
                offset = sample + ms * RATE // 1000 - WINDOW
                target = expected((offset + WINDOW / 2) / RATE, name, db)
                reading = measure(channels, reference, offset)
                if all(abs(a - target) <= .5 and abs(b) <= .2 for a, b in reading):
                    response = f"{ms} ms"
                    break
            else:
                raise ValueError(f"{name}: no independent response within 180 ms")
            start += 4 * WINDOW
        # Mouse release must not briefly restore the previous curve.
        for offset in range(start, stop - WINDOW + 1, WINDOW):
            t = (offset + WINDOW / 2) / RATE
            result = check(f"{name} {t:.3f}s", measure(channels, reference, offset),
                           expected(t, name, db), .3, .2)
            if offset == start:
                print(result, "response", response)
    print(f"PASS continuous stereo ramps, skipped {origin} startup frames")
    return events[-1]["db"]


def exported(path, db):
    data = subprocess.check_output(["ffmpeg", "-v", "error", "-i", str(path), "-map", "0:a:0",
                                    "-ar", str(RATE), "-ac", "2", "-f", "f32le", "pipe:1"], timeout=30)
    samples = array.array("f", data)
    if sys.byteorder != "little":
        samples.byteswap()
    if abs(len(samples) // 2 - 10 * RATE) > WINDOW:
        raise ValueError(f"Expected 10 s, decoded {len(samples) / (2 * RATE):.3f} s")
    channels, reference = stereo(samples, 0, int(9.9 * RATE), check_from=WINDOW)
    for t in (.5, .95, 1.6, 2.5, 3.4, 4, 5, 6, 6.4, 7, 7.6, 8.05, 9):
        reading = measure(channels, reference, round(t * RATE) - WINDOW // 2)
        print(check(f"export {t:.2f}s", reading, expected(t, "commitOut", db), .65, .5))
    # Estimate each duration from its half-depth crossing, independently of the
    # editor's key positions. Smoothstep reaches half depth halfway through.
    for edge, direction, length in ((1, 1, 3), (8, -1, 2)):
        previous = (0, 0)
        lengths = [None, None]
        for step in range(1, 81):
            t = edge + direction * step / 20
            reading = measure(channels, reference, round(t * RATE) - WINDOW // 2)
            current = tuple(target / db for target, _ in reading)
            for ch, (a, b) in enumerate(zip(previous, current)):
                if lengths[ch] is None and a < .5 <= b:
                    lengths[ch] = 2 * (step - 1 + (.5 - a) / (b - a)) / 20
            if None not in lengths:
                break
            previous = current
        else:
            raise ValueError(f"No half-depth crossing from {edge} s")
        if any(abs(found - length) > .15 for found in lengths):
            raise ValueError(f"Expected {length} s ramp at {edge} s, got {lengths}")
        print(f"PASS {length} s ramp, measured {[round(x, 3) for x in lengths]} s")


if __name__ == "__main__":
    root = Path(sys.argv[1])
    events = json.loads((root / "ramp-events.json").read_text(encoding="utf-8"))
    exported(root / "ramps.mp4", playback(read_pcm(root / "ramps.raw"), events))
