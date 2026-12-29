"""Compare the real waveform analyzer with PCM using a private test executable.

Windows: python tests/acceptance/test_audio_envelope.py
Set --build and --runtime when the CMake cache or FFmpeg DLLs are elsewhere.
The compiler, fixtures and output run in a temporary folder, never the app build.
"""
import argparse
import array
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import wave

ROOT = Path(__file__).resolve().parents[2]

PROBE = r"""
#include "media/AudioEnvelope.h"
#include <chrono>
#include <iostream>
#include <stdexcept>

using namespace manduo;
void check(bool pass, const char* what) {
    if (!pass) throw std::runtime_error(what);
}

int main(int argc, char**) try {
    constexpr int64_t n=2400007;
    // The editor requests pages even when the complete strip is wider than
    // the analyzer's allocation bound. Compare every column with the same
    // sample intervals as a single, unpaged render.
    auto comparePages=[](const std::string& file,const std::string& key,int64_t a,int64_t b,int hz,int width) {
        const SourceTime start{a,{1,hz}}, end{b,{1,hz}};
        const auto all=media::audioEnvelope(file,key,width,start,end);
        check(int(all.size())==width,"whole envelope missing");
        for (int x=0;x<width;x+=1536) {
            const auto size=std::min(1536,width-x);
            const auto tile=media::audioEnvelope(file,key,size,start,end,-1,x,width);
            check(int(tile.size())==size,"wrong page width");
            for (int j=0;j<size;++j) {
                const auto& left=tile[j];
                const auto& right=all[x+j];
                check(left.count==right.count && left.low==right.low && left.high==right.high &&
                      left.squares==right.squares && left.clipped==right.clipped,"waveform page seam");
            }
        }
    };
    if (argc>1) {
        comparePages("probe.wav","stream",3,n,48000,3073);
        comparePages("probe.wav","stream",n-2,n,48000,3073);
        std::cout<<"Unavailable PCM scratch, paged waveform and repeated columns OK\n";
        return 0;
    }
    for (int width : {272,544,816,16384}) {
        auto now=std::chrono::steady_clock::now();
        const auto v=media::audioEnvelope("probe.wav","long",width,{3,{1,48000}},{n,{1,48000}});
        const auto elapsed=std::chrono::steady_clock::now()-now;
        check(int(v.size())==width,"unexpected waveform width or cache miss");
        for (int i=0;i<width;++i) {
            const auto first=3+(n-3)*i/width, last=3+(n-3)*(i+1)/width;
            double peak=0, squares=0;
            for (auto j=first;j<last;++j) {
                const double value=(j==n-1?32767:(j%13==0?29876:j%200))/32768.;
                peak=std::max(peak,value);
                squares+=value*value;
            }
            check(v[i].low==-peak && v[i].high==peak,"antiphase peak mismatch");
            check(v[i].count==2*(last-first),"sample count mismatch");
            check(v[i].clipped==(last==n?2:0),"tail pulse mismatch");
            check(std::abs(v[i].rms()-std::sqrt(squares/(last-first)))<1e-10,"RMS mismatch");
        }
        std::cout<<width<<" pixels, "<<std::chrono::duration<double,std::milli>(elapsed).count()<<" ms OK\n";
        // No input file remains for subsequent widths or zoomed edge reads.
        if (width==272) std::filesystem::rename("probe.wav","moved.wav");
    }
    for (int tail : {0,1,2,3,4,5,6,7,1535})
        comparePages("probe.wav","long",3,n,48000,3072+tail);
    comparePages("probe.wav","long",n-2,n,48000,3073);
    check(media::audioEnvelope("probe.wav","long",8,{}, {},-1,1536,1543).empty(),"overrun accepted");
    check(media::audioEnvelope("probe.wav","long",8,{}, {},-1,-1,1544).empty(),"negative offset accepted");
    std::cout<<"Paged antiphase waveform, short final pages, sub-sample zoom and bounds OK\n";
    auto fine=media::audioEnvelope("probe.wav","long",544,{n-2,{1,48000}},{n,{1,48000}});
    check(fine.size()==544,"zoom width mismatch");
    for (int i=0;i<544;++i)
        check(fine[i].count==2 && fine[i].clipped==(i<272?0:2),"sub-block zoom mismatch");
    auto ten=media::audioEnvelope("ten.wav","ten",600);
    check(ten.size()==600,"ten minute mono width");
    for (int i=0;i<600;++i) {
        check(ten[i].count==44100,"44.1 kHz mono sample count");
        check(ten[i].rms()==(i%2?.125:.75),"44.1 kHz mono energy");
    }
    comparePages("ten.wav","ten",7,600LL*44100-3,44100,12293);
    // 600 s x 25 fps x 8 logical pixels/frame x 150% display scaling.
    constexpr int fullWidth=180000;
    for (int x : {0,1536,15360,90112,fullWidth-1536}) {
        const auto tile=media::audioEnvelope("ten.wav","ten",1536,{}, {},-1,x,fullWidth);
        check(tile.size()==1536,"oversized full-width page missing");
        for (int i=0;i<1536;++i)
            check(tile[i].count==147 && tile[i].rms()==((x+i)/300%2?.125:.75),"zoomed long clip mismatch");
    }
    std::cout<<"180000-pixel timeline at 150% density OK\n";
    std::cout<<"600 s at 44100 Hz OK\n";
    auto gaps=media::audioEnvelope("gaps.mka","gaps",3);
    check(gaps.size()==3,"missing gap columns");
    for (int i=0;i<3;++i) {
        double value=i==1?0.:.75;
        check(gaps[i].count==48000 && gaps[i].low==value && gaps[i].high==value &&
              gaps[i].rms()==value,"timestamp gap or one-sided extrema mismatch");
    }
    check(media::audioEnvelope("missing.wav","missing",272).empty(),"bad input should be retryable");
    std::filesystem::rename("moved.wav","missing.wav");
    check(media::audioEnvelope("missing.wav","missing",272).size()==272,"failed decode poisoned cache");
    std::cout<<"Tail, timestamp gap, zoom and error recovery OK\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
"""


