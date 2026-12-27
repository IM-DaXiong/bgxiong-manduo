"""Verify non-destructive group copies in the SDL mix and exported audio."""
import array
import json
import math
from pathlib import Path
import subprocess
import sys

from check_gain_keys import BLOCK, RATE, WINDOW, check, measure, read_pcm, stereo


# Start times in seconds. The original never disappears during a drag.
SOURCE = (3.5,)
LEFT = (.5, 3.5)
BOTH = (.5, 3.5, 6.5)
STATES = {"start": SOURCE, "enter": LEFT, "overlap": SOURCE, "again": LEFT, "commitIn": LEFT,
          "exit": BOTH, "cancel": LEFT, "right": BOTH, "commitOut": BOTH}


def expected(t, groups, db):
    for begin in groups:
        if begin <= t < begin + 2.5:
            u = min(2 * (t - begin), 1., begin + 2.5 - t)
            return db * (1 - (1 - u) ** 3)
    return 0.


def window_db(t, groups, db):
    # At a steep corner the mean amplitude in a 50 ms analysis window differs
    # from the amplitude at its centre. Average in linear amplitude units.
    levels = (10 ** (expected(t + ((i + .5) / 20 - .5) * WINDOW / RATE, groups, db) / 20)
              for i in range(20))
    return 20 * math.log10(sum(levels) / 20)


def playback(samples, events):
    if [e["name"] for e in events] != list(STATES):
        raise ValueError("Incomplete copy gestures")
    if any(not math.isclose(e["db"], -9.4, abs_tol=1e-6) for e in events):
        raise ValueError("Copying must preserve the -9.4 dB plateau")
    at = [e["sample"] for e in events]
    schedule = (.30, .90, 1.35, 1.80, 2.25, 6.92, 7.37, 7.82, 8.27)
    if (any(b - a < 7 * WINDOW for a, b in zip(at, at[1:]))
            or any(abs(sample / RATE - t) > .25 for sample, t in zip(at, schedule))):
        raise ValueError(f"Unexpected copy timing: {at}")
    first = next((i // 2 for i, value in enumerate(samples) if value != 0), None)
    if first is None:
        raise ValueError("No sound in copy.raw")
    origin = first // BLOCK * BLOCK
    end = int(9.45 * RATE)
    channels, reference = stereo(samples, origin, end)
    for i, event in enumerate(events):
        name, db, start = event["name"], event["db"], event["sample"]
        stop = at[i + 1] if i + 1 < len(at) else end
        groups = STATES[name]
        response = "-"
        if name not in ("start", "commitIn", "commitOut"):
            # An invalid destination and Esc must both remove the held copy
            # before the following gesture. Neither should touch the second track.
            for ms in range(50, 180, 5):
                offset = start + ms * RATE // 1000 - WINDOW
                target = window_db((offset + WINDOW / 2) / RATE, groups, db)
                readings = measure(channels, reference, offset)
                if all(abs(a - target) <= .5 and abs(b) <= .2 for a, b in readings):
                    response = f"{ms} ms"
                    break
            else:
                raise ValueError(f"{name}: no independent response within 180 ms")
            start += 4 * WINDOW
        for offset in range(start, stop - WINDOW + 1, WINDOW):
            t = (offset + WINDOW / 2) / RATE
            result = check(f"{name} {t:.3f}s", measure(channels, reference, offset),
                           window_db(t, groups, db), .3, .2)
            if offset == start:
                print(result, "response", response)
    print(f"PASS continuous stereo copies, skipped {origin} startup frames")
    return events[-1]["db"]


def verify_ramp(channels, reference, edge, direction, duration, db):
    # Recover the outer edge and duration from two shape crossings on each
    # channel. Read from the quiet gap toward the plateau in either direction.
    previous = [0., 0.]
    crossings = [[], []]
    for step in range(-5, 40):
        t = edge + direction * step / 50
        reading = measure(channels, reference, round(t * RATE) - WINDOW // 2)
        for ch, (gain, _) in enumerate(reading):
            a, b = previous[ch], gain / db
            if len(crossings[ch]) < 2:
                level = 1 - (1 - (.15, .5)[len(crossings[ch])]) ** 3
                if a < level <= b:
                    crossings[ch].append(t - direction * (b - level) / (b - a) / 50)
            previous[ch] = b
        if all(len(pair) == 2 for pair in crossings):
            break
    spans = []
    for ch, pair in enumerate(crossings):
        if len(pair) != 2:
            raise ValueError(f"Channel {ch}: missing ramp near {edge}s")
        span = direction * (pair[1] - pair[0]) / .35
        outer = pair[0] - direction * span * .15
        if abs(span - duration) > .10 or abs(outer - edge) > .05:
            raise ValueError(f"Expected {edge}s/{duration}s, measured {outer:.3f}s/{span:.3f}s")
        spans.append(round(span, 3))
    print(f"PASS ramp at {edge:.2f}s, measured {spans} s")


def exported(path, db):
    data = subprocess.check_output(["ffmpeg", "-v", "error", "-i", str(path), "-map", "0:a:0",
                                    "-ar", str(RATE), "-ac", "2", "-f", "f32le", "pipe:1"], timeout=30)
    samples = array.array("f", data)
    if sys.byteorder != "little":
        samples.byteswap()
    if abs(len(samples) // 2 - 10 * RATE) > WINDOW:
        raise ValueError(f"Expected 10 s, decoded {len(samples) / (2 * RATE):.3f} s")
    channels, reference = stereo(samples, 0, int(9.9 * RATE), check_from=WINDOW)
    for begin in BOTH:
        for local in (-.1, .05, .125, .25, .375, .5, 1, 1.5, 1.75, 2, 2.25, 2.4, 2.6):
            t = begin + local
            reading = measure(channels, reference, round(t * RATE) - WINDOW // 2)
            result = check(f"export {t:.3f}s", reading, window_db(t, BOTH, db), .65, .5)
            if local in (.25, 1, 2):
                print(result)
        verify_ramp(channels, reference, begin, 1, .5, db)
        verify_ramp(channels, reference, begin + 2.5, -1, 1., db)
    print("PASS original plus both copies, asymmetric curves, plateaus and outside levels")


if __name__ == "__main__":
    root = Path(sys.argv[1])
    events = json.loads((root / "copy-events.json").read_text(encoding="utf-8"))
    exported(root / "copy.mp4", playback(read_pcm(root / "copy.raw"), events))
