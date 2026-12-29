"""D07. Exercise actual queue snapshots and project jobs through the staged CLI."""
import argparse
from fractions import Fraction
import hashlib
import json
import os
import shutil
from pathlib import Path
import subprocess


def call(cli, cmd, *args, data=None, fail=False):
    p = subprocess.run([str(cli), cmd, *map(str, args)], input=json.dumps(data) if data else None,
                       capture_output=True, timeout=150, encoding="utf8")
    assert p.stdout.strip(), (cmd, p.returncode, p.stderr[-1200:])
    reply = json.loads(p.stdout.strip().splitlines()[-1])
    assert bool(p.returncode) == fail and reply["ok"] != fail, (cmd, reply, p.stderr[-1200:])
    return reply


def streams(path):
    dump = subprocess.check_output(["ffprobe", "-v", "error", "-count_frames", "-show_streams", "-of", "json", path])
    subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-xerror", "-i", path, "-f", "null", "-"], check=True)
    return json.loads(dump)["streams"]


def fixture(cli, root, w=640, h=360):
    root.mkdir(parents=True)
    source = root / "numbered.mov"
    project = root / "project"
    with (root/"counter.gray").open("wb") as f:
        for i in range(105):
            f.write(b"".join(bytes([230 if i & (1 << n) else 20])*40 for n in range(8))*180)
    subprocess.run(["ffmpeg", "-v", "error", "-f", "rawvideo", "-pix_fmt", "gray", "-s", "320x180",
                    "-r", "25", "-i", root/"counter.gray", "-f", "lavfi", "-i",
                    "aevalsrc=if(lt(mod(t\\,0.5)\\,0.01)\\,0.2\\,0):s=48000:d=4.2",
                    "-c:v", "libx264", "-g", "10", "-pix_fmt", "yuv420p", "-c:a", "pcm_s16le", "-ac", "2", source],
                   check=True)
    created = call(cli, "create", project, "test", "test", 25, 1, w, h)
    call(cli, "import-asset", project, "a", "A", source)
    edits = []
    for index, (start, first, length) in enumerate([(0, 5, 18), (18, 48, 11), (33, 76, 19)]):
        for kind in ["V", "A"]:
            edits.append(dict(op="insertClip", trackId=kind+"1", clipId=kind+str(index),
                              assetVersionId="a", timeline=dict(begin=start, end=start+length),
                              sourceStart=dict(pts=first, timeBase=dict(num=1, den=25)),
                              sourceEnd=dict(pts=first+length, timeBase=dict(num=1, den=25)), linkGroupId=f"av{index}"))
    edits.append(dict(op="setCaptions", cues=[dict(begin=0, end=18, text="字幕", visible=True, title=False)]))
    batch = dict(projectId="test", sequenceId=created["sequences"][0],
                 requestId="setup", expectedRevision=created["revision"], operations=edits)
    rev = call(cli, "commit", project, "-", data=batch)["revision"]
    return project, batch["sequenceId"], rev, source


