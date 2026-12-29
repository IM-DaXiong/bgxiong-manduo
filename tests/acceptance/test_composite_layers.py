"""CUT4 C07-C09. manduo-cli.exe scratch-dir [layers|blend|mask|grade|edit ...].

Renders only generated fixtures. Keeps frames, source data and raw replies in scratch-dir.
"""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
from PIL import Image, ImageDraw


cli = Path(sys.argv[1]).resolve()
root = Path(sys.argv[2]).resolve()
root.mkdir(parents=True, exist_ok=True)
size = 320, 240
bottom = (64, 128, 192)
upper = (128, 64, 128)


def run(name, *args, payload=None, reject=False):
    dest = root / name
    if payload is not None:
        dest.with_suffix(".json").write_text(json.dumps(payload), encoding="utf8")
    cmd = [cli, *map(str, args)]
    p = subprocess.run(cmd, input=json.dumps(payload).encode() if payload is not None else None,
                       capture_output=True, timeout=60)
    dest.with_suffix(".log").write_bytes(p.stdout + b"\n" + p.stderr)
    if reject:
        assert (p.returncode > 0 or not json.loads(p.stdout)["ok"]) and p.returncode < 256, (cmd, p.stdout)
        return
    assert not p.returncode, (name, p.returncode, p.stdout, p.stderr[-300:])
    return p.stdout


def media(key, img):
    path = root / (key + ".png")
    img.save(path)
    return {"kind": "image", "hasAudio": False, "path": str(path)}


inputs = {"base": media("base", Image.new("RGB", size, bottom)),
          "upper": media("upper", Image.new("RGB", size, upper))}
card = Image.new("RGB", size, "green")
card.paste((0, 255, 0), (0, 0, *size))
ImageDraw.Draw(card).rectangle((120, 60, 199, 179), fill=(255, 0, 0))
inputs["key"] = media("key", card)
pattern = Image.new("RGB", size, "black")
for x in range(1, size[0], 2):
    ImageDraw.Draw(pattern).line((x, 0, x, 239), fill="white")
inputs["pattern"] = media("pattern", pattern)


def stamp(t):
    return dict(pts=t, timeBase=dict(num=1, den=24))


def transform(**kwargs):
    return dict(scale=1, rotationDeg=0, x=0, y=0, **kwargs)


def track(idx, asset=None, **kwargs):
    name = "V" + str(idx + 1)
    clips = [] if asset is None else [dict(clipId=name, assetVersionId=asset, trackId=name,
        timeline=dict(begin=0, end=24), sourceStart=stamp(0), sourceEnd=stamp(24),
        transform=transform(**kwargs), enabled=True,
        audio=dict(gainDb=0, fadeInFrames=0, fadeOutFrames=0, muted=False))]
    return dict(trackId=name, index=idx, kind="video", locked=False, muted=False, gainDb=0, clips=clips)


def render(name, tracks, at=0, adjustments=None, reject=False):
    seq = dict(sequenceId="seq", frameRate=dict(num=24, den=1), width=size[0], height=size[1],
               audioSampleRate=48000, audioChannels=2, colorSpace="Rec.709", revision=0,
               audioTracks=[], videoTracks=tracks, adjustments=adjustments or [])
    snap = dict(sequence=seq, media=inputs, beginFrame=at, endFrame=at+1)
    out = root / (name+".png")
    run(name, "export-snapshot", "-", out, payload=snap, reject=reject)
    if not reject:
        with Image.open(out) as f:
            return f.convert("RGB")


def near(actual, expected):
    assert max(abs(x-y) for x,y in zip(actual,expected)) <= 2, (actual, expected)


def reference(rgb):
    # Stock MLT composite converts through YUV even for a single still.
    # Send an independently calculated, unmodified solid through it once.
    key = "target-" + "-".join(map(str,rgb))
    inputs[key] = media(key,Image.new("RGB",size,rgb))
    return render(key+"-ref",[track(0,key)]).getpixel((40,80))


def blend():
    for mode, fn in [("multiply", lambda a,b:a*b), ("screen", lambda a,b:1-(1-a)*(1-b)),
                     ("overlay", lambda a,b:2*a*b if a<=.5 else 1-2*(1-a)*(1-b))]:
        img = render(mode, [track(0,"base"), track(1,"upper",effects=dict(blend=mode))])
        near(img.getpixel((32,32)), [round(255*fn(a/255,b/255)) for a,b in zip(bottom,upper)])
    keyed = render("green-key", [track(0,"base"),track(1,"key",effects=dict(chroma="#00ff00"))])
    near(keyed.getpixel((10,120)),bottom)
    near(keyed.getpixel((160,120)),(255,0,0))


