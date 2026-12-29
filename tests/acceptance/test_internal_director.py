"""Local, non-generating checks. Optional delivered directory verifies a separate real GUI run."""
import hashlib
from itertools import combinations, product
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unicodedata


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def rows(path):
    return [json.loads(s) for s in path.read_bytes().splitlines()]


def negative(cli):
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        source = root / "input.mp4"
        source.write_bytes(b"invalid")
        args = dict(source=str(source), output=str(root / "result"), brief="自动配音配乐")
        env = dict(os.environ, BGXIONG_CREATOR_CLI=str(cli), BGXIONG_CREATOR_DATA_ROOT=work)
        for extra, why in [({"chosen": 1}, "只接受"), ({"selection": {}}, "只接受"),
                           ({"brief": ""}, "请选择"), ({"output": work}, "新输出目录"), ({}, "运行时")]:
            run = subprocess.run([cli, "auto-audio"], input=json.dumps(dict(args, **extra)).encode(),
                                 capture_output=True, env=env, timeout=20)
            reply = json.loads(run.stdout.splitlines()[-1])
            assert run.returncode and not reply["ok"] and why in reply["error"], reply
            assert not (root/"result"/"takes").exists()
            if extra:
                assert not (root/"result").exists()
    print("PASS input ownership, no overwrite, missing runtime refused")


def context(sent):
    body, separator, schema = sent["prompt"].rpartition("\nJSON Schema\n")
    assert separator and json.loads(schema)["type"] == "object"
    return json.loads(body.splitlines()[-1])


