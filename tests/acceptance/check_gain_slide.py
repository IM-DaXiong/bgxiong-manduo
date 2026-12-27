"""Verify sliding a four-key dip without changing its sound or moving either clip."""
import array
import json
import math
from pathlib import Path
import subprocess
import sys

from check_gain_keys import BLOCK, RATE, WINDOW, check, measure, read_pcm, stereo
from check_gain_shapes import expected as shaped_gain


# Offset in seconds from the original 1/4/6/8 s keys, including the held previews.
SHIFT = {"start": 0, "enter": 1, "cancel": 0, "again": 1,
         "commitIn": 1, "exit": -.5, "commitOut": -.5}


def expected(t, name, db):
    return shaped_gain(t - SHIFT[name], "commitOut", db)


def playback(samples, events):
    if [e["name"] for e in events] != list(SHIFT):
        raise ValueError("Incomplete slide gestures")
    if any(not math.isclose(e["db"], -9.4, abs_tol=1e-6) for e in events):
        raise ValueError("Sliding must preserve the -9.4 dB plateau")
    at = [e["sample"] for e in events]
    schedule = (1.55, 2, 2.45, 2.9, 6.9, 7.35)
    if (not 0 <= at[0] < RATE or any(b - a < 7 * WINDOW for a, b in zip(at, at[1:]))
            or any(abs(sample / RATE - t) > .25 for sample, t in zip(at[1:], schedule))):
        raise ValueError(f"Unexpected slide timing: {at}")
    first = next((i // 2 for i, value in enumerate(samples) if value != 0), None)
    if first is None:
        raise ValueError("No sound in slide.raw")
    origin = first // BLOCK * BLOCK
    end = int(9.15 * RATE)
    channels, reference = stereo(samples, origin, end)
    for i, e in enumerate(events):
        name, db, start = e["name"], e["db"], e["sample"]
        stop = at[i + 1] if i + 1 < len(at) else end
        response = "-"
        if name in ("enter", "cancel", "again", "exit"):
            for ms in range(50, 180, 5):
                offset = start + ms * RATE // 1000 - WINDOW
                target = expected((offset + WINDOW / 2) / RATE, name, db)
                readings = measure(channels, reference, offset)
                if all(abs(a - target) <= .5 and abs(b) <= .2 for a, b in readings):
                    response = f"{ms} ms"
                    break
            else:
                raise ValueError(f"{name}: no independent response within 180 ms")
            start += 4 * WINDOW
        # A release must continue the held curve with no return to its old position.
        for offset in range(start, stop - WINDOW + 1, WINDOW):
            t = (offset + WINDOW / 2) / RATE
            result = check(f"{name} {t:.3f}s", measure(channels, reference, offset),
                           expected(t, name, db), .3, .2)
            if offset == start:
                print(result, "response", response)
    print(f"PASS continuous stereo slide, skipped {origin} startup frames")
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
    for t in (.45, .8, 1.25, 2, 2.75, 3.5, 4.5, 5.5, 6, 6.5, 7, 7.3, 7.55, 8.05, 9):
        reading = measure(channels, reference, round(t * RATE) - WINDOW // 2)
        print(check(f"export {t:.2f}s", reading, expected(t, "commitOut", db), .65, .5))

    # Both ramps follow 1-(1-u)^3 from their outer edge toward the plateau.
    # Fit the two edges and durations from measured crossings, without assuming
    # that the audio actually starts or finishes at the requested positions.
    for origin, direction, edge, duration in ((0, 1, .5, 3), (8, -1, 7.5, 2)):
        previous = [0., 0.]
        crossings = [[], []]
        for step in range(1, 81):
            t = origin + direction * step / 20
            reading = measure(channels, reference, round(t * RATE) - WINDOW // 2)
            for ch, (gain, _) in enumerate(reading):
                a, b = previous[ch], gain / db
                if len(crossings[ch]) < 2:
                    level = 1 - (1 - (.15, .5)[len(crossings[ch])]) ** 3
                    if a < level <= b:
                        crossings[ch].append(t - direction * (b - level) / (b - a) / 20)
                previous[ch] = b
            if all(len(pair) == 2 for pair in crossings):
                break
        for ch, pair in enumerate(crossings):
            if len(pair) != 2:
                raise ValueError(f"Channel {ch}: missing ramp near {edge}s")
            span = direction * (pair[1] - pair[0]) / .35
            outer = pair[0] - direction * span * .15
            if abs(span - duration) > .18 or abs(outer - edge) > .07:
                raise ValueError(f"Expected {edge}s/{duration}s, measured {outer:.3f}s/{span:.3f}s")
            print(f"PASS channel {ch} outer edge {outer:.3f}s, ramp duration {span:.3f}s")


if __name__ == "__main__":
    root = Path(sys.argv[1])
    events = json.loads((root / "slide-events.json").read_text(encoding="utf-8"))
    exported(root / "slide.mp4", playback(read_pcm(root / "slide.raw"), events))