def layers():
    rows = [track(0,"base"),track(1,"upper",cropLeft=.5),track(2),
            track(3,"key",effects=dict(chroma="#00ff00"))]
    layer = dict(id="adj",trackId="V3",begin=3,end=12,enabled=True,
                 transform=transform(effects=dict(gradeKeys=[dict(frame=0,saturation=0),dict(frame=8,saturation=1)])))
    for t in (2,3,7,11,12):
        img = render("stack-"+str(t),rows,t,[layer])
        for x,rgb in ((40,bottom),(280,upper)):
            y = sum(v*k for v,k in zip(rgb,(.2126,.7152,.0722)))
            k = (t-3)/8 if 3<=t<12 else 1
            near(img.getpixel((x,120)),[int(y+(v-y)*k) for v in rgb])
        near(img.getpixel((160,120)),(255,0,0))
    layer["enabled"]=False
    near(render("disabled",rows,3,[layer]).getpixel((40,120)),bottom)


def mask():
    first = [[.1,.2],[.3,.8]]
    last = [[.7,.2],[.9,.8]]
    keys = [dict(frame=0,points=first),dict(frame=20,points=last)]
    ref = render("pattern-plain",[track(0,"pattern")])
    gray = reference((128,128,128))
    for t in (0,10,20):
        fx = dict(shape="rect",local="mosaic",radius=10,points=first,shapeKeys=keys)
        img = render("mosaic-"+str(t),[track(0,"pattern",effects=fx)],t)
        near(img.getpixel((64+int(t*9.6),120)),gray)
        assert img.crop((8,8,26,220)).tobytes()==ref.crop((8,8,26,220)).tobytes()
    path = dict(shape="path",points=[[.2,.2],[.8,.2],[.8,.8],[.2,.8]],local="blur",radius=12,inverted=True)
    img = render("blur-path",[track(0,"pattern",effects=path)])
    assert 115<img.getpixel((40,120))[0]<140 and img.getpixel((160,120))[0]<5
    ellipse = dict(shape="ellipse",points=[[.25,.25],[.75,.75]],local="alpha",feather=.05)
    img = render("feather",[track(0,"base"),track(1,"upper",effects=ellipse)])
    ramp = [img.getpixel((x,120))[0] for x in range(60,100)]
    assert ramp==sorted(ramp) and len(set(ramp))>10, ramp


def lut(invert):
    lines = ["LUT_3D_SIZE 2"] + [f"{(1-r if invert else r)} {g} {b}"
        for b in range(2) for g in range(2) for r in range(2)]
    data = "\n".join(lines)+"\n"
    return dict(cube=data, cubeSha=hashlib.sha256(data.encode()).hexdigest())


def grade():
    plain = render("neutral",[track(0,"base")])
    identity = render("identity",[track(0,"base",effects=lut(False))])
    assert plain.tobytes()==identity.tobytes()
    img = render("lut",[track(0,"base",effects=lut(True))])
    near(img.getpixel((40,80)),reference((191,128,192)))
    direct = render("lut-rgba",[track(0,"base",effects=lut(True)),track(1,"key",effects=dict(chroma="#00ff00"))])
    near(direct.getpixel((40,80)),(191,128,192))
    img = render("white",[track(0,"base",effects=dict(whiteBalance="#4080c0"))])
    near(img.getpixel((40,80)),reference((128,128,128)))
    direct = render("white-rgba",[track(0,"base",effects=dict(whiteBalance="#4080c0")),track(1,"key",effects=dict(chroma="#00ff00"))])
    near(direct.getpixel((40,80)),(128,128,128))
    rgb = render("red",[track(0,"base",effects=dict(red=[[0,0],[1,.5]]))])
    near(rgb.getpixel((40,80)),reference((32,128,192)))
    bad = lut(False)
    bad["cube"]+="1 0 1\n"
    render("invalid-lut",[track(0,"base",effects=bad)],reject=True)


def edit():
    project = root/"project"
    def call(name,op,*args,**kwargs):
        data=run(name,op,project,*args,**kwargs)
        return json.loads(data) if data else None
    def apply(name,rev,layer,reject=False):
        ops=[dict(op="setAdjustments",adjustments=[layer])]
        return call(name,"commit","-",payload=dict(projectId="color",sequenceId="seq-1",
            expectedRevision=rev,requestId=name,operations=ops),reject=reject)
    def reopen(name):
        return call(name,"dump-sequence","seq-1")["sequence"]["adjustments"]
    assert call("created","create","color","Color")["ok"]
    layer = dict(id="adj",trackId="V1",begin=5,end=22,enabled=True,transform=transform(effects=lut(True)))
    assert apply("added",0,layer)["ok"]
    saved=reopen("saved")
    assert saved[0]["transform"]["effects"]["cube"]==lut(True)["cube"]
    moved=apply("moved",1,dict(layer,begin=10,end=18,enabled=False))
    value=reopen("trim")[0]
    assert (value["begin"],value["end"],value["enabled"])==(10,18,False)
    assert call("undone","undo",moved["undoToken"],"undo-move")["ok"]
    assert reopen("restored")==saved
    apply("bad-range",3,dict(layer,begin=22),True)
    bad = lut(True)
    bad["cube"] = bad["cube"].replace("LUT_3D_SIZE 2","LUT_3D_SIZE 3")
    apply("bad-identity",3,dict(layer,transform=transform(effects=bad)),True)
    bad["cubeSha"] = hashlib.sha256(bad["cube"].encode()).hexdigest()
    apply("bad-data",3,dict(layer,transform=transform(effects=bad)),True)
    assert reopen("rejected")==saved


