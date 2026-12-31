"""Offline PY31 bridge acceptance. Use the native fixture only, never a live Creator host."""
import hashlib, json, subprocess, sys
from pathlib import Path
from array import array
from program_pairs import clip, batch, tracks
from test_python_program import Client, test_env

EXE,FIX,OUT = (Path(v).resolve() for v in sys.argv[1:4])
assert FIX.name=="manduo-audio-fixture.exe" and FIX.is_file()
OUT.mkdir(parents=True,exist_ok=False)
PROJECT=OUT/"project"
CLI=EXE.with_name("manduo-cli.exe")
ENV=dict(test_env(OUT),LOCALAPPDATA=str(OUT),APPDATA=str(OUT),BGXIONG_CREATOR_CLI=str(OUT/"missing.exe"),
         BGXIONG_CREATOR_DATA_ROOT=str(OUT),BGXIONG_CREATOR_READ_ONLY="1",QT_QPA_PLATFORM="offscreen")

def command(*args):
    return subprocess.check_output([str(i) for i in args],env=ENV,timeout=60)

def digest(file):
    return hashlib.sha256(file.read_bytes()).hexdigest()

def bounds(c):
    v=c.native("dump_sequence",sequenceId="seq-1")["sequence"]
    return [(k["assetVersionId"],k["timeline"]["begin"],k["timeline"]["end"]) for k in tracks(v,"V1")]

class Episode(Client):
    # Mirror the local episode bridge's program session. Frozen relative paths are project-bound.
    def __init__(self):
        self.p=subprocess.Popen([EXE,"--profile","full"],cwd=OUT,stdin=-1,stdout=-1,text=True,encoding="utf8",env=ENV)
        self.init()

with Episode() as c:
    bad=c.script("missing","def main(i): pass",{"kind":"project","id":"a"*64})
    assert c.call("read",bad,"failed")["error"]["code"]=="TARGET_MISMATCH"
    assert not PROJECT.exists()
    c.native("create_project",path=str(PROJECT),projectId="a"*64,name="PY31",width=320,height=240,fpsNum=25,fpsDen=1)
    c.refresh()
    versions=[]
    ops=[]
    for n,color in enumerate(("red","blue")):
        name="v"+str(n)
        file=PROJECT/"media"/(name+".mp4")
        command("ffmpeg","-v","error","-f","lavfi","-i",f"color=c={color}:s=320x240:r=25:d=1",
                "-f","lavfi","-i",f"sine=frequency={440*(1+n)}:sample_rate=48000:duration=1",
                "-c:v","libx264","-pix_fmt","yuv420p","-c:a","aac","-ac","2","-ar","48000",file)
        versions.append(dict(assetVersionId=name,sourceNodeId="node-"+name,alias=name,
                             mediaKind="video",relativeMediaPath="media/"+file.name,
                             mediaPath=str(file),durationPts=25,timeBase=dict(num=1,den=25),width=320,height=240,
                             hasAudio=True,audioSampleRate=48000,audioChannels=2,isCurrent=True,playOrder=n+1,stage="completed"))
        ops.append(dict(clip("seg"+str(n),25*n,25*n+25,0),assetVersionId=name))
    snap=dict(schemaVersion=2,projectId="a"*64,canvasKind="segment",canvasId="canvas-test",episodeId="episode-test",
              name="PY31",partial=True,unavailable=[],versions=versions)
    imp=c.native("import_canvas",snapshot=snap,bindProjectMedia=True)
    assert imp["boundProjectMedia"] and imp["imported"]==2,imp
    before=c.native("project_status")["revision"]
    pre=c.native("preview_edit",batch=dict(batch("insert",before,*ops), projectId="a"*64))
    assert bounds(c)==[]
    write=c.native("commit_edit",previewRef=pre["previewRef"])
    expected=[("v0",0,25),("v1",25,50)]
    assert bounds(c)==expected
    undo=c.native("undo",undoToken=write["undoToken"],requestId="undo")
    assert bounds(c)==[]
    redo=c.native("redo",undoToken=undo["undoToken"],requestId="redo")
    assert bounds(c)==expected and redo["revision"]==before+3
    print("PASS target guard, bound project media, preview, commit, undo and redo",before,redo["revision"])

