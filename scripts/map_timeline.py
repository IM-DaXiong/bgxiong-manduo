"""Map source speech timestamps through edits in a full manduo_dump_sequence result."""
import argparse
from bisect import bisect_left
from fractions import Fraction
import json
from pathlib import Path
import sys


def rate(value):
    ratio = Fraction(value["num"], value["den"])
    if ratio <= 0:
        raise ValueError("Expected a positive rate or time base")
    return ratio


def source_time(value):
    return value["pts"] * rate(value["timeBase"])


def map_timeline(dump, track_id, asset=None, points=None):
    """Input seconds are source-relative. Return every containing frame, in timeline order."""
    body = dump.get("output", dump)
    seq = body.get("sequence", body)
    tracks = [t for t in seq.get("audioTracks", []) + seq.get("videoTracks", [])
              if t["trackId"] == track_id]
    if len(tracks) != 1 or not isinstance(tracks[0].get("clips"), list):
        raise ValueError(f"Need a full dump with one track matching {track_id}")
    track = tracks[0]
    fps = rate(seq["frameRate"])
    result = dict(sequenceId=seq["sequenceId"], revision=seq["revision"], trackId=track_id,
                  frameRate=seq["frameRate"], muted=track.get("muted", False),
                  hidden=track.get("hidden", False), gaps=[], overlaps=[], groups=[])
    clips = sorted(track["clips"], key=lambda c: c["timeline"]["begin"])
    if points is not None and (not asset or not isinstance(points, list)):
        raise ValueError("Supply --asset and an array of seconds or {id, seconds} points")
    if asset and not any(c["assetVersionId"] == asset for c in clips):
        raise ValueError(f"No {asset} on track {track_id}")

    # Index input points once. The same source span can occur many times, in any order.
    hits = []
    index = []
    for i, point in enumerate(points or []):
        if not isinstance(point, dict):
            point = {"seconds": point}
        seconds = Fraction(str(point["seconds"]))
        index.append((seconds, i))
        hits.append(dict(id=point.get("id", i), seconds=point["seconds"], frames=[]))
    index.sort()
    if points is not None:
        result["points"] = hits

    frontier = 0
    groups = result["groups"]
    for clip in clips:
        if not clip.get("enabled", True):
            continue
        begin, end = clip["timeline"]["begin"], clip["timeline"]["end"]
        start, stop = source_time(clip["sourceStart"]), source_time(clip["sourceEnd"])
        if not (isinstance(begin, int) and isinstance(end, int) and 0 <= begin < end
                and start < stop):
            raise ValueError(f"Invalid interval in {clip['clipId']}")
        if clip.get("speed") is not None:
            raise ValueError(f"Speed curve requires the native speed map: {clip['clipId']}")
        if begin > frontier:
            result["gaps"].append([frontier, begin])
        if begin < frontier:
            result["overlaps"].append([begin, min(end, frontier)])
        frontier = max(frontier, end)

        version = clip["assetVersionId"]
        # A group is a layout convenience. Never interpolate across a removed pause.
        if not groups or groups[-1]["assetVersionId"] != version or groups[-1]["end"] != begin:
            groups.append(dict(assetVersionId=version, begin=begin, clips=[]))
        groups[-1]["end"] = end
        groups[-1]["clips"].append(dict(clipId=clip["clipId"], begin=begin, end=end,
                                        sourceSeconds=[str(start), str(stop)]))

        if asset == version:
            left = bisect_left(index, (start,))
            right = bisect_left(index, (stop,))
            for seconds, i in index[left:right]:
                frame = begin + (seconds - start) * (end - begin) // (stop - start)
                hits[i]["frames"].append(frame)
    for point in hits:
        point["frames"].sort()
    result["endFrame"] = frontier
    result["endSeconds"] = str(frontier / fps)
    return result


def read_json(path):
    return json.loads(Path(path).read_text(encoding="utf-8-sig"))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("dump", help="Full sequence JSON, or - for stdin")
    p.add_argument("--track", required=True, help="Track ID, e.g. A1")
    p.add_argument("--asset", help="Asset version ID for --points")
    p.add_argument("--points", help='JSON array of seconds or {"id": ..., "seconds": ...} objects')
    p.add_argument("--output", type=Path, help="Write to a new JSON file instead of stdout")
    args = p.parse_args()
    try:
        dump = json.load(sys.stdin) if args.dump == "-" else read_json(args.dump)
        points = read_json(args.points) if args.points else None
        if args.points and points is None:
            p.error("--points must contain an array")
        mapped = map_timeline(dump, args.track, args.asset, points)
        data = json.dumps(mapped, ensure_ascii=False, separators=(",", ":")) + "\n"
        if args.output:
            with args.output.open("x", encoding="utf-8") as f:
                f.write(data)
        else:
            sys.stdout.buffer.write(data.encode("utf-8"))
    except (OSError, ValueError, TypeError, AttributeError, KeyError, ZeroDivisionError) as exc:
        p.error(f"Cannot map dump: {exc}")


if __name__ == "__main__":
    main()