def protection(cli, project, seq, root, source):
    dest=root/"held.mov"
    dest.write_bytes(b"protected")
    req=dict(sequenceId=seq,outputPath=str(dest),overwrite=True,codec="prores",width=320,height=180,rangeEnd=5)
    if os.name=="nt":
        with dest.open("rb") as locked:
            error=call(cli,"export-job",project,"-",data=req,fail=True)
            assert error["errorCode"]=="promote_failed" and locked.read()==b"protected",error
    os.environ["MANDUO_TEST_EXPORT_FAULT"]="cancel_before_promote"
    try:
        error=call(cli,"export-job",project,"-",data=req,fail=True)
        assert error["state"]=="cancelled" and dest.read_bytes()==b"protected",error
    finally:
        del os.environ["MANDUO_TEST_EXPORT_FAULT"]
    # Sparse timeline with one 1-frame clip after a gap larger than free disk space.
    # A working preflight exits before encoding even one frame.
    timeline=call(cli,"dump-sequence",project)["sequence"]
    length=shutil.disk_usage(root).total//(1920*1080//4)+1000
    assert 0<length<2**31-1
    clip=timeline["videoTracks"][0]["clips"][0]
    clip["sourceEnd"]=dict(pts=6,timeBase=dict(num=1,den=25))
    clip["timeline"]=dict(begin=length-1,end=length)
    clip.pop("linkGroupId",None)
    timeline.update(width=1920,height=1080,audioTracks=[],captions=[])
    timeline["videoTracks"][0]["clips"]=[clip]
    data=dict(sequence=timeline,media={"a":dict(kind="video",hasAudio=True,path=str(source))},output=dict(codec="prores"))
    p=subprocess.run([cli,"export-snapshot","-",dest],input=json.dumps(data),capture_output=True,encoding="utf8",timeout=8)
    assert p.returncode and "insufficient disk space" in p.stdout and dest.read_bytes()==b"protected",(p.stdout,p.stderr[-200:])
    assert not list(root.glob("*.part-*")) and not list(root.glob(".manduo-export-*"))
    print("PASS destination protection, pre-promotion cancellation, low disk preflight",flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("cli", type=Path)
    parser.add_argument("root", type=Path)
    args = parser.parse_args()
    cli, root = args.cli.resolve(), args.root.resolve()
    project, seq, rev, source = fixture(cli, root, 3840, 2160)
    before = hashlib.sha256(source.read_bytes()).digest()
    cases = [
        ("old", "h264", dict(rangeStart=2, rangeEnd=5), (3840,2160,25,3,48000,2)),
        ("vertical", "hevc", dict(width=360, height=640, kbps=1800, fps=30, channels=1, sampleRate=44100),
            (360,640,30,62,44100,1)),
        ("custom", "prores", dict(width=642,height=364,rangeStart=5,rangeEnd=30,fps=30000,fpsDen=1001),
            (642,364,Fraction(30000,1001),30,48000,2))]
    for name, codec, options, (width,height,fps,frames,hz,channels) in cases:
        dest = root / (name + (".mov" if codec=="prores" else ".mp4"))
        request = dict(outputPath=str(dest), sequenceId=seq, codec=codec, **options)
        res = call(cli,"export-job",project,"-",data=request)
        assert res["frozenRevision"]==rev and res["finalCheck"]["ok"],res
        v,a = streams(dest)
        assert (v["width"],v["height"],Fraction(v["avg_frame_rate"]),int(v["nb_read_frames"]))==(width,height,fps,frames),v
        assert v["codec_name"]==codec and abs(float(v["duration"])-frames/float(fps))<.001,v
        assert (int(a["sample_rate"]),a["channels"])==(hz,channels),a
        assert abs(float(a["duration"])-frames/float(fps))<.04,a
        assert a["codec_name"]==("pcm_s16le" if codec=="prores" else "aac"),a
        if codec=="prores":
            assert v["profile"]=="Standard" and v["pix_fmt"]=="yuv422p10le",v
        print(name, res["videoCodecUsed"], v["avg_frame_rate"], v["nb_read_frames"], a["duration"], flush=True)
    dest = root/"preserved.mp4"
    dest.write_bytes(b"original")
    for options in [dict(codec="hevc",hwAccel="off"),dict(codec="prores"),dict(width=371),dict(fps=130)]:
        reply = call(cli,"export-job",project,"-",data=dict(sequenceId=seq,outputPath=str(dest),overwrite=True,
                                                          rangeEnd=3,**options),fail=True)
        assert dest.read_bytes()==b"original" and not list(root.glob("*.part-*")),reply
        print("rejected",options,reply.get("errorMessage") or reply.get("message"),flush=True)
    assert hashlib.sha256(source.read_bytes()).digest()==before
    protection(cli,project,seq,root,source)
    print("PASS D07",flush=True)


if __name__=="__main__":
    main()