def compile_probe(base, build):
    source = base / "test.cpp"
    source.write_text(PROBE, encoding="utf-8")
    analyzer = ROOT / "src/media/AudioEnvelope.cpp"
    if os.name != "nt":
        flags = subprocess.check_output(
            ["pkg-config", "--cflags", "--libs", "libavformat", "libavcodec", "libavutil", "libswresample"], text=True)
        import shlex
        subprocess.run(["c++", "-std=c++20", "-O2", "-I", ROOT / "src", source, analyzer,
                        *shlex.split(flags), "-o", "probe"], cwd=base, check=True)
        return base / "probe"
    cache = {}
    for line in (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        if line.startswith("MD_"):
            cache[line.partition(":")[0]] = line.partition("=")[2]
    command = ["cl.exe", "/nologo", "/O2", "/EHsc", "/std:c++20", "/utf-8", "/Fe:probe.exe",
               "/I" + str(ROOT / "src"), "/I" + cache["MD_AV_HEADERS"], source, analyzer,
               "/link", cache["MD_avformat"], cache["MD_avcodec"], cache["MD_avutil"], cache["MD_swresample"]]
    if not shutil.which("cl.exe"):
        vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
        install = subprocess.check_output([vswhere, "-latest", "-products", "*", "-requires",
                                           "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                                           "-property", "installationPath", "-utf8"], encoding="utf-8").strip()
        setup = Path(install) / "Common7/Tools/VsDevCmd.bat"
        command = 'cmd.exe /d /c call "' + str(setup) + '" -arch=x64 -host_arch=x64 && ' + subprocess.list2cmdline(command)
    subprocess.run(command, cwd=base, check=True)
    return base / "probe.exe"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, default=ROOT / "build/windows-msvc-x64-release")
    parser.add_argument("--runtime", type=Path, default=ROOT / "build/mixed-qa/runtime")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        base = Path(folder)
        exe = compile_probe(base, args.build)
        pcm = array.array("h")
        for i in range(2400007):
            value = 32767 if i == 2400006 else (29876 if i % 13 == 0 else i % 200)
            pcm.append(value)
            pcm.append(-value)
        if sys.byteorder != "little":
            pcm.byteswap()
        with wave.open(str(base / "probe.wav"), "wb") as output:
            output.setparams((2, 2, 48000, 0, "NONE", ""))
            output.writeframes(pcm.tobytes())
        subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "aevalsrc=0.75:s=48000:d=2",
                        "-af", r"asetnsamples=n=480,asetpts=PTS+gte(N\,48000)/TB",
                        "-c:a", "pcm_s16le", "gaps.mka"], cwd=base, check=True)
        # Establish the timestamp gap independently of the waveform decoder.
        times = subprocess.check_output(["ffprobe","-v","error","-show_entries","packet=pts_time",
                                         "-of","csv=p=0","gaps.mka"],cwd=base,text=True)
        assert [round(float(t)*100) for t in times.splitlines()] == [*range(100), *range(200,300)]
        with wave.open(str(base / "ten.wav"), "wb") as mono:
            mono.setparams((1, 2, 44100, 0, "NONE", ""))
            for second in range(600):
                mono.writeframesraw((4096 if second % 2 else 24576).to_bytes(2, "little") * 44100)
        env = dict(os.environ)
        env["PATH"] = str(args.runtime.resolve()) + os.pathsep + env["PATH"]
        if os.name == "nt":
            # A regular file cannot host the decoder's temporary PCM cache.
            invalid_dir = str(base / "probe.wav")
            subprocess.run([exe, "--stream"], env=dict(env, TMP=invalid_dir, TEMP=invalid_dir),
                           cwd=base, check=True, timeout=60)
        subprocess.run([exe], env=env, cwd=base, check=True, timeout=60)


if __name__ == "__main__":
    main()
