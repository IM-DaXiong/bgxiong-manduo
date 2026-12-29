"""CUT4 visual and delivery review. Fresh generated sources only."""
import argparse
import copy
import hashlib
import json
import subprocess
from pathlib import Path

from PIL import Image, ImageChops
from test_delivery_profiles import fixture, call, streams


def compare_preview(folder):
    with Image.open(folder/"draft.png") as draft, Image.open(folder/"delivered.png") as delivered:
        assert draft.size==delivered.size
        assert ImageChops.difference(draft.convert("RGB"),delivered.convert("RGB")).getbbox() is None
    print("PASS nested parent draft and delivered PNG identical",flush=True)


def color(cli,root):
    project,seq,rev,source=fixture(cli,root,640,360)
    sequence=call(cli,"dump-sequence",project)["sequence"]
    snap=dict(sequence=sequence,beginFrame=0,endFrame=10,
              media={"a":dict(path=str(source),kind="video",hasAudio=True)})
    for name in ["off","on"]:
        if name=="on":
            sequence["adjustments"]=[dict(id="grade",trackId="V2",begin=0,end=10,enabled=True,
                transform=dict(scale=1,x=0,y=0,rotationDeg=0,brightness=-1))]
        for ext in ["wav","png"]:
            call(cli,"export-snapshot","-",root/(name+"."+ext),data=snap)
    assert (root/"off.wav").read_bytes()==(root/"on.wav").read_bytes()
    with Image.open(root/"off.png") as off,Image.open(root/"on.png") as on:
        assert off.getpixel((30,20))[0]>200 and on.getpixel((30,20))[0]<5
        def whites(img):
            return [(x,y) for y in range(285,345) for x in range(270,370) if min(img.getpixel((x,y))[:3])>249]
        assert len(whites(on))>5 and whites(on)==whites(off)
    print("PASS adjustment below captions preserves subtitle pixels and all audio samples",flush=True)

    sequence.update(adjustments=[],captions=[],audioTracks=[])
    lower,upper=sequence["videoTracks"][:2]
    lower["clips"]=lower["clips"][:1]
    lower["clips"][0].pop("linkGroupId",None)
    upper["clips"]=[dict(copy.deepcopy(lower["clips"][0]),trackId="V2",clipId="keyed",assetVersionId="green")]
    upper["clips"][0]["transform"]["effects"]=dict(chroma="#00ff00")
    for asset,rgb in [("a",(64,128,192)),("green",(0,255,0))]:
        path=root/(asset+".png")
        Image.new("RGB",(640,360),rgb).save(path)
        snap["media"][asset]=dict(path=str(path),kind="image",hasAudio=False)
    cube="LUT_3D_SIZE 2\n"+"".join(f"{1-r} {g} {b}\n" for b in range(2) for g in range(2) for r in range(2))
    curve=[[0.,0.],[1.,.5]]
    y=.2126*64+.7152*128+.0722*192
    for name,fx,expected in [("rgb",dict(red=curve,green=curve,blue=curve),(32,64,96)),
                             ("luma",dict(luma=curve),[max(0,round(c-y/2)) for c in (64,128,192)]),
                             ("partial",dict(cube=cube,cubeSha=hashlib.sha256(cube.encode()).hexdigest(),strength=.25),
                              (96,128,192))]:
        lower["clips"][0]["transform"]["effects"]=fx
        file=root/(name+".png")
        call(cli,"export-snapshot","-",file,data=snap)
        with Image.open(file) as image:
            actual=image.getpixel((300,200))
            assert max(abs(a-b) for a,b in zip(actual,expected))<=2,(actual,expected)
    print("PASS RGB and luma curves, 25% LUT through keyed RGBA composite",flush=True)


