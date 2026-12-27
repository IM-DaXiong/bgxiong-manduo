"""Check the real-time mix and export when changing independent gain ramp shapes."""
import array
import json
import math
from pathlib import Path
import subprocess
import sys

from check_gain_keys import BLOCK, RATE, WINDOW, check, measure, read_pcm, stereo


def expected(t, name, db):
    if t < 1 or t >= 8:
        return 0.
    if t < 4:
        u = (t - 1) / 3
        # Dragging the first handle changes the incoming ramp. Esc restores it.
        return db * (u * u * (3 - 2 * u) if name in ("start", "cancel") else 1 - (1 - u) ** 3)
    if t < 6:
        return db
    u = (t - 6) / 2
    rise = u ** 3 if name in ("exit", "commitOut") else u * u * (3 - 2 * u)
    return db * (1 - rise)


def playback(samples, events):
    names = ["start", "enter", "cancel", "again", "commitIn", "exit", "commitOut"]
    if [event["name"] for event in events] != names:
        raise ValueError("Incomplete shape gestures")
    if any(not math.isclose(event["db"], -9.4, abs_tol=1e-6) for event in events):
        raise ValueError("Changing the curve must preserve the -9.4 dB plateau")
    at = [event["sample"] for event in events]
    schedule = (1.55, 2, 2.45, 2.9, 6.9, 7.35)
    if (not 0 <= at[0] < RATE or any(b - a < 7 * WINDOW for a, b in zip(at, at[1:]))
            or any(abs(sample / RATE - t) > .25 for sample, t in zip(at[1:], schedule))):
        raise ValueError(f"Unexpected shape gesture timing: {at}")
    first = next((i // 2 for i, value in enumerate(samples) if value != 0), None)
    if first is None:
        raise ValueError("No sound in shapes.raw")
    origin = first // BLOCK * BLOCK
    end = int(9.15 * RATE)
    channels, reference = stereo(samples, origin, end)
    for i, event in enumerate(events):
        name, db, sample = event["name"], event["db"], event["sample"]
        stop = at[i + 1] if i + 1 < len(at) else end
        response = "-"
        start = sample
        if name in ("enter", "cancel", "again", "exit"):
            # Both channels must follow the new shape before the next pointer
            # event, while the 980 Hz track remains at its initial level.
            for ms in range(50, 180, 5):
                offset = sample + ms * RATE // 1000 - WINDOW
                t = (offset + WINDOW / 2) / RATE
                target = expected(t, name, db)
                reading = measure(channels, reference, offset)
                if all(abs(gain - target) <= .5 and abs(other) <= .2 for gain, other in reading):
                    response = f"{ms} ms"
                    break
            else:
                raise ValueError(f"{name}: no independent shape response within 180 ms")
            start += 4 * WINDOW
        # A release changes persistence only. Check from its first sample.
        for offset in range(start, stop - WINDOW + 1, WINDOW):
            t = (offset + WINDOW / 2) / RATE
            result = check(f"{name} {t:.3f}s", measure(channels, reference, offset),
                           expected(t, name, db), .3, .2)
            if offset == start:
                print(result, "response", response)
    print(f"PASS continuous stereo shapes, skipped {origin} startup frames")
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
    readings = {}
    for t in (.5, .95, 1.3, 1.75, 2.5, 3.25, 4, 5, 6, 6.5, 7, 7.5, 7.8, 8.05, 9):
        reading = measure(channels, reference, round(t * RATE) - WINDOW // 2)
        print(check(f"export {t:.2f}s", reading, expected(t, "commitOut", db), .65, .5))
        readings[t] = [gain for gain, _ in reading]
    # Compare progress against the measured depth. At half of each ramp,
    # the incoming drop should be 87.5% complete and the recovery only 12.5%.
    for ch, depth in enumerate(readings[5]):
        drop = readings[2.5][ch] / depth
        rise = 1 - readings[7][ch] / depth
        if drop < .75 or rise > .25:
            raise ValueError(f"Channel {ch}: expected a fast drop and slow recovery, got {drop:.1%}/{rise:.1%}")
        print(f"PASS channel {ch} halfway progress: drop {drop:.1%}, recovery {rise:.1%}")


if __name__ == "__main__":
    root = Path(sys.argv[1])
    events = json.loads((root / "shape-events.json").read_text(encoding="utf-8"))
    exported(root / "shapes.mp4", playback(read_pcm(root / "shapes.raw"), events))
