"""D08. Read three exchange formats with their own clocks. Resolve witness uses only these known pictures and pulses."""
import argparse
import array
import hashlib
import json
import os
import signal
import sys
import time
from fractions import Fraction
from pathlib import Path
import subprocess
import xml.etree.ElementTree as ET
import opentimelineio as otio
from test_delivery_profiles import call, fixture, streams


def check(folder, fmt, source):
    manifest=json.loads((folder/"manifest.json").read_text("utf8"))
    timeline=folder/manifest["timeline"]["file"]
    assert hashlib.sha256(timeline.read_bytes()).hexdigest()==manifest["timeline"]["sha256"]
    assert manifest["sources"]["a"]["uri"].lower()==source.as_uri().lower()
    assert [c["text"] for c in manifest["sequence"]["captions"]]==["字幕"]
    assert len(manifest["originalSequence"]["captions"])==3
    assert "字幕" in (folder/"captions.srt").read_text("utf8") and "标题" not in (folder/"captions.srt").read_text("utf8")
    expect=[(0,18,5,23),(18,29,0,11),(33,35,76,78),(35,40,0,5),(40,52,83,95)]
    refs=["a","render-18-29","a","render-35-40","a"]
    for track in manifest["tracks"]:
        clips=track["clips"]
        if not clips:
            continue
        assert [c["assetVersionId"] for c in clips]==refs,clips
        assert [(c["timelineIn"],c["timelineOutExclusive"],c["sourceIn"],c["sourceOutExclusive"]) for c in clips]==expect
    assert len(manifest["renders"])==2
    for span in manifest["renders"]:
        file=folder/span["file"]
        assert hashlib.sha256(file.read_bytes()).hexdigest()==span["sha256"]
        assert len(span["originals"])==2 and span["revision"]==2
        v,a=streams(file)
        assert v["codec_name"]=="prores" and a["codec_name"]=="pcm_s16le"
        assert int(v["nb_read_frames"])==span["end"]-span["begin"]
        pcm=array.array("h",subprocess.check_output(["ffmpeg","-v","error","-i",file,"-f","s16le","-ac","1","-ar","48000","-"]))
        assert len(pcm)==1920*(span["end"]-span["begin"]),len(pcm)
        if span["begin"]==18:
            pulses=[n for n in range(1,len(pcm)) if abs(pcm[n])>1000 and abs(pcm[n-1])<=1000]
            assert pulses==[3840],pulses
            original=array.array("h",subprocess.check_output(["ffmpeg","-v","error","-i",source,"-f","s16le","-ac","1","-ar","48000","-"]))
            assert pcm==original[48*1920:59*1920]
    if fmt=="otio":
        doc=otio.adapters.read_from_file(str(timeline))
        paths,clocks=[],[]
        for track in doc.tracks:
            for c in track.find_clips():
                r=c.range_in_parent()
                paths.append(Path(c.media_reference.target_url))
                clocks.append((r.start_time.value,r.end_time_exclusive().value,c.source_range.start_time.value,
                               c.source_range.end_time_exclusive().value))
        assert paths==[source,folder/"render-18-29.mov",source,folder/"render-35-40.mov",source]*2,paths
    elif fmt=="xmeml":
        tree=ET.parse(timeline)
        clocks=[tuple(int(c.findtext(k)) for k in ("start","end","in","out")) for c in tree.findall(".//clipitem")]
        assert len(tree.findall(".//pathurl"))==3
    else:
        tree=ET.parse(timeline)
        clips=tree.findall(".//spine/gap/video")+tree.findall(".//spine/gap/audio")
        assert not tree.findall(".//asset-clip")
        clocks=[]
        for c in clips:
            start,src,duration=[Fraction(c.get(k)[:-1])*25 for k in ["offset","start","duration"]]
            clocks.append((start,start+duration,src,src+duration))
    assert clocks==expect*2,clocks
    print("PASS",fmt,"original + 2 baked ranges, 1 audio stream, 1 SRT, no double mix",flush=True)


def interrupt(child):
    if os.name!="nt":
        child.send_signal(signal.SIGINT)
        return
    # Only a private console created below is allowed. Verify the exact membership
    # before sending CTRL_C_EVENT, never target an inherited console.
    action = """
import ctypes as c, os, sys, time
pid=int(sys.argv[1])
k=c.windll.kernel32
k.FreeConsole()
assert k.AttachConsole(pid)
try:
    assert k.SetConsoleCtrlHandler(None,True)
    members=(c.c_ulong*3)()
    assert k.GetConsoleProcessList(members,3)==2 and set(members[:2])=={pid,os.getpid()}
    assert k.GenerateConsoleCtrlEvent(0,0)
    time.sleep(.2)
finally:
    k.FreeConsole()
"""
    subprocess.run([sys.executable,"-B","-c",action,str(child.pid)],check=True,timeout=5,
                   creationflags=subprocess.CREATE_NO_WINDOW)


