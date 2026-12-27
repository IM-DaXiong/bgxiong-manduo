"""Check two selected gain groups moving together, then copied to the other track."""
import array
import json
import math
from pathlib import Path
import subprocess
import sys

from check_gain_keys import BLOCK, RATE, WINDOW, measure, read_pcm, stereo


# A value is the start time of the first dip on that track. The second dip
# follows three seconds later, with its own depth and opposite ramp shapes.
ORIGINAL = (.5, None)
MOVED = (None, .5)
COPIED = (3.5, .5)
STATES = {"start": ORIGINAL, "move": MOVED, "cancel": ORIGINAL, "again": MOVED,
          "commitMove": MOVED, "copy": COPIED, "leave": MOVED, "return": COPIED,
          "commitCopy": COPIED}
SCHEDULE = (.30, .90, 1.35, 1.80, 2.25, 4., 4.40, 4.80, 5.20)
DEPTHS = (-9.4, -5.2)


def expected(t, start):
    if start is None:
        return 0.
    elapsed = t - start
    second = elapsed >= 3.
    local = elapsed - (3. if second else 0.)
    u = max(0., min(2 * local, 1., 2.5 - local))
    return DEPTHS[second] * (u ** 3 if second else 1 - (1 - u) ** 3)


def window_db(t, start):
    # Average the changing amplitude over the same window as the tone meter.
    levels = (10 ** (expected(t + ((i + .5) / 20 - .5) * WINDOW / RATE, start) / 20)
              for i in range(20))
    return 20 * math.log10(sum(levels) / 20)


def matches(readings, t, state, tolerance):
    a, b = (window_db(t, start) for start in state)
    return all(abs(x - a) <= tolerance and abs(y - b) <= tolerance for x, y in readings)


def check(name, readings, t, state, tolerance):
    if not matches(readings, t, state, tolerance):
        a, b = (window_db(t, start) for start in state)
        raise ValueError(f"{name} {t:.3f}s: expected 440/980 Hz {a:.3f}/{b:.3f} dB, got {readings}")
    x, y = (sum(pair) / len(readings) for pair in zip(*readings))
    return f"{name} {t:.3f}s: 440 Hz {x:+.3f} dB, 980 Hz {y:+.3f} dB"


def playback(samples, events):
    if [e["name"] for e in events] != list(STATES):
        raise ValueError("Incomplete batch gestures")
    if any(not math.isclose(e[key], depth, abs_tol=1e-6)
           for e in events for key, depth in zip(("db", "db2"), DEPTHS)):
        raise ValueError("The two dips must retain their distinct depths")
    at = [e["sample"] for e in events]
    if (any(b - a < 7 * WINDOW for a, b in zip(at, at[1:]))
            or any(abs(sample / RATE - t) > .25 for sample, t in zip(at, SCHEDULE))):
        raise ValueError(f"Unexpected batch timing: {at}")
    first = next((i // 2 for i, value in enumerate(samples) if value != 0), None)
    if first is None:
        raise ValueError("No sound in batch.raw")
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
    print(f"PASS continuous stereo batch, skipped {origin} startup frames")


def ramp(channels, reference, track, group, edge, direction, duration):
    # Invert each dip's own cubic and fit time = edge + direction * u * span
    # per stereo channel. Exclude the near-flat ends where AAC noise dominates.
    points = [[], []]
    for step in range(-5, round(duration * 50) + 6):
        t = edge + direction * step / 50
        readings = measure(channels, reference, round(t * RATE) - WINDOW // 2)
        for ch, pair in enumerate(readings):
            ratio = pair[track] / DEPTHS[group]
            if .12 < ratio < .9:
                u = ratio ** (1 / 3) if group else 1 - (1 - ratio) ** (1 / 3)
                points[ch].append((u, t))
    edges, spans = [], []
    for ch, pairs in enumerate(points):
        label = f"A{track+1} channel {ch} at {edge}s"
        if len(pairs) < 5 or pairs[-1][0] - pairs[0][0] < .25:
            raise ValueError(f"{label}: missing ramp")
        u0 = sum(u for u, _ in pairs) / len(pairs)
        t0 = sum(t for _, t in pairs) / len(pairs)
        slope = sum((u - u0) * (t - t0) for u, t in pairs) / sum((u - u0) ** 2 for u, _ in pairs)
        outer, span = t0 - u0 * slope, direction * slope
        if abs(outer - edge) > .05 or abs(span - duration) > .10:
            raise ValueError(f"{label}: expected {duration}s ramp, got {outer:.3f}s/{span:.3f}s")
        edges.append(outer)
        spans.append(round(span, 3))
    print(f"PASS A{track+1} ramp at {edge:.2f}s, measured {spans} s")
    return edges


def exported(path):
    data = subprocess.check_output(["ffmpeg", "-v", "error", "-i", str(path), "-map", "0:a:0",
                                    "-ar", str(RATE), "-ac", "2", "-f", "f32le", "pipe:1"], timeout=30)
    samples = array.array("f", data)
    if sys.byteorder != "little":
        samples.byteswap()
    if abs(len(samples) // 2 - 10 * RATE) > WINDOW:
        raise ValueError(f"Expected 10 s, decoded {len(samples) / (2 * RATE):.3f} s")
    channels, reference = stereo(samples, 0, int(9.9 * RATE), check_from=WINDOW)
    # The central dips coincide in time but must retain opposite curvatures.
    for begin in (.5, 3.5, 6.5):
        for local in (-.1, .05, .125, .25, .375, .5, 1, 1.5, 1.75, 2, 2.25, 2.4, 2.6):
            t = begin + local
            reading = measure(channels, reference, round(t * RATE) - WINDOW // 2)
            result = check("export", reading, t, COPIED, .65)
            if local in (.25, 1, 2):
                print(result)
    for track, start in enumerate(COPIED):
        ends = []
        for group, begin in enumerate((start, start + 3)):
            attack = ramp(channels, reference, track, group, begin, 1, .5)
            release = ramp(channels, reference, track, group, begin + 2.5, -1, 1.)
            if group:
                gaps = [a - b for a, b in zip(attack, ends)]
                if any(abs(gap - .5) > .08 for gap in gaps):
                    raise ValueError(f"A{track+1}: changed inter-group gap {gaps}")
                print(f"PASS A{track+1} gap {[round(gap, 3) for gap in gaps]} s")
            ends = release
    print("PASS moved and copied pairs, opposite curves, independent depths and spacing")


if __name__ == "__main__":
    root = Path(sys.argv[1])
    events = json.loads((root / "batch-events.json").read_text(encoding="utf-8"))
    playback(read_pcm(root / "batch.raw"), events)
    exported(root / "batch.mp4")
