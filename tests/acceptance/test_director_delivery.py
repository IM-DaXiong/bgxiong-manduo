"""Exercise production checks on disposable copies of an auto-audio acceptance delivery.

Usage: python test_director_delivery.py audit.exe delivery data fresh-directory
Requires local FFmpeg; only the new directory receives output.
"""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def main(exe, delivery, data, output):
    output.mkdir(parents=True, exist_ok=False)
    events = [json.loads(s) for s in (delivery/"events.jsonl").read_bytes().splitlines()]

    def log(name):
        return [e["data"] for e in events if e["event"] == name]

    request, = log("request")
    result, = log("delivery")
    original = delivery/"成片.mp4"
    assert digest(original) == result["sha256"]
    media = delivery/"漫朵工程"/"media"
    source, = media.glob(request["sourceSha256"]+".*")
    assert digest(source) == request["sourceSha256"]
    lines, voices = [], []
    for item in log("alignment"):
        receipt = item["receipt"]
        clip, = media.glob("*"+receipt["sha256"]+".*")
        assert digest(clip) == receipt["sha256"]
        voices.append(dict(path=str(clip), begin=receipt["begin"]))
        lines.append(item["line"])
    assert voices and lines == log("approvedPlan")[0]["lines"]
    assert log("deliveryAudit")[-1]["ok"]
    fps = request["media"]["frameRate"]
    sec = fps["den"]/fps["num"]
    first = log("alignment")[0]["receipt"]
    start, stop = first["begin"]*sec, first["end"]*sec
    seconds = request["media"]["frames"]*sec
    ffmpeg = shutil.which("ffmpeg")
    assert ffmpeg
    faults = {
        "late": ["-c:v","copy","-af","adelay=180:all=1","-t",str(seconds),"-c:a","pcm_s16le"],
        "occluded": ["-vf", f"drawbox=x=iw/8:y=ih/8:w=3*iw/4:h=3*ih/4:color=black:t=fill:enable='between(t,{start},{stop})'",
                     "-c:a","copy","-c:v","libx264","-threads","2","-preset","ultrafast","-crf","15"],
        "missing": ["-c:v","copy","-af",f"volume=0:enable='between(t,{max(0,start-.1)},{stop+.1})'","-c:a","pcm_s16le"],
    }
    for label in ("clean", *faults, "restored"):
        if label in faults:
            render = output/(label+".mov")
            args = [ffmpeg,"-nostdin","-loglevel","error","-n","-threads","2","-i",str(original),
                    "-map","0:v:0","-map","0:a:0",*faults[label],str(render)]
            subprocess.run(args, check=True, timeout=120)
        else:
            render = output/(label+".mp4")
            shutil.copyfile(original,render)
            assert digest(render)==result["sha256"]
        manifest = output/(label+".json")
        job = dict(source=str(source), render=str(render), data=str(data), media=request["media"],
                   lines=lines, voices=voices, sha256=digest(render))
        manifest.write_text(json.dumps(job,ensure_ascii=False),encoding="utf8")
        reply = subprocess.run([exe,manifest],check=True,stdout=subprocess.PIPE,timeout=180)
        (output/(label+".audit.json")).write_bytes(reply.stdout)
        audit = json.loads(reply.stdout)
        assert len(audit["checks"])==len(lines)
        check = audit["checks"][0]
        if label in faults:
            assert not audit["ok"] and audit["issues"] and not check["ok"], label
            if label=="late":
                assert check["video"]["ok"] and not check["audio"]["ok"]
                assert 175<=check["audio"]["delayMs"]<=185, check
            elif label=="occluded":
                assert check["audio"]["ok"] and not check["video"]["ok"]
            else:
                assert check["video"]["ok"] and not check["audio"]["ok"]
                assert check["audio"]["correlation"]<.52
        else:
            assert audit==log("deliveryAudit")[-1], label
        print("PASS",label,audit["ok"],check["issues"],flush=True)
    assert digest(original)==result["sha256"] and digest(source)==request["sourceSha256"]


if __name__=="__main__":
    main(*(Path(arg).resolve() for arg in sys.argv[1:]))