def failure_cases(cli, root):
    project,seq,rev,src=fixture(cli,root,1920,1080)
    cues=[dict(id="first",begin=0,end=10,title=True,text="首段"),
          dict(id="last",begin=12,end=52,title=True,text="尾段")]
    rev=call(cli,"commit",project,"-",data=dict(projectId="test",sequenceId=seq,expectedRevision=rev,
             requestId="effects",operations=[dict(op="setCaptions",cues=cues)]))["revision"]
    options={}
    if os.name=="nt":
        startup=subprocess.STARTUPINFO()
        startup.dwFlags|=subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow=subprocess.SW_HIDE
        options.update(creationflags=subprocess.CREATE_NEW_CONSOLE,startupinfo=startup)
    for mode in ("cancelled","media_changed"):
        destination=root/mode
        req=dict(expectedRevision=rev,sequenceId=seq,format="otio",preRender=True,outputDir=str(destination))
        args=root/(mode+".json")
        args.write_text(json.dumps(req),encoding="utf8")
        with (root/(mode+".stderr")).open("wb") as log:
            child=subprocess.Popen([cli,"timeline-exchange",project,args],stdin=subprocess.DEVNULL,
                                   stdout=subprocess.PIPE,stderr=log,encoding="utf8",**options)
            deadline=time.monotonic()+60
            injected=False
            while child.poll() is None and time.monotonic()<deadline:
                folders=list(root.glob(".manduo-exchange-*"))
                if folders:
                    first=folders[0]/"render-0-10.mov"
                    if first.is_file():
                        if mode=="cancelled":
                            interrupt(child)
                        else:
                            # Change only the first output in this private stage, while
                            # the second region is still being rendered.
                            with first.open("ab") as f:
                                f.write(b"bad")
                        injected=True
                        break
                time.sleep(.005)
            raw,_=child.communicate(timeout=60)
            assert injected and child.returncode and raw.strip(),(mode,child.returncode,raw)
            response=json.loads(raw)
            assert response["errorCode"]==mode and not response["ok"],response
            assert not destination.exists() and not list(root.glob(".manduo-exchange-*"))
            print("PASS",mode,"after first staged region, no output",flush=True)
    assert call(cli,"status",project)["revision"]==rev


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("cli",type=Path)
    parser.add_argument("root",type=Path)
    parser.add_argument("--failures-only",action="store_true")
    args=parser.parse_args()
    cli,root=args.cli.resolve(),args.root.resolve()/"25"
    if args.failures_only:
        failure_cases(cli,root)
        return
    project,sequence,rev,source=fixture(cli,root)
    cues=[dict(id="sub",begin=0,end=18,text="字幕"),dict(id="title",begin=18,end=29,text="标题",title=True,y=10),
          dict(id="credit",begin=35,end=40,text="署名",role="text",y=82)]
    batch=dict(projectId="test",sequenceId=sequence,expectedRevision=rev,requestId="fx",operations=[dict(op="setCaptions",cues=cues)])
    rev=call(cli,"commit",project,"-",data=batch)["revision"]
    req=dict(expectedRevision=rev,sequenceId=sequence,format="otio",preRender=True)
    preview=call(cli,"timeline-exchange",project,"-",data=dict(req,preview=True))
    assert preview["ranges"]==[dict(begin=18,end=29),dict(begin=35,end=40)],preview
    for fmt in ["otio","fcpxml","xmeml"]:
        folder=root/fmt
        call(cli,"timeline-exchange",project,"-",data=dict(req,format=fmt,outputDir=str(folder)))
        check(folder,fmt,source)
    assert call(cli,"status",project)["revision"]==rev
    assert not list(root.glob(".manduo-exchange-*"))
    speed=dict(op="setSpeedCurve",clipId="V2",durationMode="ripple",speed=dict(durationMode="ripple",preservePitch=False,
               keys=[dict(source=0.,speed=1.,preset="linear",lastPreset="linear"),
                     dict(source=19.,speed=.5,preset="linear",lastPreset="linear")]))
    rev=call(cli,"commit",project,"-",data=dict(batch,requestId="ramp",expectedRevision=rev,operations=[speed]))["revision"]
    req["expectedRevision"]=rev
    failure=call(cli,"timeline-exchange",project,"-",data=dict(req,preview=True,preRender=False),fail=True)
    assert failure["errorCode"]=="speed_not_representable",failure
    preview=call(cli,"timeline-exchange",project,"-",data=dict(req,preview=True))
    assert preview["strictBlocked"] and any(f["feature"]=="变速" for f in preview["features"])
    speed_package=root/"curve"
    call(cli,"timeline-exchange",project,"-",data=dict(req,outputDir=str(speed_package)))
    assert otio.adapters.read_from_file(str(speed_package/"timeline.otio")).duration().value>52
    print("PASS strict curve rejection and explicitly rendered curve",flush=True)
    failure_cases(cli,args.root.resolve()/"failures")


if __name__=="__main__":
    main()
