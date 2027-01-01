"""Local, non-generating checks. Optional delivered directory verifies a separate real GUI run."""
import hashlib
from itertools import combinations, product
import json
import os
import re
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


def verify_images(sent, window, request, rules, **extra):
    assert sent["window"] == window
    payload = visual_context(sent, request, rules)
    fields = {key: window[key] for key in ("frames", "timesMs", "cutBefore")}
    fields["center"] = window["centerIndex"] + 1
    if "translation" in window:
        fields["translation"] = window["translation"]
    fields.update(extra)
    frames = window["frames"]
    phase = sent["phase"]
    view, hashes, indices = "full", window["frameSha256"], range(len(frames))
    if phase == "contact":
        view, hashes = "detail", window["detailSha256"]
        fields["crop"] = window["crop"]
        for pos, size in (("x", "width"), ("y", "height")):
            assert 0 <= window["crop"][pos] < 1 and 0 < window["crop"][size] <= 1
            assert window["crop"][pos] + window["crop"][size] <= 1.000001
    if phase in ("boundary", "focus", "challenge", "revise"):
        mid = window["centerIndex"]
        assert frames[mid-1:mid+2] == [window["center"]+d for d in (-1, 0, 1)]
        indices = {"boundary": [0, len(frames)-1], "focus": [mid-1, mid, mid+1], "challenge": [mid], "revise": [mid-1, mid, mid+1]}[phase]
        fields["shown"] = [i+1 for i in indices]
    expected = [dict(frame=frames[i], ms=window["timesMs"][i], sha256=hashes[i], view=view)
                for i in indices]
    assert sent["images"] == expected, (sent["phase"], sent["round"])
    assert payload == fields, (sent["phase"], sent["round"])


def is_priority(observation):
    return observation.get("kind") in ("reveal", "result", "interaction")


def verify_fact(result, window, wide, close, verdict, rules):
    text, = result["lines"]
    phrase = "".join(text.split())
    assert phrase and not any(word in phrase for word in rules["exclude"])
    frames = window["frames"]
    assert len(frames) >= 3 and not result.get("localized")
    if result.get("measurement") == "translation":
        motion = window["translation"]
        rigid = (wide["kind"]=="motion" and motion["alignedError"]<min(2, .10*motion["fixedError"])
                 and verdict["coverage"]!="missed")
        assert rigid or not any(v["kind"] in ("result", "reveal") for v in (wide, close, verdict))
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


