"""4K50 visible Qt window acceptance on a disposable copy of a real Manduo project.

Run with a staged runtime on an unlocked desktop with an audio device:
python tests/acceptance/test_real_cadence.py APP NEW_DIRECTORY --project PROJECT
Use --report-only to re-read a recorded run. No synthetic playback clock.
"""
import argparse
from collections import namedtuple
import hashlib
import json
import math
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys

CASES = ("camera", "timeline", "movie")

Event = namedtuple("Event", "us key program frame detail")


def digest(path):
    with path.open("rb") as handle:
        return hashlib.file_digest(handle, "sha256").hexdigest()


def first(rows, key):
    return next(row for row in rows if row.key == key)


def timing(values):
    values = sorted(values)
    if not values:
        return {}
    return {label: round(values[math.ceil(len(values)*p)-1]/1000, 3)
            for label, p in (("p50", .5), ("p95", .95), ("max", 1.0))}


def changed(rows):
    last = None
    for row in rows:
        if row.frame != last:
            yield row
            last = row.frame


def gaps(rows):
    return timing(b.us-a.us for a, b in zip(rows, rows[1:])) if len(rows) > 1 else {}


def inspect(rows, expected, target):
    program = rows[0].program
    run = rows[0].frame
    if program != int(run == 1):
        raise ValueError("unexpected monitor")
    stream = [r for r in rows if r.program == program]
    press = first(stream, "press")
    reverse = first(stream, "reverse")
    release = first(stream, "release")
    play = first(stream, "play")
    segment = stream[stream.index(play):]
    start, stop, tail = (first(segment, key) for key in ("start", "stop", "tail"))
    if not play.us <= start.us < stop.us <= tail.us < press.us < reverse.us < release.us:
        raise ValueError("incomplete or out-of-order run")
    duration = (stop.us - start.us) / 1e6
    playing = [r for r in stream if start.us <= r.us < stop.us]
    swaps = list(changed(r for r in playing if r.key == "swap"))
    frames = [r.frame for r in swaps]
    motion = next((r.us-play.us for r in swaps if r.frame > start.frame), None)
    valid = len({f for f in frames if 0 <= f < expected})
    active_gaps = gaps(swaps)
    returned = first(segment, "returned")
    checks = {
        "motionStartup": motion is not None and 0 <= motion <= 200000,
        "motionWithin100ms": motion is not None and 0 <= motion <= 100000,
        "responsive": play.us <= returned.us <= play.us + 100000,
        "actual50": play.frame == expected and start.frame == 0 and abs(duration * 50 / expected - 1) <= .02,
        "coverage": valid >= .98 * expected,
        "ordered": frames == sorted(set(frames)) and len(frames) == valid,
        "p95": active_gaps.get("p95", math.inf) <= 40,
        "maximum": active_gaps.get("max", math.inf) <= 80,
        "audio": tail.detail == stop.detail == expected * 960,
        "tail": tail.frame == stop.frame == expected-1 and any(
            r.key == "swap" and stop.us <= r.us <= tail.us and r.frame == expected-1
            and r.detail == 3840 for r in stream),
    }
    playback = dict(frames=valid, expected=expected, seconds=round(duration, 4), fps=round(valid/duration, 3),
                    missing=sorted(set(range(expected))-set(frames)), audioSamples=tail.detail,
                    intervalMs=active_gaps, clockGapMs=gaps([r for r in playing if r.key == "clock"]),
                    fetchGapMs=gaps([r for r in playing if r.key == "fetch"]),
                    requestMs=(returned.us-play.us)/1000,
                    playSetupMs=(start.us-play.us)/1000,
                    firstMotionMs=motion/1000 if motion is not None else None,
                    firstSwapMs=(swaps[0].us-play.us)/1000 if swaps else None,
                    lastToStopMs=(stop.us-swaps[-1].us)/1000 if swaps else None,
                    restoreMs=(tail.us-stop.us)/1000)
    commands = [r for r in stream if r.key in ("press", "move", "release")]
    callbacks = [r for r in stream if r.key == "dispatch"]
    checks["mouse"] = (len(callbacks) == len(commands) == 90 and release.frame == target
                       and all(a.frame == b.frame for a, b in zip(commands, callbacks)))
    drag = dict(callbackMs=timing(b.us-a.us for a, b in zip(commands, callbacks)),
                dispatchGapMs=gaps(commands), target=target)
    for name, begin, end, sign in (("forward", press, reverse, 1), ("reverse", reverse, release, -1)):
        images = list(changed(r for r in stream if r.key == "swap" and begin.us <= r.us < end.us))
        # An earlier submission already in flight at reversal may still swap.
        # Reject any movement against the active direction within either leg.
        wrong = sum((b.frame-a.frame)*sign < 0 for a, b in zip(images, images[1:]))
        first_ms = (images[0].us-begin.us)/1000 if images else None
        drag[name] = dict(updates=len(images), wrongDirection=wrong, firstMs=first_ms, gapMs=gaps(images))
        checks[name] = (len(images) >= .8 * (65 if sign == 1 else 24)
                        and gaps(images).get("max", math.inf) <= 80 and wrong == 0 and first_ms <= 100
                        and all(0 <= r.frame < expected for r in images))
    boundaries = [release, *[r for r in stream if r.key == "step"], first(stream, "end")]
    checks["steps"] = [r.frame for r in boundaries] == [target, target-1, target, target]
    drag["landings"] = []
    for index, (begin, end) in enumerate(zip(boundaries, boundaries[1:])):
        images = [r for r in stream if r.key == "swap" and begin.us <= r.us < end.us]
        matches = [r for r in images if r.frame == begin.frame]
        full = [r for r in matches if r.detail == 3840]
        stale = [r for r in images if matches and r.us > matches[0].us and r.frame != begin.frame]
        degraded = [r for r in matches if full and r.us > full[0].us and r.detail != 3840]
        first_ms = (matches[0].us-begin.us)/1000 if matches else None
        full_ms = (full[0].us-begin.us)/1000 if full else None
        drag["landings"].append(dict(frame=begin.frame, firstMs=first_ms, fullMs=full_ms,
                                     stale=len(stale), degraded=len(degraded)))
        checks[f"landing{index}"] = bool(full) and not stale and not degraded
        if index == 0:
            # The final movement may already have presented this exact frame before release.
            prior = [r for r in stream if r.key == "swap" and commands[-2].us <= r.us < begin.us]
            already = bool(prior) and prior[-1].frame == target
            drag["readyAtRelease"] = already
            checks["releasePreview"] = already or (first_ms is not None and first_ms <= 100)
            if run == 2:
                checks["longGopImproved"] = full_ms is not None and full_ms < 890
    return dict(playback=playback, drag=drag, checks=checks, passed=all(checks.values()))


