"""Drive the actual timeline ruler and playback clock in isolated Qt projects.

Run with the editor's Qt + MLT environment and ffmpeg/ffprobe on PATH.
Usage: python test_scrub_cadence.py APP SCRATCH [--fixtures P0_MEDIA_DIR]
Use the same scratch directory to compare builds with identical encoded inputs.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def prepare(root, media, widths, playback):
    root.mkdir(parents=True, exist_ok=True)
    names = ("p0_1080p24_longgop.mp4", "p0_1080p24_source_b.mp4")
    for name in names if playback else ():
        path = root / name
        if not path.exists():
            shutil.copyfile(media / name, path)
        if path.read_bytes() != (media / name).read_bytes():
            raise ValueError(f"Cached playback fixture differs from {media / name}")
    bars = b"".join(
        b"".join(bytes([225 if n & (1 << bit) else 16]) * 80 for bit in range(8)) * 32
        for n in range(120)
    )
    for width in widths:
        path = root / f"scrub-{width}.mp4"
        if not path.exists():
            # A thin strip identifies the decoded frame. The rest of the image moves.
            subprocess.run([
                "ffmpeg", "-v", "error", "-n", "-f", "lavfi", "-i",
                "testsrc2=size=640x360:rate=24:duration=5", "-f", "rawvideo",
                "-pix_fmt", "gray", "-s", "640x32", "-r", "24", "-i", "pipe:0",
                "-filter_complex", f"[0][1]overlay=x=0:y=164,scale={width}:-2:flags=neighbor",
                "-pix_fmt", "yuv420p", "-c:v", "libx264", "-preset", "veryfast",
                "-g", "120", "-sc_threshold", "0", "-bf", "3", "-threads", "4", path,
            ], input=bars, check=True, timeout=90)
        probe = json.loads(subprocess.check_output([
            "ffprobe", "-v", "error", "-select_streams", "v", "-show_entries",
            "stream=width,height,avg_frame_rate:frame=pict_type", "-of", "json", path,
        ], timeout=60))
        stream, = probe["streams"]
        types = [f["pict_type"] for f in probe["frames"]]
        assert (stream["width"], stream["height"], stream["avg_frame_rate"]) == (width, width * 9 // 16, "24/1")
        assert len(types) == 120 and types.count("I") == 1 and types.count("B") > 0
        print("source", path.name, hashlib.sha256(path.read_bytes()).hexdigest(), flush=True)


def run(app, root, mode, args):
    root.mkdir(parents=True, exist_ok=False)
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen", QT_QUICK_BACKEND="software",
               MANDUO_TEST_ROOT=str(root), SDL_AUDIODRIVER="disk",
               SDL_DISKAUDIOFILE=str(root / "play.raw"), QT_LOGGING_TO_CONSOLE="1")
    flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
    with (root / "editor.log").open("wb") as stream:
        p = subprocess.run([app, f"--self-test-{mode}-cadence", *args], cwd=app.parent,
                           stdout=stream, stderr=subprocess.STDOUT, env=env,
                           creationflags=flags, timeout=120)
    log = (root / "editor.log").read_text("utf-8", errors="replace")
    prefix = "scrub width=" if mode == "scrub" else "cadence frames="
    lines = [line for line in log.splitlines() if line.startswith(prefix)]
    print(root.name, p.returncode, lines[-1] if lines else log[-850:], flush=True)
    assert not p.returncode and len(lines) == 1 and "qml-warning:" not in log, root / "editor.log"
    values = dict(item.split("=") for item in lines[0].split()[1:])
    if mode == "scrub":
        assert int(values["width"]) == int(args[0]) and values["events"] == "258"
        assert int(values["forward"]) and int(values["backward"]) and int(values["submitted"])
        assert values["wrong"] == values["late"] == "0"
        assert int(values["advanced"]) >= 6
        assert float(values["playingPress"]) >= 0 and float(values["playingRelease"]) >= 0
    else:
        assert values["last"] == "191" and values["samples"] == "384000"
        assert int(values["submitted"]) > 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("app", type=Path)
    parser.add_argument("root", type=Path)
    parser.add_argument("--fixtures", type=Path, default=Path(__file__).resolve().parents[1] / "fixtures/media")
    parser.add_argument("--prepare", action="store_true")
    parser.add_argument("--only", choices=["hd", "4k", "play"])
    opt = parser.parse_args()
    root = opt.root.resolve()
    media = root / "media"
    widths = {None: [1920, 3840], "hd": [1920], "4k": [3840], "play": []}[opt.only]
    playback = opt.only in (None, "play")
    prepare(media, opt.fixtures, widths, playback)
    if not opt.prepare:
        app = opt.app.resolve(strict=True)
        out = Path(tempfile.mkdtemp(prefix="cadence-", dir=root))
        print("output", out, "app", hashlib.sha256(app.read_bytes()).hexdigest(), flush=True)
        for w in widths:
            run(app, out / str(w), "scrub", [str(w), media / f"scrub-{w}.mp4"])
        if playback:
            run(app, out / "play", "playback",
                [media / "p0_1080p24_longgop.mp4", media / "p0_1080p24_source_b.mp4"])