def verify_window(window, media):
    frames, times, cuts = (window[k] for k in ("frames", "timesMs", "cutBefore"))
    assert len(frames) >= 2 and frames == sorted(set(frames))
    assert 0 <= frames[0] and frames[-1] < media["frames"]
    assert 0 <= window["centerIndex"] < len(frames)
    assert window["center"] == frames[window["centerIndex"]]
    assert len(cuts) == len(frames) and all(type(c) is bool for c in cuts) and not cuts[0]
    num, den = (media["frameRate"][k] for k in ("num", "den"))
    assert times == [(2000*f*den + num)//(2*num) for f in frames]
    for key in ("frameSha256", "detailSha256"):
        if key == "detailSha256" and key not in window:
            continue
        assert len(window[key]) == len(frames)
        assert all(len(h) == 64 and len(bytes.fromhex(h)) == 32 for h in window[key])


def visual_context(sent, request, rules):
    assert sent["model"]
    assert request["source"] not in sent["prompt"] and request["brief"] not in sent["prompt"]
    # An exact preamble and a closed context prevent filename, draft or prior answer leakage.
    prefix = sent["prompt"].rpartition("\nJSON Schema\n")[0].rsplit("\n", 1)[0]
    assert prefix == rules["common"] + "\n" + rules[sent["phase"]]
    return context(sent)


def verify_images(sent, window, request, rules, review=None, excluded=None):
    assert sent["window"] == window
    payload = visual_context(sent, request, rules)
    fields = {key: window[key] for key in ("frames", "timesMs", "cutBefore")}
    fields["center"] = window["centerIndex"] + 1
    if "translation" in window:
        fields["translation"] = window["translation"]
    if review is not None:
        fields.update(wide=review[0], close=review[1])
    if excluded is not None:
        fields["excluded"] = excluded
    frames = window["frames"]
    expected = [dict(frame=f, ms=t, sha256=h, view="full")
                for f, t, h in zip(frames, window["timesMs"], window["frameSha256"])]
    if sent["phase"] in ("inspect", "check") and sent["round"] % 2 == 0 and "detailSha256" in window:
        for i in (0, len(frames)//2, len(frames)-1):
            expected.append(dict(frame=frames[i], ms=window["timesMs"][i],
                                 sha256=window["detailSha256"][i], view="detail"))
        fields["detail"] = True
    assert sent["images"] == expected, (sent["phase"], sent["round"])
    assert payload == fields, (sent["phase"], sent["round"])


def is_priority(observation):
    return observation.get("kind") in ("reveal", "result")


def verify_fact(result, window, wide, close, verdict, rules):
    text, = result["lines"]
    phrase = "".join(text.split())
    assert phrase and not any(word in phrase for word in rules["exclude"])
    frames = window["frames"]
    if len(frames) == 1:
        assert verdict["evidence"] == "direct" and verdict["coverage"] == "covered"
        assert verdict["first"] == verdict["peak"] == verdict["last"] == close["peak"] == 1
        assert is_priority(result) and "measurement" not in result and result["localized"] is True
    if result.get("measurement") == "translation":
        motion = window["translation"]
        rigid = (wide["kind"]=="motion" and motion["alignedError"]<min(2, .10*motion["fixedError"])
                 and verdict["coverage"]!="missed")
        assert rigid or not any(is_priority(v) for v in (wide, close, verdict))
        assert not any(window["cutBefore"]) and result["kind"] == "motion"
        assert 0 <= motion["alignedError"] < motion["fixedError"] * .35
        dx, dy = motion["dxPct"], motion["dyPct"]
        assert max(abs(dx), abs(dy)) >= 2*min(abs(dx), abs(dy))
        axis = ("left" if dx < 0 else "right") if abs(dx) > abs(dy) else ("up" if dy < 0 else "down")
        assert result["axis"] == motion["axis"] == axis
        points = motion["patchXYPercent"]
        assert len(points) == 3 and all(len(p) == 2 and all(0 <= n <= 100 for n in p) for p in points)
        # Positions are rounded individually to whole percentages.
        for c, delta in enumerate((dx, dy)):
            assert abs(points[-1][c] - points[0][c] - delta) <= 1
        direction = 0 if abs(dx) > abs(dy) else 1
        assert all((b[direction]-a[direction])*(dx, dy)[direction] > 0 for a, b in zip(points, points[1:]))
        suffix = rules["direction"][axis]
        if text != rules["feature"] + suffix:
            assert verdict["subject"] == "confirmed" and wide["subject"] == close["subject"]
            assert close["subject"].strip() and len(close["subject"].encode()) <= 24
            assert text == close["subject"] + suffix
        assert result["frame"] == window["center"]
        assert result["firstFrame"] == frames[0] and result["endFrame"] == frames[-1]+1
        return
    assert "measurement" not in result and verdict["claim"]=="visible"
    assert all(verdict[key] == "confirmed" for key in ("subject", "action", "time"))
    assert all(verdict[key] in ("confirmed", "absent") for key in ("object", "qualifier"))
    assert verdict["coverage"] in ("covered", "disproved")
    assert result["kind"] == verdict["kind"] in ("result", "reveal", "interaction", "motion", "pose")
    assert close["kind"] != "unclear"
    assert result["select"] == verdict["select"]
    source, field = verdict["select"].split(".")
    assert field in ("core", "fact") and text == {"wide": wide, "close": close}[source][field]
    first, peak, last = (verdict[key]-1 for key in ("first", "peak", "last"))
    assert 0 <= first <= peak <= last < len(frames) and first <= close["peak"]-1 <= last
    assert not any(window["cutBefore"][first+1:last+1])
    assert result["frame"] == frames[peak] and result["firstFrame"] == frames[first]
    assert result["endFrame"] == frames[last]+1


def verify_localization(story, target, location, final, checks, request, rules, pairs, positions):
    k = location["eventId"]
    sample = location["window"]
    verify_window(sample, request["media"])
    frames = sample["frames"]
    assert location["target"] == target and 6 <= len(frames) <= 18
    assert frames[0] == story["frames"][0] and frames[-1] == story["frames"][-1]
    assert all(sample[key] == story[key] for key in ("coreBegin", "coreEnd"))
    first_round = 100*k + 1
    assert [r for phase, r in pairs if phase == "single" and r//100 == k] == list(
        range(first_round, first_round + len(frames)))
    observations = []
    previous = positions[id(location)]
    for i, frame in enumerate(frames):
        sent, seen = pairs["single", first_round+i]
        assert previous < positions[id(sent)]
        previous = positions[id(sent)]
        single = dict(center=frame, centerIndex=0, frames=[frame], timesMs=[sample["timesMs"][i]],
                      cutBefore=[False], frameSha256=[sample["frameSha256"][i]])
        verify_images(sent, single, request, rules)
        assert set(seen) == {"subject", "change", "kind", "peak", "fact", "core"}
        assert seen["peak"] == 1 and seen["fact"] and seen["core"] and seen["kind"]
        observations.append(dict(seen, index=i+1))

    rank, order = pairs["locate", k]
    assert previous < positions[id(rank)] and rank["images"] == [] and "window" not in rank
    assert visual_context(rank, request, rules) == dict(target=target, observations=observations)
    picks = [order[key] for key in ("first", "second", "third")]
    assert order["reason"] and all(type(i) is int and 0 <= i <= len(frames) for i in picks)
    candidates = list(dict.fromkeys(100*k+i for i in picks if i))
    rounds = [g["round"] for g in checks]
    assert rounds and rounds == candidates[:len(rounds)]
    previous = positions[id(rank)]
    for gate in checks:
        n, result = gate["round"], gate["result"]
        sent, verdict = pairs["confirm", n]
        assert previous < positions[id(sent)] < positions[id(gate)]
        previous = positions[id(gate)]
        single, seen = pairs["single", n]
        verify_images(sent, single["window"], request, rules, (target, seen))
        assert verdict["evidence"] in ("direct", "aftermath", "uncertain")
        assert result["accepted"] == (n == rounds[-1])
        if not result["accepted"]:
            assert result["issues"]
            continue
        verify_fact(result, single["window"], target, seen, verdict, rules)
        assert final["result"] == result and result["localized"] is True
        assert final["round"] == n and final["window"] == single["window"]
    assert previous < positions[id(final)]
    return target, pairs["single", rounds[-1]][1]


def verify_story(log, events, request, pairs):
    policy_file = Path(__file__).resolve().parents[2] / "src/agent/audio/director.zh-CN.json"
    rules = json.loads(policy_file.read_bytes())["plot"]
    media = request["media"]
    scan, = events("coverageScan")
    windows = scan["windows"]
    segments = events("segmentGate")
    decisions = events("eventGate")
    locations = {loc["eventId"]: loc for loc in events("localization")}
    checks = events("frameGate")
    repairs = {item["eventId"]: item for item in events("visualRepair")}
    positions = {id(row["data"]): i for i, row in enumerate(log)}
    schedule, = events("plotSchedule")
    ids = list(range(1, len(windows)+1))
    assert ids and [d["eventId"] for d in decisions] == [s["eventId"] for s in segments] == ids
    assert len(locations) == len(events("localization")) and locations.keys() <= set(ids)
    assert {r for p, r in pairs if p == "locate"} == locations.keys()
    assert {r//100 for p, r in pairs if p == "single"} == locations.keys()
    assert {g["eventId"] for g in checks} == locations.keys()
    assert [(g["eventId"], g["round"]) for g in checks] == [(n//100, n) for p, n in pairs if p == "confirm"]
    assert len(repairs) == len(events("visualRepair")) and repairs.keys() <= set(ids)
    assert list(pairs)[:len(ids)] == [("scan", k) for k in ids]
    expected = {2*k-1 for k in ids} | {2*k for k in repairs}
    for phase, rounds in (("scan", set(ids)), ("inspect", expected), ("check", expected)):
        assert {r for p, r in pairs if p == phase} == rounds
    cursor, valid, evidence = 0, {}, {}
    for story, gate, final in zip(windows, segments, decisions):
        k = gate["eventId"]
        verify_window(story, media)
        assert story["frames"][0] <= cursor == story["coreBegin"] <= story["center"]
        assert story["center"] < story["coreEnd"] <= story["frames"][-1]+1
        cursor = story["coreEnd"]
        assert 0 <= story["strength"] == gate["strength"] <= 255
        sent, wide = pairs["scan", k]
        verify_images(sent, story, request, rules)
        assert 1 <= wide["peak"] <= len(story["frames"])
        peak = story["frames"][wide["peak"]-1]
        first = 2*k-1
        assert gate["round"] == first + int(k in repairs)
        previous = positions[id(sent)]
        assert positions[id(scan)] < previous
        prior_frames = story["frames"]
        important = is_priority(wide)
        for attempt in range(first, gate["round"]+1):
            local, close = pairs["inspect", attempt]
            review, verdict = pairs["check", attempt]
            assert previous < positions[id(local)] < positions[id(review)]
            window = local["window"]
            verify_window(window, media)
            assert set(window["frames"]) - set(prior_frames), (k, attempt, "no new frames")
            verify_images(local, window, request, rules)
            verify_images(review, window, request, rules, (wide, close))
            assert 1 <= close["peak"] <= len(window["frames"])
            important |= is_priority(close)
            if attempt == first:
                assert window["center"] == (peak if is_priority(wide) else story["center"])
            if attempt != gate["round"]:
                repair = repairs[k]
                previous = positions[id(repair)]
                assert positions[id(review)] < previous and repair["reason"] == verdict["reason"]
                # A primary outcome bypasses the grouped retry and goes straight to localization.
                assert not important and not is_priority(repair["previous"])
                assert "measurement" not in repair["previous"]
                assert repair["radiusSeconds"] > 0 and repair["center"] in (peak, story["center"])
                assert pairs["inspect", attempt+1][0]["window"]["center"] == repair["center"]
                assert repair["poseOnly"] == (repair["previous"].get("kind")=="pose" and story["strength"]>0)
                assert repair["poseOnly"] or not repair["previous"]["accepted"] or verdict["coverage"] in ("missed", "uncertain") or (
                    important and not is_priority(repair["previous"]) and verdict["coverage"] != "disproved")
                if repair["previous"]["accepted"]:
                    verify_fact(repair["previous"], window, wide, close, verdict, rules)
                else:
                    assert repair["previous"]["issues"]
                important |= verdict["coverage"] == "missed"
                prior_frames = window["frames"]
        assert gate["window"] == window
        assert positions[id(review)] < positions[id(gate)] < positions[id(final)] < positions[id(schedule)]
        assert gate["strength"] == final["strength"]
        result = gate["result"]
        needs_frame = "measurement" not in result and any(is_priority(v) for v in (wide, close, result))
        assert gate["locate"] is needs_frame and (k in locations) == needs_frame
        if result["accepted"]:
            verify_fact(result, window, wide, close, verdict, rules)
        else:
            assert (k in repairs or needs_frame) and result["issues"]
        if needs_frame:
            target = wide if is_priority(wide) else close
            assert gate["target"] == target
            assert positions[id(gate)] < positions[id(locations[k])]
            attempts = [g for g in checks if g["eventId"] == k]
            evidence[k] = verify_localization(story, target, locations[k], final, attempts,
                                              request, rules, pairs, positions)
        else:
            assert all(gate[key] == final[key] for key in ("round", "window", "result"))
            if important and not is_priority(result) and result.get("measurement") != "translation":
                assert verdict["coverage"] == "disproved"
            evidence[k] = wide, close
        if final["result"]["accepted"]:
            valid[k] = final["result"]
    assert cursor == media["frames"] and valid
    alternates = events("alternateGate")
    assert [a["eventId"] for a in alternates] == [k for phase, k in pairs if phase == "alternate"]
    for alternate in alternates:
        k, result = alternate["eventId"], alternate["result"]
        assert k in valid and is_priority(valid[k])
        original = decisions[k-1]
        window = original["window"]
        wide, close = evidence[k]
        sent, verdict = pairs["alternate", k]
        assert positions[id(decisions[-1])] < positions[id(sent)] < positions[id(alternate)] < positions[id(schedule)]
        excluded, = original["result"]["lines"]
        verify_images(sent, window, request, rules, (wide, close), excluded)
        schema = json.loads(sent["prompt"].rpartition("\nJSON Schema\n")[2])
        candidates = schema["properties"]["select"]["enum"]
        allowed = {f"{name}.{key}" for name, obs in (("wide", wide), ("close", close))
                   for key in ("fact", "core") if obs[key] != excluded}
        assert allowed and set(candidates) == allowed | {"none"} and verdict["select"] in candidates
        if not result["accepted"]:
            assert result["issues"]
            continue
        verify_fact(result, window, wide, close, verdict, rules)
        if all(result[key] == valid[k][key] for key in ("kind", "frame", "firstFrame", "endFrame")):
            # Keep the logged single-line eventGate intact for the original-capacity check.
            valid[k] = dict(valid[k], lines=[excluded, result["lines"][0]])
    return valid, schedule


def wording(text):
    text = unicodedata.normalize("NFKC", text).casefold()
    return "".join(c for c in text if not c.isspace() and not unicodedata.category(c).startswith("P"))


def verify_schedule(schedule, valid, media, alternates):
    order = sorted(valid, key=lambda k: (valid[k]["frame"], k))
    priority = [k for k in order if is_priority(valid[k])]
    assert schedule["priority"] == priority
    seconds = media["frames"] * media["frameRate"]["den"] / media["frameRate"]["num"]
    fps = media["frames"] / seconds
    limit = 1 if seconds < 14 else 2 if seconds < 30 else 3
    choices = {}
    for k, event in valid.items():
        choices[k] = {}
        for text in event["lines"]:
            key = wording(text)
            if key:
                choices[k].setdefault(key, text)
        assert choices[k]
    # Check coverage independently of the director's order and tie-breaks.
    feasible = {}
    required = original_capacity = 0
    for size in range(1, limit+1):
        for ids in combinations(order, size):
            if any(valid[a]["endFrame"] > valid[b]["firstFrame"] or
                   valid[b]["frame"]-valid[a]["frame"] < int(3.5*fps+.5) for a, b in zip(ids, ids[1:])):
                continue
            kinds = [valid[k]["kind"] for k in ids]
            count = sum(k in priority for k in ids)
            required = max(required, count)
            if len({wording(valid[k]["lines"][0]) for k in ids}) == size:
                original_capacity = max(original_capacity, count)
            for keys in product(*(choices[k] for k in ids)):
                if len(set(keys)) == size:
                    plan = tuple((k, choices[k][key]) for k, key in zip(ids, keys))
                    feasible[plan] = (count, kinds.count("interaction"), kinds.count("motion"), kinds.count("pose"))
    assert schedule["options"] and feasible
    best = max(feasible.values())
    assert bool(alternates) == (original_capacity < required)
    assert schedule["coveredCount"] == best[0] == required == schedule["requiredCount"]
    assert len(schedule["options"]) == min(10, sum(rank == best for rank in feasible.values()))
    used, seen = set(), set()
    for index, option in enumerate(schedule["options"], 1):
        assert option["id"] == index
        plan = tuple((line["eventId"], line["text"]) for line in option["lines"])
        assert plan not in seen and plan in feasible and feasible[plan] == best, (plan, best)
        seen.add(plan)
        used.update(k for k, _ in plan)
        for line in option["lines"]:
            fact = valid[line["eventId"]]
            assert all(line[key] == fact[key] for key in ("frame", "firstFrame", "endFrame"))
            assert line["text"] in fact["lines"] and abs(line["sec"] - fact["frame"]/fps) <= .000501
    assert schedule["uncovered"] == [k for k in priority if k not in used]


def verify(root):
    log = rows(root / "events.jsonl")
    assert log[-1]["event"] == "delivery"
    data = log[-1]["data"]
    assert digest(root/"成片.mp4") == data["sha256"]
    assert (root/"漫朵工程"/"project.manduo").is_file()
    request, = (r["data"] for r in log if r["event"] == "request")
    assert digest(Path(request["source"])) == request["sourceSha256"]
    decision = [r["data"] for r in log if r["event"] == "decision"]
    inputs = [r["data"] for r in log if r["event"] == "inference"]
    assert [d["phase"] for d in decision] == [i["phase"] for i in inputs]
    assert decision[0]["phase"] == "plan" and decision[-1]["phase"] == "final"
    assert decision[-1]["result"]["verdict"] == "pass"
    assert all(i["model"] and i["imageSha256"] for i in inputs)
    assert all(len(i["audio"]) == {"final":1,"follow":3}.get(i["phase"],2) for i in inputs[1:])
    def events(name):
        return [r["data"] for r in log if r["event"] == name]
    approved, = events("approvedPlan")
    visual = events("plotInput")
    checked = events("plotDecision")
    assert [(v["phase"], v["round"]) for v in visual] == [(v["phase"], v["round"]) for v in checked]
    pairs = {(v["phase"], v["round"]): (v, c["result"]) for v, c in zip(visual, checked)}
    assert len(pairs) == len(visual)
    trace = [r["event"] for r in log if r["event"] in ("plotInput", "plotDecision")]
    assert trace == ["plotInput", "plotDecision"] * len(pairs)
    assert all(p in ("scan", "inspect", "check", "single", "locate", "confirm", "alternate", "rewrite", "fit")
               for p, _ in pairs)
    valid, schedule = verify_story(log, events, request, pairs)
    verify_schedule(schedule, valid, request["media"], events("alternateGate"))
    gates = events("plotGate")
    assert 2 <= len(gates) <= 4 and gates[-1]["passed"] and not gates[-1]["issues"]
    assert all(not g["passed"] and g["issues"] for g in gates[:-1])
    rewrites = [v["result"] for v in checked if v["phase"]=="rewrite"]
    assert len(rewrites)==len(gates)-1 and checked[-1]["result"]["music"]=="fits"
    assert [g["round"] for g in gates] == list(range(len(gates)))
    assert list(pairs)[-3*len(rewrites):] == [
        pair for n in range(1, len(rewrites)+1)
        for pair in (("rewrite", n), ("fit", 2*n-1), ("fit", 2*n))]
    assert not gates[0]["unresolved"] and gates[0]["priority"] == schedule["priority"]
    assert gates[0]["unverified"] == [x["text"] for x in decision[0]["result"]["lines"]
                                      if not any(x["text"] in event["lines"] for event in valid.values())]
    proposals = [dict(id=o["id"], lines=[[line["sec"], line["text"]] for line in o["lines"]])
                 for o in schedule["options"]]
    for n, choice in enumerate(rewrites, 1):
        proposed = context(pairs["rewrite", n][0])
        assert proposed["options"] == proposals
        if n > 1:
            assert proposed["previous"] == rewrites[n-2] and proposed["issues"] == gates[n-1]["issues"]
        assert 1 <= choice["optionId"] <= len(proposals) and choice["optionId"] == gates[n]["optionId"]
    chosen = rewrites[-1]
    for i,key in enumerate(("scoreA","scoreB")):
        sent, result = pairs["fit",2*len(rewrites)-1+i]
        payload = context(sent)
        assert sent["candidate"]==key and sent["proposal"]==len(rewrites)
        assert result["music"]=="fits" and payload["instrumental"]==chosen[key]
        assert payload["lines"]==approved["lines"] and set(payload)=={"durationSec","lines","instrumental"}
    assert chosen["optionId"]==gates[-1]["optionId"]
    lines = schedule["options"][chosen["optionId"]-1]["lines"]
    final_plan = decision[0]["result"].copy()
    final_plan.update(scene="，".join(x["text"] for x in lines),idea=chosen["idea"],lines=lines,
                      scoreA=chosen["scoreA"],scoreB=chosen["scoreB"])
    assert final_plan==approved
    alignment = events("alignment")
    assert len(alignment)==len(lines)
    for i,(line,placed) in enumerate(zip(lines,alignment)):
        assert placed["line"]==line and placed["receipt"]==data["selections"][i]
        r, fact = placed["receipt"],valid[line["eventId"]]
        assert all(line[key]==fact[key] for key in ("frame","firstFrame","endFrame"))
        assert line["text"] in fact["lines"] and line["firstFrame"]<=line["frame"]<line["endFrame"]
        assert 0<=r["begin"]<=line["frame"]<r["end"]<=request["media"]["frames"]
        timing = [v for v in events("timing") if v["cue"]==placed["cue"]][-1]
        assert timing["line"]==line and timing["cursor"]<=r["begin"]
        assert any(label in timing["allowed"] and start==r["begin"]
                   for label,start in zip("AB",timing["starts"]))
    assert all(d["context"]["lines"] == approved["lines"] for d in inputs[1:])
    follow = [(i,d) for i,d in zip(inputs,decision) if i["phase"]=="follow"]
    assert len(follow)==len(events("speaker"))
    for (i,d), match in zip(follow,events("speaker")):
        assert i["audio"] == [match["anchor"],*match["candidates"]]
        result = match["match"]
        assert i["context"]["match"]==result and result["model"]=="CAMPPlus"
        for k,ok in enumerate(result["eligible"]):
            if not ok:
                assert "AB"[k] not in i["context"]["allowed"]
        assert d["result"]["winner"] in i["context"]["allowed"]
    for index in range(2,len(approved["lines"])+1):
        checked = [pair for pair in follow if len(pair[0]["context"]["previous"])==index-1]
        last = checked[-1][1]["result"]
        assert last["winner"] in ("A","B") and last["reason"+last["winner"]]["同一说话人"]=="一致"
    reports = events("balance")
    assert [r["phase"] for r in reports[:4]]==["beforePreview"]*2+["preview"]*2
    assert all(r["report"]["ok"] for r in reports[2:4])
    assert reports[-1]["phase"]=="timeline" and reports[-1]["report"]["ok"]
    assert len(reports[-1]["report"]["voices"])==len(approved["lines"])
    seq, = events("sequence")
    tracks = {t["trackId"]: t for t in seq["audioTracks"]}
    for name, db in reports[-1]["trackGainDb"].items():
        assert tracks[name]["gainDb"]==db and not tracks[name]["muted"]
    if request["media"]["sourceAudio"]:
        clip, = tracks["A1"]["clips"]
        assert clip["enabled"] and not clip["audio"]["muted"] and clip["assetVersionId"]=="original"
        gain = clip["audio"]["gainDb"] + tracks["A1"]["gainDb"]
        assert abs(gain - reports[-1]["report"]["sourceGainDb"])<1e-5
    assert tracks["A3"]["clips"][0]["audio"]["duck"]
    calls = rows(root/"takes"/"calls.jsonl")
    replies = {r["id"]:r["reply"] for r in calls if "reply" in r}
    selected = []
    tasks = set()
    per_cue = {}
    for record in calls:
        if "arguments" not in record:
            continue
        args = record["arguments"]
        reply = replies[record["id"]]
        assert reply["ok"]
        if args["action"] == "generate":
            p = args["params"]
            assert "selection" not in p and "grantId" not in p
            assert not set(p["input"]) & {"selectionRef","speechModelId"}
            assert not set(p["input"].get("quality", {})) & {"plannerModel","planning"}
            assert reply["data"]["taskId"] not in tasks
            tasks.add(reply["data"]["taskId"])
            per_cue.setdefault(args["cueId"],set()).add(reply["data"]["taskId"])
            if args["cueId"] not in ("voice1","score"):
                anchor, = events("anchor")
                assert anchor["source"]["sha256"]==selected[0]
                assert p["input"]["mode"]==anchor["mode"]
                if anchor["mode"]=="reference_clone":
                    assert p["input"]["reference"]=={"promptText":approved["lines"][0]["text"]}
                    assert "voiceDesign" not in p["input"] and len(anchor["preparedSha256"])==64
        if args["action"] == "select":
            assert reply["reviewer"] == "internalAgent"
            assert {v["taskId"] for v in args["reviews"]}==per_cue[args["cueId"]]
            assert len(args["reviews"]) in (2,4) and all(e["heardRangesMs"] and e["reason"] for e in args["reviews"])
            selected.append(reply["selected"]["sha256"])
    assert len(selected) == 1+len(approved["lines"]) >= 2
    rejected = [x["cue"] for x in events("voiceRejected")]
    assert len(rejected)==len(set(rejected))
    assert len(tasks) == (len(selected)+len(rejected))*2
    assert all(len(v)==(4 if k in rejected else 2) for k,v in per_cue.items())
    assert len(follow)==len(approved["lines"])-1+sum(k!="voice1" for k in rejected)
    assert selected == [r["sha256"] for r in data["selections"]]
    assert set(selected)|{request["sourceSha256"]} == {digest(f) for f in (root/"漫朵工程"/"media").rglob("*") if f.is_file()}
    print("PASS", data["runId"], len(tasks), "takes", len(selected), "placements", len(inputs), "inferences")


if __name__ == "__main__":
    if sys.argv[1] == "--delivery":
        verify(Path(sys.argv[2]))
    else:
        negative(Path(sys.argv[1]).resolve()/"manduo-cli.exe")
