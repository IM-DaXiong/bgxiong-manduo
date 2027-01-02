"""Cross-check native sample cuts against the sibling DaVinci plugin's real helper.

Windows MSVC Developer PowerShell, vcpkg FFmpeg, Node and ffmpeg on PATH:
python tests/acceptance/test_silence.py
All generated media and compiler outputs are kept in the temporary directory.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
REF = r"""
const helper = require('./lib/audio_helper');
const [file, track, db, head, tail, minimum, frames, num, den] = process.argv.slice(1);
const ms = n => Math.round(n * den / num * 1000);
(async () => {
const meta = await helper.call('probe', {resourceId:'fixture', sourcePath:file});
// Windows Media Foundation may enumerate the MOV streams in a different
// order than the container. This fixture has one mono and one stereo track.
const ordinal = meta.audioStreams.length === 1 ? 0
  : meta.audioStreams.find(s=>s.channels === +track).audioOrdinal;
const list = await helper.analyze({id:'fixture', mediaPath:file, nativeFps:{num:+num,den:+den}, durationFrames:+frames},
               {noiseThresholdDb:+db, headPadMs:ms(head), tailPadMs:ms(tail), minSilenceMs:ms(minimum)},
               ordinal);
console.log(JSON.stringify([ordinal+1, list.map(c=>[c.sourceInFrame,c.sourceOutFrameExclusive])]));
})().catch(e=>{console.error(e);process.exitCode=1;});
"""


def run(base, plugin, ff, exe):
    if not exe:
        exe = base / "SilenceProbe.exe"
        subprocess.run(["cl.exe", "/nologo", "/std:c++20", "/EHsc", "/O2", "/utf-8",
                        "/DMANDUO_MEDIA_PROBE", f"/I{ROOT / 'src'}", f"/I{ff / 'include'}",
                        Path(__file__).with_name("SilenceProbe.cpp").resolve(),
                        ROOT / "src/media/AudioEnvelope.cpp", ROOT / "src/media/MediaProbe.cpp",
                        ROOT / "src/domain/SpeedMap.cpp", "/link", f"/LIBPATH:{ff / 'lib'}",
                        "avcodec.lib", "avformat.lib", "avutil.lib", "swresample.lib"], cwd=base, check=True)
    env = dict(os.environ, PATH=str(ff / "bin") + os.pathsep + os.environ["PATH"])

    def fixture(*args):
        subprocess.run(["ffmpeg", "-v", "error", *args], cwd=base, check=True, timeout=30)

    def detect(name, knobs, start=0, length=200, trim=0, speed=100, failure=None, rate=(25, 1)):
        args = [*rate, start, length, trim, speed, *knobs]
        r = subprocess.run([exe, name, *map(str, args)], cwd=base, env=env, text=True,
                           encoding="utf-8", capture_output=True, timeout=15)
        if failure:
            assert r.returncode == 1 and failure in r.stderr, (name, r.returncode, r.stderr)
            return
        assert r.returncode == 0, (name, r.returncode, r.stderr)
        return [list(map(int, line.split())) for line in r.stdout.splitlines()]

    def compare(name, knobs, rate=(25, 1), length=200):
        args = [*knobs, length, *rate]
        ref_track, kept = json.loads(subprocess.check_output(["node", "-e", REF, base / name, *map(str, args)],
                                                  cwd=plugin, timeout=30))
        if not kept:
            detect(name, knobs, failure="没有可保留", rate=rate, length=length)
        else:
            expected = [[a, b] for (_, a), (b, _) in zip([[0, 0], *kept], [*kept, [length, length]]) if a < b]
            actual = detect(name, knobs, rate=rate, length=length)
            assert actual == expected, (name, knobs, expected, actual)
        print(name, knobs, "helper track", ref_track, "matched", kept)

    reference = (1, -25, 1, 2, 3)
    defaults = (1, -40, 3, 5, 12)
    # Original 8-second MOV fixture specified in docs/20261214-audio/native.md.
    windows = r"(between(t\,0.5\,2)+between(t\,3\,4.5)+between(t\,6\,7))"
    tones = "0.5*sin(2*PI*440*t)*" + windows
    video = ["-f", "lavfi", "-i", "color=c=blue:s=128x72:r=25:d=8"]
    fixture(*video, "-f", "lavfi", "-i", "aevalsrc=" + tones + ":s=48000:d=8",
            "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "pcm_s16le", "three.mov")
    subprocess.run(["node", "scripts/verify-local-silence.js"], cwd=plugin, check=True,
                   env=dict(os.environ, BGX_FIXTURE=str(base / "three.mov")), timeout=30)
    fixture("-i", "three.mov", "-vn", "-c:a", "copy", "three.wav")
    fixture("-i", "three.mov", "-c:v", "copy", "-c:a", "aac", "three.mp4")
    fixture(*video, "-f", "lavfi", "-i", "aevalsrc=0:s=48000:d=8",
            "-f", "lavfi", "-i", "aevalsrc=" + tones + "|-" + tones + ":s=48000:d=8",
            "-map", "0:v", "-map", "1:a", "-map", "2:a", "-c:v", "libx264",
            "-c:a", "pcm_s16le", "multi.mov")
    fixture(*video, "-f", "lavfi", "-i", "sine=frequency=500:sample_rate=48000:duration=8",
            "-c:v", "libx264", "-c:a", "pcm_s16le", "continuous.mov")
    for knobs in [reference, defaults, (1, -90, 0, 0, 1), (1, 0, 30, 30, 120),
                  (1, -40, 30, 30, 1), (1, -40, 0, 0, 120), (1, 0, 0, 0, 1)]:
        compare("three.mov", knobs)
    compare("three.wav", defaults)
    compare("three.mp4", defaults)
    compare("three.wav", defaults, (24, 1), length=192)
    compare("three.wav", (1, -40, 1, 2, 3), (30000, 1001), length=240)
    compare("multi.mov", defaults)
    compare("multi.mov", (2, *reference[1:]))
    compare("continuous.mov", defaults)
    assert detect("three.wav", reference, start=10) == [[10,22],[63,84],[124,159],[187,210]]
    assert detect("three.wav", reference, start=10, length=100, trim=25) == [[37,59],[100,110]]
    assert detect("three.wav", reference, length=100, speed=200) == [[0,6],[27,37],[57,75],[89,100]]
    detect("three.wav", defaults, length=4, failure="没有可保留")
    detect("cancel", defaults, failure="已取消")
    detect("three.wav", (128, *defaults[1:]), failure="音轨")
    for knobs in [(0,-40,3,5,12), (1,-91,3,5,12), (1,1,3,5,12), (1,-40,-1,5,12),
                  (1,-40,3,31,12), (1,-40,3,5,0), (1,-40,3,5,121)]:
        detect("three.wav", knobs, failure="参数")
    print("WAV offset, trimmed clip, doubled speed, cancellation and invalid inputs passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--plugin", type=Path, default=ROOT.parent / "bgxiong-davinci")
    parser.add_argument("--ff", type=Path, default=ROOT / "third-party/vcpkg-installed/x64-windows")
    parser.add_argument("--exe", type=Path, help="prebuilt SilenceProbe.exe")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        run(Path(tmp), args.plugin.resolve(), args.ff.resolve(), args.exe and args.exe.resolve())