def boundaries():
    rows = [track(0,"base"),track(1)]
    baseline = render("stills-before",rows)
    layer = dict(id="adj",trackId="V2",begin=5,end=10,enabled=True,transform=transform(brightness=.25))
    for t in (4,10):
        actual = render("stills-outside-"+str(t),rows,t,[layer])
        assert actual.tobytes()==baseline.tobytes(), (actual.getpixel((40,80)),baseline.getpixel((40,80)))
    disabled = render("stills-disabled",rows,7,[dict(layer,enabled=False)])
    assert disabled.tobytes()==baseline.tobytes()
    on = render("stills-inside",rows,7,[layer])
    assert on.getpixel((40,80))[0]-baseline.getpixel((40,80))[0]>55
    mask = dict(shape="rect",points=[[.1,.2],[.3,.8]],local="alpha")
    clip = track(1,"upper",effects=mask,cropLeft=.12)
    clip["clips"][0]["transform"]["rotationDeg"]=180
    rotated = render("crop-rotated",[track(0,"base"),clip])
    near(rotated.getpixel((256,120)),upper)
    near(rotated.getpixel((64,120)),bottom)
    near(rotated.getpixel((286,120)),bottom)
    for name,points in (("cross",[[.2,.2],[.7,.8],[.2,.8],[.8,.2]]),("short",[[.2,.2],[.5,.5]])):
        render(name,[track(0,"base",effects=dict(shape="path",points=points,local="alpha"))],reject=True)
    bad = dict(mask,shapeKeys=[dict(frame=2,points=[[.1,.2],[.3,.7],[.25,.6]])])
    render("topology",[track(0,"base",effects=bad)],reject=True)


def portrait():
    # A real portrait MOV at 2x. The source-time mask follows a moving square.
    video = root/"motion.mov"
    frames = []
    for n in range(48):
        pic = Image.new("RGB",(180,320),(255,255,255))
        x = 40+2*n
        ImageDraw.Draw(pic).rectangle((x-10,150,x+10,170),fill="red")
        frames.append(pic.tobytes())
    subprocess.run(["ffmpeg","-hide_banner","-loglevel","error","-f","rawvideo","-pix_fmt","rgb24",
                    "-s","180x320","-r","24","-i","pipe:0","-c:v","png",video],
                   input=b"".join(frames),check=True,timeout=30)
    def shape(n):
        return [[(20+2*n)/180,.4],[(60+2*n)/180,.6]]
    fx = dict(shape="rect",local="alpha",points=shape(0),
              shapeKeys=[dict(frame=n,points=shape(n)) for n in (0,47)])
    rows = [track(0,"moving",effects=fx)]
    clip = rows[0]["clips"][0]
    clip["sourceEnd"]=stamp(48)
    clip["speed"]=dict(durationMode="ripple",preservePitch=False,
                       keys=[dict(source=0,speed=2),dict(source=48,speed=2)])
    seq = dict(sequenceId="seq",frameRate=dict(num=24,den=1),width=180,height=320,
               audioSampleRate=48000,audioChannels=2,colorSpace="Rec.709",revision=0,
               audioTracks=[],videoTracks=rows)
    snap = dict(sequence=seq,media=dict(moving=dict(kind="video",hasAudio=False,path=str(video))),
                beginFrame=0,endFrame=24)
    out = root/"portrait.mp4"
    run("portrait","export-snapshot","-",out,payload=snap)
    raw = subprocess.check_output(["ffmpeg","-hide_banner","-loglevel","error","-i",out,
               "-map","0:v:0","-f","rawvideo","-pix_fmt","rgb24","pipe:1"],timeout=30)
    assert len(raw)==24*180*320*3
    for t in range(24):
        center = 40+t*4
        def pixel(x):
            off = ((t*320+160)*180+x)*3
            return tuple(raw[off:off+3])
        r,g,b = pixel(center)
        assert r>210 and max(g,b)<40, (t,center,(r,g,b))
        assert min(pixel(center+15))>210 and max(pixel(center+28))<35, (t,center,pixel(center+15),pixel(center+28))


cases = dict(blend=blend, layers=layers, mask=mask, grade=grade, edit=edit, boundaries=boundaries, portrait=portrait)
for name in sys.argv[3:] or cases:
    cases[name]()
    print("PASS",name,flush=True)
