"""Program samples with two VFR patterns, 24 fps nonzero in-point, audio and 25 fps output."""
from pathlib import Path
import json
import sys
import subprocess
from test_reference_breakdown import McpClient

def run(exe, fixture, out):
    out=Path(out).resolve()
    out.mkdir(parents=True,exist_ok=False)
    fixture=Path(fixture).resolve()
    c=McpClient(str(exe))
    evidence={}
    def invoke(tool,**args):
        result=c.operation("manduo_"+tool,args)
        assert result.get("ok"),(tool,result)
        return result
    def color(rgb):
        bits=tuple(int(x>148) for x in rgb)
        return {(1,0,0):'R',(0,1,0):'G',(0,0,1):'B',(1,1,1):'W',(0,0,0):'K'}.get(bits,'?')
    def clip(i,track,asset,a,b,start,stop,den):
        def tick(pts):
            return dict(pts=pts,timeBase=dict(num=1,den=den))
        return dict(op="insertClip",trackId=track,clipId=i,assetVersionId=asset,
                    timeline=dict(begin=a,end=b),sourceStart=tick(start),sourceEnd=tick(stop))
    try:
        proj=invoke("create_project",path=str(out/"program"),projectId="mixed",frameRate={"num":25,"den":1},width=320,height=180)
        assert proj['frameRate']=={"num":25,"den":1}, proj
        for name,path in [('va','vfr_a.mkv'),('vb','vfr_b.mkv'),('full','source_av.mp4')]:
            invoke('import_asset',assetVersionId=name,mediaPath=str(fixture/path),alias=name)
        edits=[clip("va-clip","V1","va",0,4,0,160,1000),clip("vb-clip","V1","vb",4,8,0,160,1000),
               clip("cfr-clip","V1","full",8,58,24,72,24),clip("audio","A1","full",0,58,0,58,25)]
        invoke("commit_edit",batch=dict(projectId="mixed",sequenceId="seq-1",requestId="mix-timeline",expectedRevision=0,operations=edits))
        indices=[0,1,2,3,4,5,6,7,8,9,31,32,33,34,56,57]
        expected='RGBWRBBW'+'W'*25+'B'*25
        evidence["expected"]=expected
        pf=invoke('review_program_frames',sequenceId="seq-1",frames=indices,maxDimension=320)
        preview={}
        for a in pf["artifacts"]:
            w,h=a['width'],a['height']
            k=3*((h//2)*w+w//2)
            data=Path(a["path"]).read_bytes()[-3*w*h:]
            preview[a["frame"]]=color(data[k:k+3])
        evidence["preview"]=preview
        evidence["expectedPreview"]={k:expected[k] for k in indices}
        path=out/"mixed.mp4"
        exp=invoke("export_job",sequenceId="seq-1",outputPath=str(path),requestId="mix-export")
        assert exp['ok'] and path.exists()
        probe=json.loads(subprocess.check_output(["ffprobe","-v","error","-count_frames","-show_entries","stream=codec_type,duration,nb_read_frames,start_time,avg_frame_rate","-of","json",str(path)]))
        evidence["streams"]=probe['streams']
        samples=subprocess.check_output(["ffmpeg","-nostdin","-v","error","-xerror","-threads","1","-i",str(path),"-vf","crop=4:4:(iw-4)/2:(ih-4)/2","-fps_mode","passthrough","-f","rawvideo","-pix_fmt","rgb24","-"])
        frameColors=''.join(color(samples[i:i+3]) for i in range(0,len(samples),48))
        evidence["output"]=frameColors
        video=next(s for s in probe['streams'] if s['codec_type']=='video')
        audio=next(s for s in probe['streams'] if s['codec_type']=='audio')
        assert video["avg_frame_rate"]=="25/1" and int(video["nb_read_frames"])==58
        assert abs(float(video["duration"])-58/25)<.0001 and abs(float(audio["duration"])-58/25)<1024/48000
        assert preview==evidence["expectedPreview"],evidence
        assert frameColors==expected,evidence
        evidence["passed"]=True
    finally:
        print(json.dumps(evidence))
        (out/"evidence.json").write_text(json.dumps(evidence,indent=2),encoding="utf-8")
        c.close()

if __name__=='__main__':
    run(*sys.argv[1:4])