Measure = namedtuple("Measure", "us kind sample available duration value extra")


def audio_report(log, rows, expected):
    # A short block is normal after the last sample of the requested range.
    # Count any missing samples *before* that boundary, including at startup.
    begin = first(rows, "play").us
    start = first(rows, "start").us
    end = first(rows[rows.index(first(rows, "play")):], "stop").us
    groups = {k: [r for r in log if r.kind == k and begin <= r.us <= end]
              for k in ("callback", "mix", "write", "wake")}
    callbacks = [c for c in groups["callback"] if c.sample < expected]
    mixes = [m for m in groups["mix"] if m.us >= start]
    writes = [w for w in groups["write"] if w.us >= start]
    consumed = 0
    missing = 0
    failures = []
    for c in callbacks:
        if c.sample != consumed or c.extra != min(c.available, c.value) or c.value <= 0:
            raise ValueError("invalid callback sample accounting")
        consumed += c.extra
        short = min(expected-c.sample, c.value) - c.extra
        if short > 0:
            missing += short
            failures.append(dict(us=c.us, sample=consumed, short=short))
    first_block = next((c.us-begin for c in callbacks if c.extra > 0), None)
    return dict(firstBlockMs=first_block/1000 if first_block is not None else None,
                callbacks=len(callbacks), consumed=consumed, shortSamples=missing,
                deficits=failures, periodMs=gaps(callbacks),
                callbackWorkMs=timing(c.duration for c in callbacks),
                mixMs=timing(m.duration for m in mixes),
                getFrameMs=timing(m.value for m in mixes),
                getAudioMs=timing(m.extra for m in mixes),
                closeMs=timing(m.duration-m.value-m.extra for m in mixes),
                longestWaitMs=timing(w.duration for w in writes),
                delayedWakeMs=timing(w.duration for w in groups["wake"] if w.us >= start))