with Client(EXE,OUT,env=ENV) as c:
    c.native("open_project",path=str(PROJECT))
    c.refresh()
    assert bounds(c)==expected
    out=OUT/"cpu.mp4"
    exported=c.native("export_job",sequenceId="seq-1",outputPath=str(out),codec="h264",hwAccel="off",width=320,height=240)
    assert out.is_file(),exported
    proof=c.native("verify_delivery",filePath=str(out),expectedFrames=50)
    assert proof["frames"]==50 and proof["channels"]==2 and proof["audioDecoded"]
    assert all(proof[x+"FrameDecoded"] for x in ["first","mid","last"])
    streams=json.loads(command("ffprobe","-v","error","-count_frames","-show_streams","-of","json",out))["streams"]
    video,audio=[next(x for x in streams if x["codec_type"]==t) for t in ("video","audio")]
    assert video["r_frame_rate"]=="25/1" and video["nb_read_frames"]=="50" and video["codec_name"]=="h264"
    assert audio["channels"]==2 and audio["sample_rate"]=="48000" and audio["codec_name"]=="aac"
    rgb=command("ffmpeg","-v","error","-xerror","-i",out,"-an","-vf","scale=1:1","-pix_fmt","rgb24","-f","rawvideo","-")
    order="".join("R" if r>b+100 else "B" if b>r+100 else "?" for r,g,b in zip(*[iter(rgb)]*3))
    assert order=="R"*25+"B"*25,order
    pcm=array("h",command("ffmpeg","-v","error","-xerror","-i",out,"-vn","-ac","1","-ar","48000","-f","s16le","-"))
    frequencies=[]
    for n in range(2):
        part=pcm[n*48000+4800:n*48000+43200]
        frequencies.append(sum(a<0<=b for a,b in zip(part,part[1:]))/.8)
    print("Decoded",order,frequencies,digest(out))
    assert all(abs(freq-want)<5 for freq,want in zip(frequencies,[440,880])),frequencies
    print("PASS CPU export full video and audio order")

def speech(action,params,host,**extra):
    r=subprocess.run([CLI,"speech",PROJECT,"-"],env=dict(ENV,BGXIONG_CREATOR_CLI=str(host)),timeout=25,
               input=json.dumps(dict(action=action,params=params,**extra)),text=True,encoding="utf8",capture_output=True)
    return json.loads(r.stdout)
for mode in ["offline","incompatible"]:
    service=OUT/"missing.exe" if mode=="offline" else FIX
    subprocess.run([sys.executable,"-B",Path(__file__).with_name("test_program_bridge.py"),CLI,service,OUT,PROJECT,OUT/mode,mode],
                   env=ENV,check=True,timeout=65)
params=dict(kind="tts",prompt="PY31",input=dict(selectionRef="fixture1",target=dict(kind="artifact"),text="甲乙"))
(OUT/"answers.json").write_text(json.dumps({method:{"data":{"ok":True}} for method in ["speech.preflight","generation.quote"]}),encoding="utf8")
for action in ["preflight","quote"]:
    r=speech(action,params,FIX)
    assert r["ok"],r
    message=json.loads((OUT/"programs.jsonl").read_text(encoding="utf8").splitlines()[-1])
    assert message["steps"][0]["args"]["$literal"]==params and message["callContext"]["schemaVersion"]==4
    assert message["steps"][0]["op"]==("speech.preflight" if action=="preflight" else "generation.quote")
    assert "source" not in message and "scriptVersion" not in message and message["catalogRev"]=="fixture"
size=(OUT/"programs.jsonl").stat().st_size
assert not speech("quote",params,FIX,projectId="wrong")["ok"]
assert not speech("generate",params,FIX)["ok"]
assert (OUT/"programs.jsonl").stat().st_size==size
print("PASS native audio preflight and quote fixture, no cross-project or unapproved submission")
