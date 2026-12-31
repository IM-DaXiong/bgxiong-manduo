"""Real original-vs-fixed shot tests with an isolated dual-track source and a true client."""
import json
import subprocess
import sys
from pathlib import Path

from test_reference_breakdown import McpClient, make_color_concat_mp4


def exercise(mcp_exe, sample, out_dir):
    out_dir = Path(out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    if sample == "-":
        sample = out_dir / "five.mp4"
        make_color_concat_mp4(sample, [("0xFF0000", 2), ("0xFFFFFF", 3), ("0x0000FF", 3),
                                      ("0x00FF00", 3), ("0xFF00FF", 4)], fps=25)
    dual = out_dir / "dual.mkv"
    subprocess.check_call([
        "ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-threads", "1",
        "-i", str(sample), "-f", "lavfi", "-i", "anullsrc=r=48000:cl=mono:d=15",
        "-f", "lavfi", "-i", "sine=frequency=370:sample_rate=48000:duration=15",
        "-map", "0:v", "-map", "1:a", "-map", "2:a", "-c:v", "copy", "-c:a", "pcm_s16le",
        str(dual)
    ])
    c = McpClient(str(mcp_exe))
    try:
        project = out_dir / "project"
        assert c.operation("manduo_create_project", {"path": str(project), "projectId": "review-cuts"})["ok"]
        for asset, src in [("v", dual), ("other", sample)]:
            assert c.operation("manduo_import_asset", {"mediaPath": str(src), "assetVersionId": asset, "alias":asset})["ok"]

        def start(request, *items):
            return c.operation("manduo_shot_analysis_start", {"requestId": request, "items":list(items)})

        def read(ref, view="shots", revision=0):
            result = c.operation("manduo_shot_analysis_read", {"analysisRef":ref,"revision":revision,"view":view})
            assert result["ok"], result
            return result["items"]

        def change(ref, rev, *actions):
            return c.operation("manduo_shot_analysis_revise", {"analysisRef": ref,"baseRevision":rev,
                                                        "requestId":f"revision-{rev}","actions":list(actions)})

        base = {"assetVersionId":"v", "itemId":"v","audioTrack":0}
        other = {"assetVersionId":"other","itemId":"other"}
        alt = dict(base, audioTrack=1)
        ref = start("base",base,other)["analysisRef"]
        before = read(ref)
        first = before[0]
        lo, hi = first["inFrame"],first["outFrame"]
        split = (hi + lo) // 2
        lock = hi - 1
        assert split > lo and hi - split > 1
        assert change(ref,1,{"op":"lock_frame","shotId":"v-001","role":"representative","frame":lock})["ok"]
        exp = c.operation("manduo_shot_frames_export",{"analysisRef":ref,"revision":2,"shotIds":["v-001"],
            "roles":["representative"],"format":"png"})
        assert exp["ok"] and exp["frames"], exp
        actual = exp["frames"][0]["frame"]
        edit = {"op":"split_shot","shotId":"v-001","splitFrame":split}
        assert change(ref,2,edit)["ok"]
        result = change(ref,2,edit)
        shots = {s["shotId"]:s for s in read(ref) if not s["tombstone"]}
        left, right = shots["v-001a"],shots["v-001b"]
        checks = {
            "lock":actual == lock,
            "splitPts":left["outPts"] == right["inPts"] and left["outPts"] != first["outPts"],
            "splitLocks":not left["manualLocks"] and [x["frame"] for x in right["manualLocks"]] == [lock],
            "splitFrames":all(s["inFrame"]<=f["frame"]<s["outFrame"] for s in [left,right] for f in s["frames"]),
            "splitPacing":len(read(ref,"audio")[0]["shotPacing"]) == len([s for s in shots.values() if s["itemId"]=="v"]),
            "replay":result.get("idempotentReplay") is True,
            "history":read(ref,revision=1)==before,
        }
        result=change(ref,3,{"op":"merge_shots","leftShotId":"v-001a","rightShotId":"v-001b"})
        merged=next(s for s in read(ref) if s["shotId"]=="v-001a+v-001b")
        checks["merge"] = (result["ok"] and merged["inPts"]==first["inPts"] and merged["outPts"]==first["outPts"]
                           and [x["frame"] for x in merged["manualLocks"]] == [lock])
        for key, action in [
            ("crossSource",{"op":"merge_shots","leftShotId":"v-001","rightShotId":"other-002"}),
            ("nonAdjacent",{"op":"merge_shots","leftShotId":"v-001","rightShotId":"v-003"}),
            ("beyondEnd",{"op":"lock_frame","shotId":"v-001","role":"representative","frame":hi}),
        ]:
            case = start(key,base,other)["analysisRef"]
            res=change(case,1,action)
            summary=c.operation("manduo_shot_analysis_read",{"analysisRef":case,"view":"summary"})
            checks[key]=not res["ok"] and summary["revision"]==1

        scope=dict(alt,sourceInFrame=split,sourceOutFrame=hi,includeEvents=True)
        section=start("section",scope)["analysisRef"]
        event = read(section, "events")[0]
        audio=read(section,"audio")[0]["audio"]
        checks["selectedAudio"]=audio.get("peakLevel",0)>0.04 and read(ref,"audio",1)[0]["audio"]["peakLevel"]<0.001
        checks["streamIndex"] = audio.get("selectedStreamIndex") == audio["tracks"][1]["streamIndex"]
        checks["audioScope"] = audio.get("startSec") == split/25 and audio.get("endSec") == hi/25
        checks["eventScope"]=event["startSec"]>0 and event["endSec"]<=float(hi)/25+0.003
        checks["differentParams"]=not start("section",dict(scope,audioTrack=0))["ok"]
        multi=start("dual",base,dict(alt,itemId="voice"))
        checks["dualAudio"]=[x["status"] for x in multi["items"]]==["ok","ok"]
        empty=start("empty",dict(base,sourceInFrame=1,sourceOutFrame=1))
        checks["empty"]=not empty["ok"] or empty["items"][0]["status"]=="failed"
        checks["missingTrack"] = start("missing", dict(base, audioTrack=12))["items"][0]["status"] == "failed"
        invalid = c.operation("manduo_shot_frames_export", {"analysisRef":section,"itemId":"v","explicitFrames":[hi]})
        checks["invalidExplicit"] = not invalid["ok"]
        conflict = change(ref, 3, {"op":"set_label","shotId":"v-001a+v-001b","review":"approved"})
        checks["requestConflict"] = not conflict["ok"] and conflict["code"] == "request_conflict"
        atomic = change(ref, 4, {"op":"set_label","shotId":"v-001a+v-001b","label":"tentative"},
                        {"op":"split_shot","shotId":"v-001a+v-001b","splitFrame":hi})
        checks["atomic"] = not atomic["ok"] and all("label" not in s for s in read(ref))
        evidence = {"checks":checks, "lock":[lock,actual], "split":[left["outPts"],right["inPts"]],
                    "requestedFrames":[split,hi], "events":[event["startSec"],event["endSec"]],
                    "peak":audio.get("peakLevel"), "tracks":audio["tracks"]}
        print(json.dumps(evidence,ensure_ascii=False))
        (out_dir/"evidence.json").write_text(json.dumps(evidence,indent=2),encoding="utf8")
        assert all(checks.values()), [key for key in checks if not checks[key]]
    finally:
        c.close()


if __name__ == "__main__":
    exercise(*sys.argv[1:4])