def report(root, targets):
    metrics = []
    for line in (root/"audio.tsv").read_text().splitlines()[1:]:
        us, key, *values = line.split("\t")
        metrics.append(Measure(int(us), key, *map(int, values)))
    rows = []
    for line in (root/"events.tsv").read_text().splitlines():
        usec, key, p, frame, detail = line.split("\t")
        rows.append(Event(int(usec), key, int(p), int(frame), int(detail)))
    if not any(r.key == "screen" for r in rows):
        print("incomplete startup", rows[-4:])
        return False
    screen = first(rows, "screen")
    inputs = json.loads((root/"inputs.json").read_bytes())
    if list(targets) != inputs["targets"]:
        raise ValueError("report targets must match the recorded run")
    data = dict(refreshHz=screen.frame/1000, revision=screen.detail, appSha256=inputs["sha256"], cases={})
    probes = [m for m in metrics if m.kind == "pausedOpen"]
    data["outputChecks"] = [dict(us=p.us, openMs=p.duration/1000, paused=bool(p.value),
                                 queuedBytes=p.extra) for p in probes]
    marks = [i for i, r in enumerate(rows) if r.key == "case"] + [len(rows)]
    cold = inputs.get("cold")
    expected_cases = [cold] if cold else list(CASES)
    for index, (a, b) in enumerate(zip(marks, marks[1:])):
        n = CASES.index(cold) if cold else index
        part = rows[a:b]
        name = CASES[n]
        if part[0].frame != n or not any(r.key == "end" for r in part):
            print(name, "incomplete", part[-4:])
            break
        section = inspect(part, (336, 712, 712)[n], targets[n])
        expected = section["playback"]["expected"] * 960
        audio = section["device"] = audio_report(metrics, part, expected)
        play = first(part, "play").us
        stop = first(part[part.index(first(part, "play")):], "stop").us
        for kind in ("audioInit", "audioOpen", "deviceOpen"):
            audio[kind+"Ms"] = next((m.duration/1000 for m in metrics
                                    if m.kind == kind and play <= m.us < stop), None)
        # Include project opening before the first case, plus the final
        # cancelled request after the last stop. No pre-roll may consume PCM.
        lo = part[0].us if index else -math.inf
        hi = rows[b].us if b < len(rows) else math.inf
        section["checks"]["idleSilent"] = not any(
            m.kind == "callback" and lo <= m.us < hi and not play <= m.us < stop for m in metrics)
        if index == 0:
            section["checks"]["pausedProbe"] = (len(probes) <= 1 and
                all(p.value == 1 and p.extra == 0 and p.us < play for p in probes))
        section["checks"]["audioStartup"] = (audio["firstBlockMs"] is not None and
                                              0 <= audio["firstBlockMs"] <= 200)
        section["checks"]["supply"] = audio["shortSamples"] == 0 and audio["consumed"] == expected
        if cold:
            opened = first(rows, "open")
            swaps = list(changed(r for r in rows if r.program == int(n == 1)
                                 and r.key == "swap" and opened.us <= r.us < stop))
            section["checks"]["cold"] = (opened.frame == n and len(swaps) >= 2
                and play <= swaps[0].us <= swaps[1].us <= play + 100000
                and [r.frame for r in swaps[:2]] == [0, 1])
            section["cold"] = dict(openMs=(part[0].us-opened.us)/1000,
                                   selectMs=(play-part[0].us)/1000,
                                   first=[(r.frame, (r.us-play)/1000, r.detail) for r in swaps[:2]])
        section["passed"] = all(section["checks"].values())
        data["cases"][name] = section
        print(name, json.dumps(section, ensure_ascii=False), flush=True)
    data["passed"] = list(data["cases"]) == expected_cases and all(v["passed"] for v in data["cases"].values())
    (root/"report.json").write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
    return data["passed"]