def check(cli,root):
    project,seq,rev,source=fixture(cli,root,320,180)
    sequence=call(cli,"dump-sequence",project)["sequence"]
    clip=sequence["videoTracks"][0]["clips"][0]
    visual=clip["transform"]
    polygon=[[.1,.1],[.6,.1],[.6,.7],[.1,.7]]
    def path(other):
        visual["effects"]=dict(shape="path",local="mosaic",points=polygon,
             shapeKeys=[dict(frame=5,points=polygon),dict(frame=15,points=other)])

    def commit(label,fail):
        req=dict(projectId="test",sequenceId=seq,expectedRevision=rev,requestId=label,
                 operations=[dict(op="setTransform",clipId="V0",transform=visual)])
        response=call(cli,"commit",project,"-",data=req,fail=fail)
        (root/(label+".json")).write_text(json.dumps(response),encoding="utf8")
        return response

    path(polygon[2:]+polygon[:2])
    commit("degenerate",True)
    assert call(cli,"status",project)["revision"]==rev
    invalid=dict(sequence=sequence,media={"a":str(source)},beginFrame=5,endFrame=6)
    before=root/"invalid.png"
    before.write_bytes(b"retain")
    call(cli,"export-snapshot","-",before,data=invalid,fail=True)
    assert before.read_bytes()==b"retain"
    print("PASS valid endpoints with a collapsed midpoint refused for project and direct render",flush=True)

    path([[x+.25,y+.05] for x,y in polygon])
    rev=commit("translate",False)["revision"]
    snapshot=copy.deepcopy(invalid)
    snapshot["sequence"]["captions"]=[]
    for at in [0,5,10,17]:
        snapshot["beginFrame"],snapshot["endFrame"]=at,at+1
        call(cli,"export-snapshot","-",root/f"translated-{at}.png",data=snapshot)
    print("PASS same topology translated mask at beginning, midpoint, last key and cut",flush=True)

    for fps in [30,60,120]:
        movie=root/f"one-{fps}.mp4"
        data=dict(sequenceId=seq,rangeStart=1,rangeEnd=2,outputPath=str(movie),codec="h264",sampleRate=44100,fps=fps)
        result=call(cli,"export-job",project,"-",data=data)
        assert result["finalCheck"]["videoCodec"]=="h264" and result["finalCheck"]["audioCodec"]=="aac",result
        v,a=streams(movie)
        assert int(v["nb_read_frames"])==result["finalCheck"]["frames"]
        args=dict(sequenceId=seq,filePath=str(movie),expectedFps=fps,expectedSampleRate=44100)
        correct=call(cli,"verify-delivery",project,"-",data=args)
        assert correct["firstFrameDecoded"] and correct["midFrameDecoded"] and correct["lastFrameDecoded"]
        call(cli,"verify-delivery",project,"-",data=dict(args,expectedFps=50),fail=True)
        call(cli,"verify-delivery",project,"-",data=dict(args,videoCodec="hevc"),fail=True)
    print("PASS short 30/60/120 fps, reject mismatched clocks without expectedFrames and wrong codecs",flush=True)
    decimal=root/"decimal.mov"
    result=call(cli,"export-job",project,"-",data=dict(sequenceId=seq,outputPath=str(decimal),codec="prores",
                fps=23976,fpsDen=1000,rangeStart=0,rangeEnd=25))
    video,audio=streams(decimal)
    assert video["avg_frame_rate"]=="2997/125" and video["nb_read_frames"]=="24",video
    print("PASS decimal 23.976 remains exactly 2997/125",flush=True)

    # Keep the index and all preceding sync samples intact. A verifier which
    # checks just the preceding keyframe mistakes this file for a complete movie.
    damaged=root/"truncated-gop.mp4"
    subprocess.run(["ffmpeg","-v","error","-i",source,"-g","250","-bf","0","-c:v","libx264","-c:a","aac",damaged],check=True)
    packets=json.loads(subprocess.check_output(["ffprobe","-v","error","-select_streams","v","-show_packets",
                                               "-of","json",damaged]))["packets"]
    with damaged.open("r+b") as f:
        f.seek(int(packets[-1]["pos"]))
        f.write(bytes(int(packets[-1]["size"])))
    bad=call(cli,"verify-delivery",project,"-",data=dict(filePath=str(damaged),sequenceId=seq,expectedFps=25),fail=True)
    assert not bad["lastFrameDecoded"] and bad["firstFrameDecoded"],bad
    print("PASS damaged last sample rejected with intact keyframes and container index",flush=True)

    visual["effects"]={}
    visual["fadeIn"]=3
    rev=commit("fade",False)["revision"]
    package=root/"otio"
    spec=dict(sequenceId=seq,expectedRevision=rev,format="otio",preRender=True)
    preview=call(cli,"timeline-exchange",project,"-",data=dict(spec,preview=True))
    assert preview["ranges"]==[dict(begin=0,end=3)],preview
    call(cli,"timeline-exchange",project,"-",data=dict(spec,outputDir=str(package)))
    doc=json.loads((package/"manifest.json").read_text("utf8"))
    assert len(doc["renders"])==1
    v,a=streams(package/doc["renders"][0]["file"])
    assert int(v["nb_read_frames"])==3
    for group in ["videoTracks","audioTracks"]:
        clips=doc["sequence"][group][0]["clips"]
        assert clips[0]["timeline"]==dict(begin=0,end=3)
        assert clips[1]["timeline"]==dict(begin=3,end=18)
        assert clips[1]["assetVersionId"]=="a"
        assert clips[1]["sourceStart"]==dict(pts=8,timeBase=dict(num=1,den=25))
        assert clips[1]["transform"].get("fadeIn",0)==0
    print("PASS 3-frame fade replaces only frames 0–2; remaining picture and sound use source frame 8",flush=True)


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("cli",type=Path)
    parser.add_argument("root",type=Path)
    parser.add_argument("--preview",action="store_true")
    parser.add_argument("--color",action="store_true")
    args=parser.parse_args()
    if args.preview:
        compare_preview(args.root.resolve())
    elif args.color:
        color(args.cli.resolve(),args.root.resolve())
    else:
        check(args.cli.resolve(),args.root.resolve())
