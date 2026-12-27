"""Check simultaneous gain changes on two tracks during a drag and in the mixdown."""
import array
import json
import math
from pathlib import Path
import subprocess
import sys

from check_gain_keys import BLOCK, RATE, WINDOW, measure, read_pcm, stereo
from check_gain_batch import DEPTHS, ramp


# Both groups retain opposite cubic shapes. They are staggered by six
# frames, so their common plateau lasts from 1.25 to 7 seconds.
BEGIN = (.5, .75)
ORIGINAL = (-5.2, -1.)
STATES = {"start": 0., "up": 4.2, "down": -6.8, "cancel": 0., "raise": 2.2,
          "lower": -4.2, "commit": -4.2}
SCHEDULE = (.30, 1.60, 2.25, 2.90, 3.55, 4.20, 4.85)


def expected(t, delta, track):
    local = t - BEGIN[track]
    u = max(0., min(2 * local, 1., 7.5 - local))
    shape = u ** 3 if track else 1 - (1 - u) ** 3
    return (ORIGINAL[track] + delta) * shape


def window_db(t, delta, track):
    # Average the changing amplitude over the same window as the tone meter.
    levels = (10 ** (expected(t + ((i + .5) / 20 - .5) * WINDOW / RATE, delta, track) / 20)
              for i in range(20))
    return 20 * math.log10(sum(levels) / 20)


def matches(readings, t, state, tolerance):
    a, b = (window_db(t, state, track) for track in range(2))
    return all(abs(x - a) <= tolerance and abs(y - b) <= tolerance for x, y in readings)


def check(name, readings, t, state, tolerance):
    if not matches(readings, t, state, tolerance):
        a, b = (window_db(t, state, track) for track in range(2))
        raise ValueError(f"{name} {t:.3f}s: expected 440/980 Hz {a:.3f}/{b:.3f} dB, got {readings}")
    x, y = (sum(pair) / len(readings) for pair in zip(*readings))
    return f"{name} {t:.3f}s: 440 Hz {x:+.3f} dB, 980 Hz {y:+.3f} dB"


def playback(samples, events):
    if [e["name"] for e in events] != list(STATES):
        raise ValueError("Incomplete levels gestures")
    if any(not math.isclose(e["delta"], STATES[e["name"]], abs_tol=1e-6) for e in events):
        raise ValueError("Unexpected drag deltas")
    at = [e["sample"] for e in events]
    if (any(b - a < 7 * WINDOW for a, b in zip(at, at[1:]))
            or any(abs(sample / RATE - t) > .25 for sample, t in zip(at, SCHEDULE))):
        raise ValueError(f"Unexpected levels timing: {at}")
    first = next((i // 2 for i, value in enumerate(samples) if value != 0), None)
    if first is None:
        raise ValueError("No sound in levels.raw")
    origin = first // BLOCK * BLOCK
    end = int(9.45 * RATE)
    channels, reference = stereo(samples, origin, end)
    for i, event in enumerate(events):
        name, start = event["name"], event["sample"]
        stop = at[i + 1] if i + 1 < len(at) else end
        state = STATES[name]
        response = "-"
        if name not in ("start", "commit"):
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
    print(f"PASS continuous stereo levels, skipped {origin} startup frames")


def exported(path):
    data = subprocess.check_output(["ffmpeg", "-v", "error", "-i", str(path), "-map", "0:a:0",
                                    "-ar", str(RATE), "-ac", "2", "-f", "f32le", "pipe:1"], timeout=30)
    samples = array.array("f", data)
    if sys.byteorder != "little":
        samples.byteswap()
    if abs(len(samples) // 2 - 10 * RATE) > WINDOW:
        raise ValueError(f"Expected 10 s, decoded {len(samples) / (2 * RATE):.3f} s")
    channels, reference = stereo(samples, 0, int(9.9 * RATE), check_from=WINDOW)
    # Both traces must return to unity outside their own four anchors.
    for begin in BEGIN:
        for local in (-.1, .05, .125, .25, .375, .5, 1, 2, 3.5, 4.75, 6, 6.5, 6.75, 7, 7.25, 7.4, 7.6):
            t = begin + local
            reading = measure(channels, reference, round(t * RATE) - WINDOW // 2)
            result = check("export", reading, t, STATES["commit"], .65)
            if local in (.25, 3.5, 7):
                print(result)
    attacks, releases = [], []
    for track, begin in enumerate(BEGIN):
        # The final depths also let us reuse the batch test's independent
        # inverse-cubic fit for each track and channel.
        if not math.isclose(ORIGINAL[track] + STATES["commit"], DEPTHS[track]):
            raise ValueError("Unexpected final level for curve fit")
        attacks.append(ramp(channels, reference, track, track, begin, 1, .5))
        releases.append(ramp(channels, reference, track, track, begin + 7.5, -1, 1.))
    for a1, a2 in (attacks, releases):
        offsets = [b - a for a, b in zip(a1, a2)]
        if any(abs(offset - .25) > .05 for offset in offsets):
            raise ValueError(f"Changed inter-track spacing: {offsets}")
        print(f"PASS inter-track offsets {[round(offset, 3) for offset in offsets]} s")
    print("PASS shared level change, opposite curves, relative gain and timing")


if __name__ == "__main__":
    root = Path(sys.argv[1])
    events = json.loads((root / "levels-events.json").read_text(encoding="utf-8"))
    playback(read_pcm(root / "levels.raw"), events)
    exported(root / "levels.mp4")