def verify_states(story, wide, location, request, rules, pairs, positions):
    k = location["eventId"]
    sample = location["window"]
    verify_window(sample, request["media"])
    frames = sample["frames"]
    assert frames[0] == story["frames"][0] and frames[-1] == story["frames"][-1]
    assert 6 <= len(frames) <= 13
    assert all(sample[key] == story[key] for key in ("coreBegin", "coreEnd"))
    first = 100*k + 1
    assert [r for phase, r in pairs if phase == "state" and r//100 == k] == list(range(first, first+len(frames)))
    observations = []
    previous = positions[id(location)]
    for i, frame in enumerate(frames):
        sent, seen = pairs["state", first+i]
        assert previous < positions[id(sent)]
        previous = positions[id(sent)]
        single = dict(center=frame, centerIndex=0, frames=[frame], timesMs=[sample["timesMs"][i]],
                      cutBefore=[False], frameSha256=[sample["frameSha256"][i]])
        verify_images(sent, single, request, rules)
        assert set(seen) == {"item", "holder", "phase", "visible"}
        assert seen["holder"] in ("main", "other", "shared", "free", "unclear")
        assert seen["phase"] in ("active", "trace", "stable", "unclear")
        observations.append(dict(seen, index=i+1, frame=frame, cutBefore=sample["cutBefore"][i]))
    sent, findings = pairs["discover", k]
    assert previous < positions[id(sent)] and sent["images"] == [] and "window" not in sent
    assert visual_context(sent, request, rules) == dict(overview=wide, observations=observations)
    assert findings["reason"]
    for item in findings["relations"] + findings["effects"]:
        assert 1 <= item["index"] <= len(frames) and 1 <= item["other"] <= len(frames)
        assert item["change"]
    return observations


def verify_transition(gate, proposal, verdict, rules):
    window, result = gate["window"], gate["result"]
    assert set(proposal) == {"before", "after", "visible", "stage", "text", "verb"}
    if not result["accepted"]:
        assert result["issues"]
        return
    frame, middle = window["center"], window["centerIndex"]
    assert window["frames"][middle-1:middle+2] == [frame-1, frame, frame+1]
    assert proposal["stage"] == "active" and verdict["evidence"] == "direct"
    assert proposal["before"] != proposal["after"] and verdict["transition"] == "changed"
    assert verdict["coverage"] == "covered" and verdict["claim"] == "visible"
    assert all(verdict[key] == "confirmed" for key in ("subject", "action", "object", "time"))
    assert verdict["qualifier"] in ("confirmed", "absent")
    assert result["localized"] is True
    assert result["kind"] in (("interaction",) if gate["channel"] == "relation" else ("result", "reveal"))
    assert result["frame"] == result["firstFrame"] == frame == result["endFrame"]-1
    text, = result["lines"]
    assert text == proposal["text"] and result["action"] == proposal["verb"]
    assert result["action"] and result["action"] in text
    assert not any(word in "".join(text.split()) for word in rules["exclude"])


def verify_exchanges(events, observations, request, rules, pairs, positions):
    exchanges = {g["segment"]: g for g in events("exchangeGate")}
    assert len(exchanges) == len(events("exchangeGate"))
    for phase in ("sequence", "support"):
        assert {n for p, n in pairs if p == phase} == exchanges.keys()
    for k, states in observations.items():
        contact = pairs["contact", k][1]
        detail = pairs["contact", k][0]["window"]
        frames = detail["frames"]
        active = [o for o in states if frames[0] <= o["frame"] <= frames[-1]]
        participant = any(o["holder"] in ("shared", "other") or re.search(rules["participant"], o["visible"])
                          for o in active)
        need = contact["relation"] == "transfer" or (contact["before"] != contact["after"] and participant)
        assert (k in exchanges) == (need and len(frames) == 5 and not any(detail["cutBefore"]))
        if k not in exchanges:
            continue
        gate = exchanges[k]
        assert gate["round"] == -k and gate["window"] == detail
        previous = positions[id(pairs["contact", k][0])]
        for phase in ("sequence", "support"):
            sent, answer = pairs[phase, k]
            assert previous < positions[id(sent)] < positions[id(gate)]
            previous = positions[id(sent)]
            assert sent["window"] == detail and visual_context(sent, request, rules) == {}
            assert sent["sources"] == [dict(frame=f, sha256=h) for f, h in zip(frames, detail["detailSha256"])]
            image, = sent["images"]
            assert image["view"] == "strip" and len(bytes.fromhex(image["sha256"])) == 32
            assert image["label"] == ("F1 F2 F3 F4 F5" if phase == "sequence" else "")
        sent, sequence = pairs["sequence", k]
        support = pairs["support", k][1]
        assert sent["images"][0]["sha256"] == image["sha256"]
        result = gate["result"]
        if not result["accepted"]:
            assert result["issues"] and "lines" not in result
            continue
        assert participant and sequence["kind"] == "transfer" and 2 <= sequence["moment"] <= 4
        assert all(support[key] == "yes" for key in ("same", "touch", "receive", "release"))
        assert result["kind"] == "interaction" and result["localized"]
        assert (result["firstFrame"], result["endFrame"]) == (frames[1], frames[3]+1)
        point = result["frame"]
        assert point == frames[sequence["moment"]-1]
        assert result["action"] == rules["receiveVerb"]
        text, = result["lines"]
        assert text.startswith(result["action"]) and not any(s in text for s in rules["exclude"])
        name = text[len(result["action"]):]
        assert name and name not in rules["noItem"]
        held = [o["frame"] for o in active if o["item"] == name and o["holder"] in ("main", "other")]
        assert min(held) < point < max(held)
        ranks = {}
        for noun in {o["item"] for o in active} - set(rules["noItem"]):
            if any(word in "".join(noun.split()) for word in rules["exclude"]):
                continue
            hits = [o["frame"] for o in active if o["item"] == noun and o["frame"] != point
                    and o["holder"] in ("main", "other")]
            if hits and min(hits) < point < max(hits):
                overlap = any(frames[1] <= o["frame"] <= frames[3] and o["holder"] == "shared"
                              and o["item"] == noun for o in active)
                corroborated = overlap and support["item"] == noun and any(
                    noun in contact[side] for side in ("before", "after"))
                ranks[noun] = (len(hits), corroborated)
        assert [noun for noun in ranks if ranks[noun] == max(ranks.values())] == [name]
        scene = pairs["inspect", k][1]
        assert sequence["item"] not in rules["noItem"]
        assert sequence["item"] in {s["item"] for s in active} or any(
            sequence["item"] in scene[key] for key in ("before", "after", "fact", "core"))
    return {k for k, g in exchanges.items() if g["result"]["accepted"]}


def missing_result(target, boundary, proposed):
    if not isinstance(target, str):
        return []
    after = proposed["after"]
    return [part for i in range(len(after)-1) if (part := after[i:i+2]).isalpha()
            and part in target and part in boundary["after"] and part not in boundary["before"]
            and part not in proposed["text"]]


def verify_nominations(events, observations, request, rules, pairs, positions):
    confirmed = verify_exchanges(events, observations, request, rules, pairs, positions)
    repairs = {r["round"]: r for r in events("resultRepair")}
    assert len(repairs) == len(events("resultRepair")) and repairs.keys() == {n for p, n in pairs if p == "revise"}
    leads, checks = events("nomination"), events("frameGate")
    rounds = list(range(1, len(checks)+1))
    assert [g["round"] for g in checks] == rounds
    for phase in ("boundary", "focus", "challenge"):
        assert [r for p, r in pairs if p == phase] == rounds
    corrections = {r["round"]: r for r in events("visualRepair")}
    assert len(corrections) == len(events("visualRepair"))
    for k in observations:
        required = {lead["channel"] for lead in leads if lead["segment"] == k and lead["required"]}
        if k in confirmed:
            required.add("relation")
        if k not in confirmed and pairs["check", k][1]["coverage"] == "missed":
            assert any(lead["segment"] == k for lead in leads)
        findings = pairs["discover", k][1]
        if pairs["contact", k][1]["relation"] == "transfer":
            assert "relation" in required
        for channel in ("relation", "effect"):
            if findings[channel+"s"]:
                assert channel in required
        for view in (pairs["scan", k][1], pairs["inspect", k][1]):
            if is_priority(view):
                assert ("relation" if view["kind"] == "interaction" else "effect") in required
    media = request["media"]
    seconds = media["frames"]*media["frameRate"]["den"]/media["frameRate"]["num"]
    radius = int(1.3*media["frames"]/seconds+.5)
    shift = max(1, int(.12*media["frames"]/seconds+.5))
    handled = []
    for lead, following in zip(leads, leads[1:] + events("plotSchedule")):
        k, channel, indices = lead["segment"], lead["channel"], lead["indices"]
        states = observations[k]
        assert channel in ("relation", "effect") and 1 <= len(indices) <= 3
        centers = lead["centers"]
        assert len(indices) == len(centers) == len(set(centers)) and lead["target"]
        assert centers[0] == states[indices[0]-1]["frame"]
        assert positions[id(pairs["contact", k][0])] < positions[id(lead)]
        if isinstance(lead["target"], dict):
            start, stop = lead["target"]["from"], lead["target"]["to"]
            assert channel == "relation" and start in states and stop in states
            assert {start["holder"], stop["holder"]} == {"main", "other"}
            assert start["index"] < stop["index"]
            assert stop["frame"]-start["frame"] <= int(1.7*media["frames"]/seconds+.5)
            assert not any(o["cutBefore"] for o in states[start["index"]:stop["index"]])
        else:
            proposed = [item["change"] for item in pairs["discover", k][1][channel+"s"]]
            contact = pairs["contact", k][1]
            if channel == "relation" and contact["relation"] == "transfer":
                proposed.append(contact["change"])
            proposed.extend(pairs[phase, k][1]["fact"] for phase in ("scan", "inspect"))
            proposed.extend(o["visible"] for o in states if o["phase"] == "active")
            assert lead["target"] in proposed
        for index, center in zip(indices, centers):
            assert 1 <= index <= len(states) and not any(s["cutBefore"] for s in states[index-1:index+1])
            assert 0 < center < media["frames"] - 1
            assert center >= states[0]["frame"] if index == 1 else center > states[index-2]["frame"]
            assert center <= states[-1]["frame"] if index == len(states) else center < states[index]["frame"]
            assert abs(center-states[index-1]["frame"]) <= shift
            if channel == "effect":
                assert states[index-1]["phase"] != "trace"
        attempts = [g for g in checks if positions[id(lead)] < positions[id(g)] < positions[id(following)]]
        assert 0 < len(attempts) <= len(indices)
        passed = attempts[-1]["result"]["accepted"]
        if not passed:
            assert len(attempts) == len(indices)
        previous, correction = positions[id(lead)], None
        for i, gate in enumerate(attempts):
            n, window = gate["round"], gate["window"]
            handled.append(n)
            assert (gate["segment"], gate["channel"]) == (k, channel)
            verify_window(window, media)
            frame = window["center"]
            assert frame == centers[i]
            begin, end = window["shotBegin"], window["shotEnd"]
            assert begin <= states[indices[i]-1]["frame"] < end
            assert 0 <= begin <= window["frames"][0] and window["frames"][-1] < end <= media["frames"]
            # Frame boundaries can collapse samples, but no attempt may reach across a cut.
            span = max(2, int((1.1 if i else .78)*media["frames"]/seconds+.5))
            neighbors = {max(begin, min(end-1, frame + sign*gap))
                         for gap in (1, max(2, span//3), span) for sign in (-1, 1)}
            assert window["frames"] == sorted(neighbors | {frame})
            assert not any(window["cutBefore"])
            edges, boundary = pairs["boundary", n]
            focus, proposal = pairs["focus", n]
            challenge, verdict = pairs["challenge", n]
            nearby = [o for o in states if begin <= o["frame"] < end and abs(o["frame"]-frame) <= radius]
            assert set(boundary) == {"before", "after", "change"} and all(boundary.values())
            verify_images(edges, window, request, rules, channel=channel)
            proof = dict(channel=channel, observations=nearby, target=lead["target"], boundary=boundary)
            if correction is not None:
                repair = corrections.pop(n)
                assert positions[id(edges)] < positions[id(repair)] < positions[id(focus)]
                assert repair["segment"] == k and repair["frame"] == frame and repair["previous"] == correction
            assert previous < positions[id(edges)] < positions[id(focus)] < positions[id(challenge)] < positions[id(gate)]
            previous = positions[id(gate)]
            question = dict(proof, correction=correction) if correction else proof
            verify_images(focus, window, request, rules, **question)
            if channel == "effect" and proposal["stage"] == "active":
                missing = missing_result(lead["target"], boundary, proposal)
                if n in repairs:
                    patch = repairs.pop(n)
                    rewrite, update = pairs["revise", n]
                    assert positions[id(focus)] < positions[id(rewrite)] < positions[id(patch)] < positions[id(challenge)]
                    assert patch["previous"] == proposal and patch["frame"] == frame and patch["patch"] == update
                    evidence = patch["evidence"]
                    assert missing and missing == evidence["missing"]
                    assert update["text"] in evidence["options"]
                    assert update["text"] in re.split("[，。；,;]", boundary["after"] + "," + proposal["after"])
                    verify_images(rewrite, window, request, rules, original=proposal, evidence=evidence)
                    proposal = dict(proposal, **update)
                if gate["result"]["accepted"]:
                    assert not missing_result(lead["target"], boundary, proposal)
            verify_images(challenge, window, request, rules, **proof, proposal=proposal)
            verify_transition(gate, proposal, verdict, rules)
            if gate["result"]["accepted"]:
                assert i == len(attempts)-1
            else:
                correction = dict(issues=gate["result"]["issues"], diagnosis=verdict["reason"])
                if lead["required"] and not passed:
                    assert verdict["coverage"] == "disproved"
    assert handled == rounds and not corrections and not repairs


def verify_story(log, events, request, pairs):
    policy_file = Path(__file__).resolve().parents[2] / "src/agent/audio/director.zh-CN.json"
    rules = json.loads(policy_file.read_bytes())["plot"]
    media = request["media"]
    scan, = events("coverageScan")
    schedule, = events("plotSchedule")
    windows = scan["windows"]
    segments = events("segmentGate")
    locations = {loc["eventId"]: loc for loc in events("localization")}
    positions = {id(row["data"]): i for i, row in enumerate(log)}
    ids = list(range(1, len(windows)+1))
    assert ids and [s["eventId"] for s in segments] == ids
    assert len(locations) == len(events("localization")) and locations.keys() <= set(ids)
    for phase in ("discover", "contact"):
        assert {r for p, r in pairs if p == phase} == locations.keys()
    assert {r//100 for p, r in pairs if p == "state"} == locations.keys()
    for phase in ("scan", "inspect", "check"):
        assert [r for p, r in pairs if p == phase] == ids
    cursor, observations = 0, {}
    for story, gate in zip(windows, segments):
        k = gate["eventId"]
        verify_window(story, media)
        assert story["frames"][0] <= cursor == story["coreBegin"] <= story["center"]
        assert story["center"] < story["coreEnd"] <= story["frames"][-1]+1
        cursor = story["coreEnd"]
        assert 0 <= story["strength"] <= 255 and gate["round"] == k
        sent, wide = pairs["scan", k]
        local, close = pairs["inspect", k]
        review, verdict = pairs["check", k]
        assert positions[id(scan)] < positions[id(sent)] < positions[id(local)]
        assert positions[id(local)] < positions[id(review)] < positions[id(gate)] < positions[id(schedule)]
        verify_images(sent, story, request, rules)
        assert 1 <= wide["peak"] <= len(story["frames"])
        window = gate["window"]
        verify_window(window, media)
        peak = story["frames"][wide["peak"]-1]
        assert window["center"] == (peak if wide["kind"] in ("result", "reveal") else story["center"])
        assert set(window["frames"]) - set(story["frames"]), (k, "no new frames")
        verify_images(local, window, request, rules)
        verify_images(review, window, request, rules, wide=wide, close=close)
        assert 1 <= close["peak"] <= len(window["frames"])
        result = gate["result"]
        if result["accepted"]:
            verify_fact(result, window, wide, close, verdict, rules)
        else:
            assert result["issues"]
        assert gate["measured"] == (result.get("measurement") == "translation")
        assert (k not in locations) == (gate["measured"] and wide["kind"] == "motion")
        assert story["strength"] == gate["strength"] and gate["segment"] == k
        if k in locations:
            assert positions[id(gate)] < positions[id(locations[k])]
            observations[k] = verify_states(story, wide, locations[k], request, rules, pairs, positions)
            contact, finding = pairs["contact", k]
            assert positions[id(pairs["discover", k][0])] < positions[id(contact)] < positions[id(schedule)]
            verify_images(contact, window, request, rules)
            assert set(finding) == {"before", "after", "contact", "relation", "change"} and all(finding.values())
            assert finding["relation"] in ("transfer", "single", "none", "unclear")
    assert cursor == media["frames"]
    verify_nominations(events, observations, request, rules, pairs, positions)

    checked = sorted(events("frameGate") + events("exchangeGate"), key=lambda g: positions[id(g)])
    approved = {g["round"]: g for g in checked if g["result"]["accepted"]}
    duplicates = {d["round"]: d for d in events("sameOccurrence")}
    assert len(duplicates) == len(events("sameOccurrence")) and duplicates.keys() <= approved.keys()
    unique = [g for n, g in approved.items() if n not in duplicates]
    selected = events("eventGate")
    if unique:
        assert [event["round"] for event in selected] == [g["round"] for g in unique]
        assert [event["eventId"] for event in selected] == list(range(1, len(unique)+1))
    else:
        assert selected == [s for s in segments if s["result"]["accepted"] and not is_priority(s["result"])]
    valid = {}
    for event in selected:
        k, i, result = event["eventId"], event["segment"], event["result"]
        assert k not in valid and i in ids and result["accepted"]
        assert event["strength"] == windows[i-1]["strength"]
        source = approved[event["round"]] if unique else segments[i-1]
        assert positions[id(source)] < positions[id(event)] < positions[id(schedule)]
        assert all(event[key] == source[key] for key in ("segment", "round", "window", "result"))
        valid[k] = result
    assert valid
    for n, duplicate in duplicates.items():
        assert 1 <= duplicate["prior"] <= len(unique)
        prior = unique[duplicate["prior"]-1]
        repeat = approved[n]
        assert positions[id(prior)] < positions[id(repeat)] < positions[id(duplicate)]
        assert prior["channel"] == repeat["channel"]
        proof, vote = pairs["continuity", 1000*n + prior["round"]]
        assert positions[id(repeat)] < positions[id(proof)] < positions[id(duplicate)]
        window = proof["window"]
        verify_window(window, media)
        assert not any(window["cutBefore"])
        assert window["shotBegin"] <= repeat["result"]["frame"] < window["shotEnd"]
        assert window["center"] == prior["result"]["frame"]
        verify_images(proof, window, request, rules, a=prior["result"], b=repeat["result"])
        assert vote["identity"] == vote["change"] == "same" and vote["trajectory"] == "continuous"
    return valid, schedule


def wording(text):
    text = unicodedata.normalize("NFKC", text).casefold()
    return "".join(c for c in text if not c.isspace() and not unicodedata.category(c).startswith("P"))


def verify_schedule(schedule, valid, media):
    order = sorted(valid, key=lambda k: (valid[k]["frame"], k))
    priority = [k for k in order if is_priority(valid[k])]
    assert schedule["priority"] == priority and schedule["uncovered"] == []
    assert schedule["requiredCount"] == schedule["coveredCount"] == len(priority)
    seconds = media["frames"] * media["frameRate"]["den"] / media["frameRate"]["num"]
    fps = media["frames"] / seconds
    choices = {}
    for k, event in valid.items():
        choices[k] = {}
        for text in event["lines"]:
            key = wording(text)
            if key:
                choices[k].setdefault(key, text)
        assert choices[k]
    # A single option has to cover every key change. Spacing and the draft's
    # original line limit apply only if there are no confirmed key changes.
    if priority:
        candidates = [tuple(priority)]
    else:
        limit = 1 if seconds < 14 else 2 if seconds < 30 else 3
        candidates = [ids for size in range(1, limit+1) for ids in combinations(order, size)
                      if all(valid[a]["endFrame"] <= valid[b]["firstFrame"] and
                             valid[b]["frame"] - valid[a]["frame"] >= int(3.5*fps+.5)
                             for a, b in zip(ids, ids[1:]))]
    feasible = {}
    for ids in candidates:
        for keys in product(*(choices[k] for k in ids)):
            if not priority and len(set(keys)) != len(keys):
                continue
            plan = tuple((k, choices[k][key]) for k, key in zip(ids, keys))
            feasible[plan] = (len(set(keys)),) if priority else tuple(
                sum(valid[k]["kind"] == kind for k in ids) for kind in ("motion", "pose"))
    assert schedule["options"] and feasible
    best = max(feasible.values())
    assert len(schedule["options"]) == min(10, sum(rank == best for rank in feasible.values()))
    seen = set()
    for index, option in enumerate(schedule["options"], 1):
        assert option["id"] == index
        plan = tuple((line["eventId"], line["text"]) for line in option["lines"])
        assert plan not in seen and plan in feasible and feasible[plan] == best, (plan, best)
        seen.add(plan)
        if priority:
            assert [k for k, _ in plan] == priority
        repeated, occurrences = [], {}
        for line in option["lines"]:
            k = line["eventId"]
            fact = valid[k]
            assert all(line[key] == fact[key] for key in ("frame", "firstFrame", "endFrame"))
            assert line["text"] in fact["lines"] and abs(line["sec"] - fact["frame"]/fps) <= .000501
            if "action" in fact:
                assert line["action"] == fact["action"]
            key = wording(line["text"])
            if key in occurrences:
                assert priority and line["frame"] not in occurrences[key]
                repeated.append(k)
            occurrences.setdefault(key, set()).add(line["frame"])
        assert option["repeated"] == repeated


def verify_delivery(log, lines, media, delivery):
    # Group by the actual export, including failed attempts that never reached listening.
    starts = [i for i, row in enumerate(log) if row["event"] == "render"]
    assert 1 <= len(starts) <= 2
    assert sum(row["event"] == "deliveryAudit" for row in log) == len(starts)
    for number, (a, b) in enumerate(zip(starts, starts[1:] + [len(log)]), 1):
        batch = [row for row in log[a:b] if row["event"] in ("render", "verified", "deliveryAudit")
                 or (row["event"] in ("inference", "decision") and row["data"]["phase"] == "final")]
        assert [row["event"] for row in batch[:3]] == ["render", "verified", "deliveryAudit"]
        verified, audit = batch[1]["data"], batch[2]["data"]
        assert all(row["revision"] == verified["revision"] for row in batch)
        assert all(row["runId"] == delivery["runId"] for row in batch)
        assert verified["frames"] == media["frames"] and verified["fps"] == media["frameRate"]
        assert verified["audioDecoded"] and verified["channels"] == 2
        assert [(c["eventId"], c["frame"]) for c in audit["checks"]] == [
            (line["eventId"], line["frame"]) for line in lines]
        if not audit["ok"]:
            assert audit["issues"] and len(batch) == 3 and number < len(starts)
            assert any(not check["ok"] and check["issues"] for check in audit["checks"])
            continue
        assert not audit["issues"]
        assert [row["event"] for row in batch[3:]] == ["inference", "decision"]
        listening = batch[3]["data"]
        assert listening["context"]["round"] == number
        assert listening["context"]["lines"] == lines
        assert listening["audio"] == [listening["context"]["actualAudio"]]
        num, den = (media["frameRate"][k] for k in ("num", "den"))
        assert len(audit["checks"]) + 1 == len(delivery["selections"])
        for check, receipt in zip(audit["checks"], delivery["selections"]):
            video, audio = check["video"], check["audio"]
            assert check["ok"] and not check["issues"] and video["ok"] and audio["ok"]
            frames = video["frames"]
            assert len(frames) >= 3 and frames == sorted(set(frames)) and check["frame"] in frames
            assert 0 <= frames[0] and frames[-1] < media["frames"]
            assert video["timesMs"] == [(2000*f*den + num)//(2*num) for f in frames]
            for field in ("sourceSha256", "renderSha256"):
                assert len(video[field]) == len(frames)
                assert all(len(h) == 64 and len(bytes.fromhex(h)) == 32 for h in video[field])
            assert 0 <= video["maxMae"] <= 14 and 0 <= video["maxRms"] <= 26
            assert 0 <= video["activePairs"] < len(frames) and .45 <= video["minMotionAgreement"] <= 1
            assert abs(audio["startSec"] - receipt["begin"]*den/num) < 1.e-6
            assert 0 < audio["matchedBlocks"] <= audio["activeBlocks"]
            assert audio["activeRatio"] == audio["matchedBlocks"] / audio["activeBlocks"]
            assert audio["correlation"] >= .52 and abs(audio["delayMs"]) <= 80
            assert audio["activeRatio"] >= .65 and audio["voicedAtEvent"]
        if number == len(starts):
            assert verified["sha256"] == delivery["sha256"] and verified["revision"] == delivery["revision"]
            assert batch[-1]["data"]["result"]["verdict"] == "pass"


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
    for heard, verdict in zip(inputs, decision):
        if heard["phase"] not in ("voice", "follow"):
            continue
        criteria, answer = heard["context"], verdict["result"]
        assert answer["winner"] in criteria["allowed"]
        for label, defect in criteria.get("nonSpeech", {}).items():
            assert label in ("A", "B") and defect in ("静音", "持续单音")
            assert label not in criteria["allowed"]
            opinion = answer["reason" + label]
            assert opinion["发音"] == "无法辨清" and opinion["音色"] == "难以判断"
            if heard["phase"] == "follow":
                assert opinion["同一说话人"] == "难以判断"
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
    assert all(p in ("scan", "inspect", "check", "state", "discover", "contact", "boundary",
                     "focus", "challenge", "sequence", "support", "revise", "continuity", "rewrite", "fit")
               for p, _ in pairs)
    valid, schedule = verify_story(log, events, request, pairs)
    verify_schedule(schedule, valid, request["media"])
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
    verify_delivery(log, lines, request["media"], data)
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
        assert timing["cursor"] >= (alignment[i-1]["receipt"]["end"] if i else 0)
        ballot = [(x, d["result"]) for x, d in zip(inputs, decision)
                  if x["phase"] == ("follow" if i else "voice") and len(x["context"]["previous"]) == i]
        sent, vote = ballot[-1]
        assert sent["context"]["script"] == line["text"] and sent["context"]["attempt"] == timing["attempt"]
        assert vote["winner"] in timing["allowed"] and timing["starts"]["AB".index(vote["winner"])] == r["begin"]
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
    assert seq["revision"] == data["revision"]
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
