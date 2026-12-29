"""Exercise real project inputs on a separate Windows desktop. The fixture consists of four user-supplied media files."""

import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

cli = Path(sys.argv[1]).resolve()
root = Path(sys.argv[2]).resolve()
os.environ.update(
    MANDUO_TEST_ROOT=str(root),
    SDL_AUDIODRIVER="dummy",
    MLT_REPOSITORY=str(cli.parent / "lib/mlt"),
    MLT_DATA=str(cli.parent / "share/mlt-7"),
)


def desktop(flag="--self-test-real-cut"):
    import uuid

    import win32con
    import win32event
    import win32process
    import win32service

    name = "Cut4" + uuid.uuid4().hex
    # Keep the desktop alive until its child process exits.
    _desktop = win32service.CreateDesktop(name, 0, win32con.GENERIC_ALL, None)
    startup = win32process.STARTUPINFO()
    startup.lpDesktop = "winsta0\\" + name
    app = cli.parent / "manduo-app.exe"
    for n in ["local", "roaming"]:
        (root / n).mkdir(exist_ok=True)
    env = dict(
        os.environ,
        QT_QPA_PLATFORM="windows",
        QT_QUICK_BACKEND="software",
        LOCALAPPDATA=str(root / "local"),
        APPDATA=str(root / "roaming"),
        MANDUO_REPO=str(Path(__file__).resolve().parents[2]),
        QT_PLUGIN_PATH=str(cli.parent),
        QML_IMPORT_PATH=str(cli.parent / "qml"),
    )
    args = [
        app,
        flag,
        "--self-test-gestures",
        "--self-test-panels",
        "--self-test-layout",
        root,
        root / "原件" / "咖啡原片.mp4",
    ]
    handle, _thread, pid, _ = win32process.CreateProcess(
        str(app),
        subprocess.list2cmdline(args),
        None,
        None,
        False,
        win32con.CREATE_NO_WINDOW | win32con.CREATE_UNICODE_ENVIRONMENT,
        env,
        str(cli.parent),
        startup,
    )
    if win32event.WaitForSingleObject(handle, 300000) != win32con.WAIT_OBJECT_0:
        raise TimeoutError(pid)
    code = win32process.GetExitCodeProcess(handle)
    print("desktop", code, flush=True)
    assert code == 0, code


def verify():
    import numpy as np
    from scipy.signal import correlate

    def raw(file, *args):
        return subprocess.check_output(
            ["ffmpeg", "-v", "error", "-xerror", "-i", file, *args, "-"]
        )

    def audio(file):
        return np.frombuffer(
            raw(file, "-vn", "-ar", "48000", "-ac", "1", "-f", "f32le"), "<f4"
        ).astype(float)

    def frames(file):
        return (
            np.frombuffer(
                raw(
                    file,
                    "-an",
                    "-vf",
                    "scale=180:320",
                    "-pix_fmt",
                    "gray",
                    "-f",
                    "rawvideo",
                ),
                "uint8",
            )
            .reshape(-1, 320, 180)
            .astype(float)
        )

    dest = root / "杯中清晨.mp4"
    meta = json.loads(
        subprocess.check_output(
            ["ffprobe", "-v", "error", "-show_streams", "-of", "json", dest]
        )
    )
    v, a = meta["streams"]
    assert (
        v["width"],
        v["height"],
        v["avg_frame_rate"],
        v["codec_name"],
        a["codec_name"],
        a["channels"],
    ) == (1080, 1920, "25/1", "h264", "aac", 2)
    assert (
        abs(float(a["duration"]) - 16) < 0.04
        and 12_000_000 < int(v["bit_rate"]) < 20_000_000
    )
    folder = root / "原件"
    src = frames(folder / "咖啡原片.mp4")
    out = frames(dest)
    assert len(out) == 400

    def mae(a, b):
        return np.mean(np.abs(a - b), axis=(1, 2))

    original = np.concatenate((src[:85], src[230:395], src[415:565]))
    errors = mae(out[:, :238], original[:, :238])
    pure = np.full(400, True)
    for begin, end, at in ((75, 85, 230), (238, 250, 415)):
        pure[begin:end] = False
        lo, hi = begin, end
        left = original[lo:hi, :238]
        right = src[at - (end - begin) : at, :238]
        diff = right - left
        alpha = np.sum((out[lo:hi, :238] - left) * diff, axis=(1, 2)) / np.sum(
            diff * diff, axis=(1, 2)
        )
        print("dissolve", begin, end, alpha.round(3))
        assert (
            np.min(np.diff(alpha)) > 0.025
            and -0.02 < alpha[0] < 0.2
            and 0.8 < alpha[-1] < 1.03
        )
        original[lo:hi] += alpha[:, None, None] * (
            src[at - (end - begin) : at] - original[lo:hi]
        )
    print(
        "picture",
        len(out),
        "unchanged max MAE",
        errors[pure].max(),
        "kbps",
        int(v["bit_rate"]) // 1000,
    )
    assert errors[pure].max() < 5
    subtitles = mae(out[:, 244:], original[:, 244:])
    active = np.r_[12:74, 177:239]
    assert np.array_equal(np.flatnonzero(subtitles > 9), active)
    srt = (root / "杯中清晨.srt").read_text(encoding="utf-8-sig").strip().splitlines()
    assert srt == [
        "1",
        "00:00:00,480 --> 00:00:02,960",
        "把清晨，留给一杯咖啡",
        "",
        "2",
        "00:00:07,080 --> 00:00:09,560",
        "慢一点，让香气再停留一会儿",
    ]
    print("subtitle frames", len(active), "SRT matches")
    d = audio(dest)
    n = 1920
    assert len(d) >= n * 400 and np.max(np.abs(d)) < 1
    for name, at, gain in [("甲", 12, 8), ("乙", 177, -2)]:
        speech = audio(folder / ("旁白" + name + ".wav"))
        window = d[(at - 1) * n : (at + 63) * n]
        cross = correlate(window, speech, "valid")
        delay = np.argmax(cross) - n
        level = 20 * np.log10(cross.max() / np.dot(speech, speech))
        print(name, "offset samples", delay, "gain", round(level, 2))
        assert abs(delay) < n // 4 and abs(level - gain) < 1
    music = audio(folder / "清晨吉他.wav")
    for begin, end, gain in [
        (13, 27, -11),
        (50, 66, -11),
        (94, 126, -3),
        (269, 335, -3),
    ]:
        sl = slice(n * begin, n * end)
        db = 20 * np.log10(np.dot(music[sl], d[sl]) / np.dot(music[sl], music[sl]))
        print("music", begin, end, round(db, 2))
        assert abs(db - gain) < 2
    assert np.std(d[(400 - 1) * n : 400 * n]) < np.std(d[350 * n : 360 * n]) * 0.2
    print("PASS real media video, captions, two voices, ducking and fade")


if __name__ == "__main__":
    if sys.argv[3] == "verify":
        verify()
        sys.exit(0)

    source = Path(sys.argv[3]).resolve()
    root.mkdir(parents=True)
    target = root / "原件"
    target.mkdir()
    for name in ("咖啡原片.mp4", "旁白甲.wav", "旁白乙.wav", "清晨吉他.wav"):
        shutil.copyfile(source / name, target / name)
    desktop()
