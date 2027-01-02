"""Plan one non-ripple replacement from a full sequence dump and an explicit card list."""
import argparse
import json
from pathlib import Path
import sys

from map_timeline import rate


def plan(dump, spec):
    body = dump.get("output", dump)
    seq = body.get("sequence", body)
    project = spec["projectId"]
    if not project or any(x.get("projectId", project) != project for x in (body, seq)):
        raise ValueError("Project mismatch")
    if (seq["sequenceId"], seq["revision"]) != (spec["sequenceId"], spec["expectedRevision"]):
        raise ValueError("Sequence changed")
    fps = seq["frameRate"]
    rate(fps)
    base = {"num": fps["den"], "den": fps["num"]}
    tracks = {t["trackId"]: t for t in seq["videoTracks"]}
    ids = set(spec["removeClipIds"])
    if len(ids) != len(spec["removeClipIds"]):
        raise ValueError("Duplicate old clip")
    existing = set()
    keep = {}
    operations = []
    first, last = spec["begin"], spec["end"]
    if type(first) is not int or type(last) is not int or not 0 <= first < last:
        raise ValueError("Invalid replacement interval")
    for tid, track in tracks.items():
        keep[tid] = []
        for c in track["clips"]:
            cid = c["clipId"]
            existing.add(cid)
            a, b = c["timeline"]["begin"], c["timeline"]["end"]
            if cid not in ids:
                keep[tid].append((a, b))
                continue
            if (track.get("locked") or not c.get("pictureOnly") or c.get("linkGroupId")
                    or not first <= a < b <= last):
                raise ValueError(f"Not an isolated picture in range: {cid}")
            operations.append({"op": "deleteClip", "clipId": cid})
            ids.remove(cid)
    if ids:
        raise ValueError("Unknown video clip in removal list")
    existing.update(c["clipId"] for t in seq.get("audioTracks", []) for c in t["clips"])
    cursor = first
    for card in spec["cards"]:
        tid, cid = card["trackId"], card["clipId"]
        a, b = card["begin"], card["end"]
        if type(a) is not int or type(b) is not int or a != cursor or not a < b <= last:
            raise ValueError("Card coverage must be contiguous and ordered")
        if not cid or cid in existing or not card["assetVersionId"]:
            raise ValueError("Missing asset or non-unique clip identity")
        if tid not in tracks or tracks[tid].get("locked") or tracks[tid].get("hidden"):
            raise ValueError(f"Unavailable video track: {tid}")
        if any(x < b and a < y for x, y in keep[tid]):
            raise ValueError(f"Would cover an existing clip on {tid}")
        operations.append(dict(op="insertClip", pictureOnly=True, clipId=cid, trackId=tid,
                               assetVersionId=card["assetVersionId"], timeline=dict(begin=a, end=b),
                               sourceStart=dict(pts=0, timeBase=base),
                               sourceEnd=dict(pts=b-a, timeBase=base)))
        existing.add(cid)
        cursor = b
    if cursor != last:
        raise ValueError("Incomplete coverage")
    return dict(projectId=project, sequenceId=seq["sequenceId"], expectedRevision=seq["revision"],
                requestId=spec["requestId"], operations=operations)


def verify(before, spec, after, workspace):
    """Check the original edit against fresh dump and list_workspaces readbacks."""
    batch = plan(before, spec)
    old = before.get("output", before)
    old = old.get("sequence", old)
    new = after.get("output", after)
    new = new.get("sequence", new)
    if (new["sequenceId"] != batch["sequenceId"] or new["revision"] != old["revision"] + 1
            or old["frameRate"] != new["frameRate"] or old["audioTracks"] != new["audioTracks"]):
        raise ValueError("Unexpected revision, sequence, rate or audio changes")
    windows = workspace.get("output", workspace)["workspaces"]
    matches = [w for w in windows if w["projectId"] == spec["projectId"]
               and w["sequenceId"] == new["sequenceId"]
               and w["workspaceId"] == spec["workspaceId"]]
    if len(matches) != 1 or matches[0]["revision"] != new["revision"]:
        raise ValueError("Project or workspace revision mismatch. Inspect receipt before any retry.")
    expected = {(t["trackId"], c["clipId"]): c for t in old["videoTracks"] for c in t["clips"]}
    for op in batch["operations"]:
        if op["op"] == "insertClip":
            expected[op["trackId"], op["clipId"]] = {k: v for k, v in op.items() if k != "op"}
    removed = set(spec["removeClipIds"])
    for t in new["videoTracks"]:
        for c in t["clips"]:
            prior = expected.pop((t["trackId"], c["clipId"]), None)
            if (not prior or c["clipId"] in removed
                    or any(c.get(k) != v for k, v in prior.items())):
                raise ValueError("Unexpected video edit: " + c["clipId"])
    if {cid for _, cid in expected} != removed:
        raise ValueError("Missing video clips")
    if matches[0]["displayedRevision"] != new["revision"]:
        raise ValueError("Saved, display pending. Refresh workspace status, do not resubmit.")
    return dict(verified=True, revision=new["revision"], cardCount=len(spec["cards"]))


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("dump", type=Path)
    p.add_argument("spec", type=Path)
    p.add_argument("--verify", nargs=2, type=Path, metavar=("NEW_DUMP", "WORKSPACES"))
    args = p.parse_args()
    try:
        fn = verify if args.verify else plan
        paths = [args.dump, args.spec] + (args.verify or [])
        result = fn(*(json.loads(path.read_text(encoding="utf-8-sig")) for path in paths))
    except (OSError, ValueError, KeyError, TypeError, AttributeError, ZeroDivisionError) as e:
        p.error(str(e))
    sys.stdout.buffer.write((json.dumps(result, ensure_ascii=False) + "\n").encode())
