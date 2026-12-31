"""Real MCP inserts, rough cuts, source routing, persistence and exported PCM."""
from array import array
import json
from pathlib import Path
import subprocess
import sys
import tempfile

from test_reference_breakdown import McpClient


TB = {"num": 1, "den": 24}


def ffmpeg(*args):
    return subprocess.run(["ffmpeg", "-v", "error", *args], check=True, stdout=subprocess.PIPE).stdout


def insert(clip, start, track="V1", asset="sound", **kwargs):
    return dict(op="insertClip", clipId=clip, trackId=track, assetVersionId=asset,
                timeline=dict(begin=start, end=start+24), sourceStart=dict(pts=12, timeBase=TB),
                sourceEnd=dict(pts=36, timeBase=TB), **kwargs)


def batch(request, revision, *ops):
    return dict(projectId="episode", sequenceId="seq-1", requestId=request,
                expectedRevision=revision, operations=list(ops))


def main(exe, output):
    Path(output).mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="agent-av-", dir=output)).resolve()
    project = root / "episode"
    source, silent = root / "sound.mp4", root / "silent.mp4"
    ffmpeg("-f", "lavfi", "-i", "color=blue:s=320x180:r=24:d=2", "-f", "lavfi", "-i",
           "sine=f=440:r=48000:d=2", "-c:v", "libx264", "-c:a", "aac", "-ac", "2", source)
    ffmpeg("-i", source, "-an", "-c:v", "copy", silent)
    client = McpClient(exe)

    def call(tool, **kwargs):
        value = client.operation("manduo_" + tool, kwargs)
        assert value["ok"], (tool, value)
        return value

    def dump():
        return call("dump_sequence", sequenceId="seq-1")["sequence"]

    try:
        call("create_project", path=str(project), projectId="episode", name="Episode 1",
             fpsNum=24, fpsDen=1, width=320, height=180)
        for path in (source, silent):
            call("import_asset", assetVersionId=path.stem, alias=path.stem, mediaPath=str(path))
        decisions = [dict(decisionId=str(i), order=i, assetVersionId=asset, sourceInPts=12,
                          sourceOutPts=36, timeBase=TB, pictureOnly=i == 1)
                     for i, asset in enumerate(("sound", "sound", "silent"))]
        plan = call("plan_decisions", decisionsDoc=dict(decisions=decisions), requestId="rough", strict=True)
        assert len(plan["batch"]["operations"]) == len(plan["decisionBindings"]) == 3, plan
        preview = call("preview_edit", planRef=plan["planRef"])
        assert [c["trackId"] for c in preview["changes"]] == ["V1", "A1", "V1", "V1"], preview
        assert dump()["revision"] == 0
        result = call("commit_edit", previewRef=preview["previewRef"])
        assert result["changes"] == preview["changes"] and len(result["newClipIds"]) == 4, result
        assert call("commit_edit", batch=plan["batch"])["receiptId"] == result["receiptId"]
        steps = call("edit_history")["items"]
        assert len(steps) == 3 and len(steps[-1]["changes"]) == 2, steps
        # Occupied target must reject atomically, without redirecting to A2.
        bad = batch("busy", 1, dict(op="editTrack", trackId="A1", action="target", value="1"),
                    insert("over", 0, "V2"))
        for tool in ("manduo_preview_edit", "manduo_commit_edit"):
            rejected = client.operation(tool, {"batch": bad})
            assert not rejected["ok"] and rejected["error"]["code"] == "source_audio_track_unavailable", rejected
        free = call("preview_edit", batch=batch("next-free", 1, insert("over", 0, "V2")))
        assert [c["trackId"] for c in free["changes"]] == ["V2", "A2"], free
        picture = call("preview_edit", batch=batch("picture", 1, insert("cut", 0, "V2", pictureOnly=True)))
        assert [c["trackId"] for c in picture["changes"]] == ["V2"], picture
        assert dump()["revision"] == 1
        ops = batch("manual", 1, insert("normal", 72), insert("muted", 96),
                    dict(op="setAudioParams", clipId="muted",
                         audio=dict(gainDb=0, fadeInFrames=0, fadeOutFrames=0, muted=True)),
                    insert("peer-video", 120), insert("peer-audio", 120, "A1"),
                    insert("linked-video", 144, linkGroupId="explicit"),
                    insert("linked-audio", 144, "A1", linkGroupId="explicit"),
                    dict(op="setTrackLock", trackId="A1", locked=True), insert("routed", 168))
        prev = call("preview_edit", batch=ops)
        done = call("commit_edit", batch=ops)
        assert prev["changes"] == done["changes"], done
        seq = dump()
        client.close()
        client = McpClient(exe)
        call("open_project", path=str(project))
        assert dump() == seq
        video = seq["videoTracks"][0]["clips"]
        audio = [c for t in seq["audioTracks"] for c in t["clips"]]
        assert len(video) == 8 and len(audio) == 6, seq
        assert video[1]["pictureOnly"] and not video[2].get("linkGroupId")
        assert video[5]["pictureOnly"] and audio[3]["clipId"] == "peer-audio"
        assert audio[2]["audio"]["muted"] and audio[-1]["trackId"] == "A2"
        for index in (0, 3, 4, 6, 7):
            v = video[index]
            a, = [c for c in audio if c.get("linkGroupId") == v["linkGroupId"]]
            assert all(a[key] == v[key] for key in ("timeline", "assetVersionId", "sourceStart", "sourceEnd"))
        movie = root / "episode.mp4"
        call("export_job", outputPath=str(movie), overwrite=False)
        pcm = array("f", ffmpeg("-i", movie, "-vn", "-ac", "1", "-ar", "48000", "-f", "f32le", "-"))
        peaks = [max(map(abs, pcm[i*48000+12000:i*48000+36000])) for i in range(8)]
        assert all(peaks[i] < 0.001 for i in (1, 2, 4)), peaks
        assert peaks[0] > 0.01 and all(0.85 < peaks[i]/peaks[0] < 1.15 for i in (3, 5, 6, 7)), peaks
        (root / "sequence.json").write_text(json.dumps(seq, indent=2), encoding="utf8")
        print("PASS agent AV pairs, manual routing, mute, reload, exported peaks", peaks, root)
    finally:
        client.close()


if __name__ == "__main__":
    main(*sys.argv[1:])
