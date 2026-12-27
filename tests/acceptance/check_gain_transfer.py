"""Verify Alt-drag to another clip using independent 440 Hz and 980 Hz tones."""
import array
import json
import math
from pathlib import Path
import subprocess
import sys

from check_gain_copy import BOTH, LEFT, SOURCE, window_db
from check_gain_keys import BLOCK, RATE, WINDOW, measure, read_pcm, stereo


# The original A1 clip always carries SOURCE. Only the destination A2 changes.
STATES = {"start": (), "enter": (.5,), "leave": (), "again": (.5,), "commitIn": (.5,),
          "vertical": LEFT, "cancel": (.5,), "center": LEFT, "commitCenter": LEFT,
          "right": BOTH, "commitOut": BOTH}
SCHEDULE = (.30, .90, 1.35, 1.80, 2.25, 4., 4.40, 4.80, 5.20, 6.92, 7.37)


def check(name, readings, t, groups, db, tolerance):
    a, b = window_db(t, SOURCE, db), window_db(t, groups, db)
    if any(abs(x - a) > tolerance or abs(y - b) > tolerance for x, y in readings):
        raise ValueError(f"{name} {t:.3f}s: expected 440/980 Hz {a:.3f}/{b:.3f} dB, got {readings}")
    x, y = (sum(pair) / len(readings) for pair in zip(*readings))
    return f"{name} {t:.3f}s: 440 Hz {x:+.3f} dB, 980 Hz {y:+.3f} dB"


def playback(samples, events):
    if [e["name"] for e in events] != list(STATES):
        raise ValueError("Incomplete transfer gestures")
    if any(not math.isclose(e["db"], -9.4, abs_tol=1e-6) for e in events):
        raise ValueError("Transfer must preserve the -9.4 dB plateau")
    at = [e["sample"] for e in events]
    if (any(b - a < 7 * WINDOW for a, b in zip(at, at[1:]))
            or any(abs(sample / RATE - t) > .25 for sample, t in zip(at, SCHEDULE))):
        raise ValueError(f"Unexpected transfer timing: {at}")
    first = next((i // 2 for i, value in enumerate(samples) if value != 0), None)
    if first is None:
        raise ValueError("No sound in transfer.raw")
    origin = first // BLOCK * BLOCK
    end = int(9.45 * RATE)
    channels, reference = stereo(samples, origin, end)
    for i, event in enumerate(events):
        name, db, start = event["name"], event["db"], event["sample"]
        stop = at[i + 1] if i + 1 < len(at) else end
        groups = STATES[name]
        response = "-"
        if name != "start" and not name.startswith("commit"):
            # The destination must follow while held, even when the source
            # is also ducked. Leaving the clip and Esc both restore it.
            for ms in range(50, 180, 5):
                offset = start + ms * RATE // 1000 - WINDOW
                t = (offset + WINDOW / 2) / RATE
                a, b = window_db(t, SOURCE, db), window_db(t, groups, db)
                readings = measure(channels, reference, offset)
                if all(abs(x - a) <= .3 and abs(y - b) <= .5 for x, y in readings):
                    response = f"{ms} ms"
                    break
            else:
                raise ValueError(f"{name}: no independent response within 180 ms")
            start += 4 * WINDOW
        # A release is already at its final gain. Check it without settling time.
        for offset in range(start, stop - WINDOW + 1, WINDOW):
            t = (offset + WINDOW / 2) / RATE
            result = check(name, measure(channels, reference, offset), t, groups, db, .3)
            if offset == start:
                print(result, "response", response)
    print(f"PASS continuous stereo transfer, skipped {origin} startup frames")
    return events[-1]["db"]


def verify_ramp(channels, reference, track, edge, direction, duration, db):
    # Locate 15% and 50% progress along 1-(1-u)^3 independently per tone and
    # stereo channel. The two crossings recover both the start and duration.
    previous = [0., 0.]
    crossings = [[], []]
    for step in range(-5, 40):
        t = edge + direction * step / 50
        readings = measure(channels, reference, round(t * RATE) - WINDOW // 2)
        for ch, pair in enumerate(readings):
            a, b = previous[ch], pair[track] / db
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
            raise ValueError(f"A{track+1} channel {ch}: missing ramp near {edge}s")
        span = direction * (pair[1] - pair[0]) / .35
        outer = pair[0] - direction * span * .15
        if abs(span - duration) > .10 or abs(outer - edge) > .05:
            raise ValueError(f"A{track+1}: expected {edge}s/{duration}s, got {outer:.3f}s/{span:.3f}s")
        spans.append(round(span, 3))
    print(f"PASS A{track+1} ramp at {edge:.2f}s, measured {spans} s")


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
            result = check("export", reading, t, BOTH, db, .65)
            if local in (.25, 1, 2):
                print(result)
        for track in ((0, 1) if begin in SOURCE else (1,)):
            verify_ramp(channels, reference, track, begin, 1, .5, db)
            verify_ramp(channels, reference, track, begin + 2.5, -1, 1., db)
    print("PASS A1 original, A2 three copies, asymmetric curves and outside levels")


if __name__ == "__main__":
    root = Path(sys.argv[1])
    events = json.loads((root / "transfer-events.json").read_text(encoding="utf-8"))
    exported(root / "transfer.mp4", playback(read_pcm(root / "transfer.raw"), events))
