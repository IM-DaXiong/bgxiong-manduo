"""Hear both tracks change together during a cross-clip marquee drag and after export."""
import array
import json
import math
from pathlib import Path
import subprocess
import sys

from check_gain_keys import BLOCK, RATE, WINDOW, measure, read_pcm, stereo
from check_gain_batch import DEPTHS, ramp


# Start times in seconds, per tone. Both dips are 2.5 s long. A2 starts
# six frames later, with a shallower level and the opposite curvature.
ORIGINAL = ((.5,), (.75,))
MOVED = ((3.5,), (3.75,))
COPIED = ((3.5, 6.5), (3.75, 6.75))
STATES = {"start": ORIGINAL, "move": MOVED, "cancel": ORIGINAL, "again": MOVED,
          "commitMove": MOVED, "copy": COPIED, "leave": MOVED, "return": COPIED,
          "commitCopy": COPIED}
SCHEDULE = (.30, 1.15, 1.55, 1.95, 2.35, 7.15, 7.55, 7.95, 8.35)


def expected(t, starts, track):
    for begin in starts:
        local = t - begin
        if 0. <= local <= 2.5:
            u = min(2 * local, 1., 2.5 - local)
            return DEPTHS[track] * (u ** 3 if track else 1 - (1 - u) ** 3)
    return 0.


def window_db(t, starts, track):
    # Average the changing amplitude over the same window as the tone meter.
    levels = (10 ** (expected(t + ((i + .5) / 20 - .5) * WINDOW / RATE, starts, track) / 20)
              for i in range(20))
    return 20 * math.log10(sum(levels) / 20)


def matches(readings, t, state, tolerance):
    a, b = (window_db(t, starts, track) for track, starts in enumerate(state))
    return all(abs(x - a) <= tolerance and abs(y - b) <= tolerance for x, y in readings)


def check(name, readings, t, state, tolerance):
    if not matches(readings, t, state, tolerance):
        a, b = (window_db(t, starts, track) for track, starts in enumerate(state))
        raise ValueError(f"{name} {t:.3f}s: expected 440/980 Hz {a:.3f}/{b:.3f} dB, got {readings}")
    x, y = (sum(pair) / len(readings) for pair in zip(*readings))
    return f"{name} {t:.3f}s: 440 Hz {x:+.3f} dB, 980 Hz {y:+.3f} dB"


def playback(samples, events):
    if [e["name"] for e in events] != list(STATES):
        raise ValueError("Incomplete marquee gestures")
    if any(not math.isclose(e[key], depth, abs_tol=1e-6)
           for e in events for key, depth in zip(("db", "db2"), DEPTHS)):
        raise ValueError("The two dips must retain their distinct depths")
    at = [e["sample"] for e in events]
    if (any(b - a < 7 * WINDOW for a, b in zip(at, at[1:]))
            or any(abs(sample / RATE - t) > .25 for sample, t in zip(at, SCHEDULE))):
        raise ValueError(f"Unexpected marquee timing: {at}")
    first = next((i // 2 for i, value in enumerate(samples) if value != 0), None)
    if first is None:
        raise ValueError("No sound in marquee.raw")
    origin = first // BLOCK * BLOCK
    end = int(9.45 * RATE)
    channels, reference = stereo(samples, origin, end)
    for i, event in enumerate(events):
        name, start = event["name"], event["sample"]
        stop = at[i + 1] if i + 1 < len(at) else end
        state = STATES[name]
        response = "-"
        if name != "start" and not name.startswith("commit"):
            # Require simultaneous response on both tones, on both channels.
            for ms in range(50, 180, 5):
                offset = start + ms * RATE // 1000 - WINDOW
                t = (offset + WINDOW / 2) / RATE
                if matches(measure(channels, reference, offset), t, state, .5):
                    response = f"{ms} ms"
                    break
            else:
                raise ValueError(f"{name}: no simultaneous response within 180 ms")
            start += 4 * WINDOW
        # Release must continue the preview without a return to the old state.
        for offset in range(start, stop - WINDOW + 1, WINDOW):
            t = (offset + WINDOW / 2) / RATE
            result = check(name, measure(channels, reference, offset), t, state, .3)
            if offset == start:
                print(result, "response", response)
    print(f"PASS continuous stereo marquee, skipped {origin} startup frames")


def exported(path):
    data = subprocess.check_output(["ffmpeg", "-v", "error", "-i", str(path), "-map", "0:a:0",
                                    "-ar", str(RATE), "-ac", "2", "-f", "f32le", "pipe:1"], timeout=30)
    samples = array.array("f", data)
    if sys.byteorder != "little":
        samples.byteswap()
    if abs(len(samples) // 2 - 10 * RATE) > WINDOW:
        raise ValueError(f"Expected 10 s, decoded {len(samples) / (2 * RATE):.3f} s")
    channels, reference = stereo(samples, 0, int(9.9 * RATE), check_from=WINDOW)
    # Include both vacated locations. A copy that left an old dip behind
    # must fail even if both new groups sound right.
    for begin in (*ORIGINAL[0], *ORIGINAL[1], *COPIED[0], *COPIED[1]):
        for local in (-.1, .05, .125, .25, .375, .5, 1, 1.5, 1.75, 2, 2.25, 2.4, 2.6):
            t = begin + local
            reading = measure(channels, reference, round(t * RATE) - WINDOW // 2)
            result = check("export", reading, t, COPIED, .65)
            if local == 1:
                print(result)
    attacks = []
    for track, starts in enumerate(COPIED):
        ends = []
        pair = []
        for begin in starts:
            attack = ramp(channels, reference, track, track, begin, 1, .5)
            pair.append(attack)
            if ends:
                gaps = [a - b for a, b in zip(attack, ends)]
                if any(abs(gap - .5) > .08 for gap in gaps):
                    raise ValueError(f"A{track+1}: changed inter-group gap {gaps}")
                print(f"PASS A{track+1} gap {[round(gap, 3) for gap in gaps]} s")
            ends = ramp(channels, reference, track, track, begin + 2.5, -1, 1.)
        attacks.append(pair)
    for a1, a2 in zip(*attacks):
        offsets = [b - a for a, b in zip(a1, a2)]
        if any(abs(offset - .25) > .05 for offset in offsets):
            raise ValueError(f"Changed inter-track spacing: {offsets}")
        print(f"PASS inter-track offsets {[round(offset, 3) for offset in offsets]} s")
    print("PASS moved and copied both tracks, opposite curves, depths and spacing")


if __name__ == "__main__":
    root = Path(sys.argv[1])
    events = json.loads((root / "marquee-events.json").read_text(encoding="utf-8"))
    playback(read_pcm(root / "marquee.raw"), events)
    exported(root / "marquee.mp4")
