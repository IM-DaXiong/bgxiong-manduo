"""Measure the source and destination of a four-point move in the live mix and export."""
import array
import json
import math
from pathlib import Path
import subprocess
import sys

from check_gain_copy import BOTH, SOURCE, window_db
from check_gain_keys import BLOCK, RATE, WINDOW, measure, read_pcm, stereo
from check_gain_transfer import verify_ramp


# Each event leaves exactly one audible group. Its owner is 440 Hz on A1
# or 980 Hz on A2. The other tone must recover before mouse release.
ORIGINAL = (SOURCE, ())
LEFT = ((), (.5,))
CENTER = ((), SOURCE)
RIGHT = ((6.5,), ())
FINAL = ((), (6.5,))
STATES = {"start": ORIGINAL, "enter": LEFT, "leave": ORIGINAL, "return": LEFT,
          "abort": ORIGINAL, "vertical": CENTER, "cancel": ORIGINAL, "center": CENTER,
          "commitCenter": CENTER, "right": RIGHT, "commitRight": RIGHT,
          "down": FINAL, "commitDown": FINAL}
SCHEDULE = (.30, .90, 1.35, 1.80, 2.25, 4., 4.40, 4.80, 5.20, 6.92, 7.37, 7.82, 8.27)


def targets(t, state, db):
    return tuple(window_db(t, groups, db) for groups in state)


def check(name, readings, t, state, db, tolerance):
    a, b = targets(t, state, db)
    if any(abs(x - a) > tolerance or abs(y - b) > tolerance for x, y in readings):
        raise ValueError(f"{name} {t:.3f}s: expected 440/980 Hz {a:.3f}/{b:.3f} dB, got {readings}")
    x, y = (sum(pair) / len(readings) for pair in zip(*readings))
    return f"{name} {t:.3f}s: 440 Hz {x:+.3f} dB, 980 Hz {y:+.3f} dB"


def playback(samples, events):
    if [e["name"] for e in events] != list(STATES):
        raise ValueError("Incomplete relocation gestures")
    if any(not math.isclose(e["db"], -9.4, abs_tol=1e-6) for e in events):
        raise ValueError("Moving must preserve the -9.4 dB plateau")
    at = [e["sample"] for e in events]
    if (any(b - a < 7 * WINDOW for a, b in zip(at, at[1:]))
            or any(abs(sample / RATE - t) > .25 for sample, t in zip(at, SCHEDULE))):
        raise ValueError(f"Unexpected relocation timing: {at}")
    first = next((i // 2 for i, value in enumerate(samples) if value != 0), None)
    if first is None:
        raise ValueError("No sound in relocate.raw")
    origin = first // BLOCK * BLOCK
    end = int(9.45 * RATE)
    channels, reference = stereo(samples, origin, end)
    for i, event in enumerate(events):
        name, db, start = event["name"], event["db"], event["sample"]
        stop = at[i + 1] if i + 1 < len(at) else end
        state = STATES[name]
        response = "-"
        if name != "start" and not name.startswith("commit"):
            # Require both tracks in the same 50 ms window on both channels.
            # This catches a stale dip at the source even if the target is correct.
            for ms in range(50, 180, 5):
                offset = start + ms * RATE // 1000 - WINDOW
                t = (offset + WINDOW / 2) / RATE
                a, b = targets(t, state, db)
                readings = measure(channels, reference, offset)
                if all(abs(x - a) <= .5 and abs(y - b) <= .5 for x, y in readings):
                    response = f"{ms} ms"
                    break
            else:
                raise ValueError(f"{name}: no simultaneous response within 180 ms")
            start += 4 * WINDOW
        # No settling allowance on release. The held preview must continue.
        for offset in range(start, stop - WINDOW + 1, WINDOW):
            t = (offset + WINDOW / 2) / RATE
            result = check(name, measure(channels, reference, offset), t, state, db, .3)
            if offset == start:
                print(result, "response", response)
    print(f"PASS continuous stereo relocation, skipped {origin} startup frames")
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
    # Inspect the cancelled left group and the former centre as thoroughly
    # as the final right group. Neither track may retain an old dip.
    for begin in BOTH:
        for local in (-.1, .05, .125, .25, .375, .5, 1, 1.5, 1.75, 2, 2.25, 2.4, 2.6):
            t = begin + local
            reading = measure(channels, reference, round(t * RATE) - WINDOW // 2)
            result = check("export", reading, t, FINAL, db, .65)
            if local in (.25, 1, 2):
                print(result)
    verify_ramp(channels, reference, 1, 6.5, 1, .5, db)
    verify_ramp(channels, reference, 1, 9., -1, 1., db)
    print("PASS A1 restored, A2 right group only, asymmetric curves and outside levels")


if __name__ == "__main__":
    root = Path(sys.argv[1])
    events = json.loads((root / "relocate-events.json").read_text(encoding="utf-8"))
    exported(root / "relocate.mp4", playback(read_pcm(root / "relocate.raw"), events))