def inventory(project, camera, movie):
    db = project/"project.manduo"
    if any(Path(str(db)+ext).exists() for ext in ("-wal", "-journal")):
        raise ValueError("use a closed project copy")
    files = [db, project/"manifest.json"]
    with sqlite3.connect(db.as_uri()+"?mode=ro&immutable=1", uri=True) as con:
        media = {}
        for key, local, external in con.execute(
                "SELECT asset_version_id,relative_path,original_path FROM asset_version "
                "JOIN media_object USING(media_object_id)"):
            media[key] = project/local if local else Path(external)
        if camera not in media or movie not in media:
            raise ValueError("camera or movie missing from project")
        files.extend(media.values())
    return {str(f): digest(f) for f in files}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("root", type=Path)
    parser.add_argument("--project", type=Path)
    parser.add_argument("--camera", default="imp-9045ce06-b169-4e47-98f1-2f3795d15f11")
    parser.add_argument("--movie", default="imp-8fd7a7cd-4a46-4788-9770-d7937e4a5b1a")
    parser.add_argument("--targets", type=int, nargs=3, default=[267, 602, 604])
    parser.add_argument("--cold", choices=CASES, help="one fresh process, play before first picture")
    parser.add_argument("--report-only", action="store_true")
    args = parser.parse_args()
    app, root = args.app.resolve(), args.root.resolve()
    if args.report_only:
        return 0 if report(root, args.targets) else 1
    if not app.is_file() or not args.project:
        parser.error("provide a staged app and --project directory")
    project = args.project.resolve()
    if root.is_relative_to(project):
        parser.error("use a separate scratch path")
    root.mkdir(parents=True, exist_ok=False)
    before = inventory(project, args.camera, args.movie)
    stage = root/"project"
    stage.mkdir()
    for item in ("project.manduo", "manifest.json"):
        shutil.copyfile(project/item, stage/item)
    shutil.copytree(project/"media", stage/"media")
    (root/"inputs.json").write_text(json.dumps(
        dict(app=str(app), sha256=digest(app), project=before, targets=args.targets, cold=args.cold),
        ensure_ascii=False, indent=2), encoding="utf-8")
    env = dict(os.environ, MANDUO_TEST_ROOT=str(root), QT_LOGGING_TO_CONSOLE="1")
    for key in ("QT_QPA_PLATFORM", "QT_QUICK_BACKEND", "QSG_RHI_BACKEND", "SDL_AUDIODRIVER",
                "SDL_DISKAUDIOFILE"):
        env.pop(key, None)
    env.pop("MANDUO_TEST_COLD_MONITOR", None)
    if args.cold:
        env["MANDUO_TEST_COLD_MONITOR"] = str(CASES.index(args.cold))
    cmd = [app, "--self-test-real-cadence", stage, args.camera, args.movie, *map(str, args.targets)]
    with (root/"window.log").open("wb") as log:
        rc = subprocess.run(cmd, cwd=app.parent, env=env, stdout=log, stderr=subprocess.STDOUT,
                            timeout=210, check=False).returncode
    print("window", rc, "logs", root, flush=True)
    if inventory(project, args.camera, args.movie) != before:
        raise RuntimeError("input changed during acceptance")
    if rc and not (root/"audio.tsv").is_file():
        return rc  # Early exit: keep the original window failure and partial trace.
    passed = (root/"events.tsv").is_file() and report(root, args.targets)
    return rc or int(not passed)


if __name__ == "__main__":
    sys.exit(main())
