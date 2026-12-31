"""Offline planner selection through the real managed CLI and Creator transport fixture."""
import program_client as pc
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path


SMALL = "acestep-5Hz-lm-0.6B"
DEFAULT = "acestep-5Hz-lm-1.7B"
OTHER = "acestep-5Hz-lm-4B"
SELECTION = dict(pluginId="local.music.acestep", version="1.0.20", modelId="acestep-v15-turbo",
                 capabilityKey="music.generate", operationId="local.music.acestep/music.generate.turbo",
                 operationVersion=1, inputSchemaDigest="a" * 64)
MODELS, DESCRIBE, PROBE = "music.models.list", "music.model.describe", "music.preflight"
PREPARE, APPLY = "audio.change.prepare", "change.apply"


def missing(model):
    return dict(code="MUSIC_RUNTIME_UNAVAILABLE", field="input.quality.plannerModel",
                plannerModel=model, modelId=SELECTION["modelId"], nextAction="openMusicModelResources")


def reply(model, *blockers):
    return dict(ok=True, data=dict(selection=SELECTION, ready=not blockers, blockers=list(blockers),
                                  packageInstalled=True, resourcesVerified=not blockers, plannerModel=model,
                                  authorized=True, requestChecked=True, billingClass="localFree"))


def catalog(*selections):
    items = [dict(reply(None)["data"], selection=selection, requestChecked=False, label="生成")
             for selection in selections]
    return dict(ok=True, data=dict(items=items, hasMore=False, nextCursor=None, totalCount=len(items),
                                   catalogRevision="sha256:" + "1" * 64))


def split_catalog(answers, first, second):
    page, tail = catalog(*first), catalog(*second)
    count = len(first) + len(second)
    page["data"].update(nextCursor="more", hasMore=True, totalCount=count)
    tail["data"].update(totalCount=count)
    answers[MODELS], answers[MODELS + ":more"] = page, tail


def responses(models, paged=False):
    quality = dict(planning=dict(type="boolean", default=True),
                   plannerModel=dict(type="string", default=DEFAULT, enum=models))
    schema = dict(type="object", properties=dict(quality=dict(type="object", properties=quality)))
    # The declared default can be unavailable even though a smaller planner is ready.
    desc = reply(DEFAULT, missing(DEFAULT))["data"]
    desc.update(requestChecked=False, catalogRevision="sha256:" + "e" * 64)
    answers = {
        PREPARE: dict(ok=True, data=dict(readyToApply=True, changeSetId="change")),
        APPLY: dict(ok=True, data=dict(receipt=dict(resultByActionId=dict(music=dict(jobId="job"))))),
    }
    if paged:
        body = json.dumps(dict(inputSchema=schema))
        split = body.index(SMALL) + 3
        answers[DESCRIBE] = dict(ok=True, data=dict(desc, schemaJsonPart=body[:split], nextCursor="page2"))
        answers[DESCRIBE + ":page2"] = dict(ok=True, data=dict(desc, schemaJsonPart=body[split:], nextCursor=None))
    else:
        answers[DESCRIBE] = dict(ok=True, data=dict(desc, inputSchema=schema, nextCursor=None))
    return answers


def check(build, root):
    fixture, cli = build / "manduo-audio-fixture.exe", build / "manduo-cli.exe"
    assert fixture.is_file() and cli.is_file()
    env = dict(os.environ, BGXIONG_CREATOR_CLI=str(fixture), BGXIONG_CREATOR_DATA_ROOT=str(root))
    project, calls = root / "project", root / "calls.jsonl"

    def invoke(*command, data=None, ok=True):
        proc = subprocess.run([cli, *command], env=env, capture_output=True,
                              input=json.dumps(data).encode(), timeout=40)
        out = json.loads(proc.stdout)
        assert (proc.returncode == 0) == ok and out["ok"] == ok, (command, str(out)[:700])
        return out

    invoke("create", project, "film", "Planner")
    run = pc.cli(cli, 'manduo_run_start', project, data=dict(
        sequenceId="seq-1", skillId="check", skillVersion="1", skillDigest="fixture"), env=env)["run"]["runId"]
    bind = dict(name="manduo_run_status", arguments=dict(runId=run, bind=True))

    def request(answers, attempt, action, quality=None, *, ok=True, selection=SELECTION):
        (root / "answers.json").write_text(json.dumps(answers), encoding="utf8")
        calls.write_text("", encoding="utf8")
        inputs = dict(schemaVersion=1, prompt="morning coffee", instrumental=True, durationSec=24)
        if quality is not None:
            inputs["quality"] = quality
        args = dict(action=action, runId=run, sequenceId="seq-1", cueId="score", attemptId=attempt,
                    requestKey=attempt, params=dict(selection=selection, input=inputs, sources=[]))
        step = dict(name="manduo_music", arguments=args)
        out = pc.cli_many(cli,project,*pc.sequence([bind,step]),env=env,ok=ok)
        result = out[-1] if ok else out
        trace = [json.loads(line) for line in calls.read_text("utf8").splitlines()]
        # Every outbound operation is accounted for, including any unexpected installation.
        assert all(name in (MODELS, DESCRIBE, PROBE, PREPARE, APPLY) for name, _ in trace), trace
        return result, trace

    def expected(trace, *methods):
        assert [method for method, _ in trace] == list(methods), trace

    def planners(trace):
        return [p["input"]["quality"]["plannerModel"] for op, p in trace if op == PROBE]

    answers = responses([DEFAULT, OTHER, SMALL], paged=True)
    for model in (SMALL, DEFAULT, OTHER):
        answers[PROBE + ":" + model] = reply(model)
    pre, trace = request(answers, "preferred", "preflight")
    expected(trace, DESCRIBE, DESCRIBE, PROBE)
    assert trace[1][1]["cursor"] == "page2"
    assert pre["data"]["plannerModel"] == SMALL and pre["data"]["ready"]
    assert trace[-1][1]["input"]["quality"] == dict(planning=True, plannerModel=SMALL)

    sent, trace = request(answers, "preferred", "generate")
    expected(trace, DESCRIBE, DESCRIBE, PROBE, PREPARE, APPLY)
    assert sent["data"]["taskId"] == "job" and sent["data"]["plannerModel"] == SMALL
    checked, prepared = trace[2][1], trace[3][1]
    action, = prepared["actions"]
    assert action["input"] == checked["input"] == dict(
        schemaVersion=1, prompt="morning coffee", instrumental=True, durationSec=24,
        quality=dict(planning=True, plannerModel=SMALL))
    assert action["selection"] == checked["selection"] == SELECTION
    assert action["requestKey"] == "preferred" and action["type"] == "music.generate"
    assert action["manduoRunId"] == run and action["admission"] == "queue"
    replay, trace = request({}, "preferred", "generate")
    assert not trace and replay["replayed"] and replay["data"]["taskId"] == "job"
    conflict, trace = request({}, "preferred", "generate", dict(planning=False), ok=False)
    assert not trace and conflict["code"] == "request_payload_conflict"

    # The standard entry has no planner controls. Bind only its matching
    # extension, using the complete current identities for both operations.
    standard = dict(SELECTION, operationId="std/music.generate", inputSchemaDigest="b" * 64)
    other_version = dict(SELECTION, version="1.0.19")
    other_model = dict(SELECTION, modelId="acestep-v15-base")
    other_plugin = dict(SELECTION, pluginId="local.music.fixture")
    cover = dict(SELECTION, operationId="local.music.acestep/music.cover.turbo")
    decoys = [other_version, other_model, other_plugin, cover]
    answers = responses([DEFAULT, SMALL])
    split_catalog(answers, [standard, *decoys], [SELECTION])
    answers[PROBE + ":" + SMALL] = reply(SMALL)
    sent, trace = request(answers, "standard", "generate", selection=standard)
    expected(trace, MODELS, MODELS, DESCRIBE, PROBE, PREPARE, APPLY)
    assert trace[0][1] == dict(limit=100, localOnly=True)
    assert trace[1][1] == dict(limit=100, localOnly=True, cursor="more")
    assert trace[2][1]["selection"] == trace[3][1]["selection"] == SELECTION
    action, = trace[4][1]["actions"]
    assert action["selection"] == SELECTION and action["input"]["quality"]["plannerModel"] == SMALL
    assert sent["data"]["plannerModel"] == SMALL and sent["data"]["selection"] == SELECTION
    replay, trace = request({}, "standard", "generate", selection=standard)
    assert not trace and replay["replayed"]
    for name, control in (("std-off", dict(planning=False)), ("std-pinned", dict(plannerModel=OTHER))):
        answers[PROBE] = reply(control.get("plannerModel"))
        _, trace = request(answers, name, "preflight", control, selection=standard)
        expected(trace, MODELS, MODELS, PROBE)
        assert trace[-1][1]["selection"] == SELECTION and trace[-1][1]["input"]["quality"] == control
        _, trace = request(answers, name, "generate", control, selection=standard)
        expected(trace, MODELS, MODELS, PREPARE, APPLY)
        action, = trace[-2][1]["actions"]
        assert action["selection"] == SELECTION and action["input"]["quality"] == control
    # Both identities on page one are valid, yet a second sibling on
    # the next page makes the mapping ambiguous. No implicit first match.
    split_catalog(answers, [standard, SELECTION], [dict(SELECTION, inputSchemaDigest="d" * 64)])
    refused, trace = request(answers, "ambiguous", "generate", selection=standard, ok=False)
    expected(trace, MODELS, MODELS)
    assert refused["submitted"] is False and refused["code"] == "music_operation_ambiguous"
    for attempt, available in (
        ("no-match", catalog(standard, *decoys)),
        ("stale", catalog(dict(standard, inputSchemaDigest="c" * 64), SELECTION)),
    ):
        answers[MODELS] = available
        refused, trace = request(answers, attempt, "generate", selection=standard, ok=False)
        expected(trace, MODELS)
        assert refused["submitted"] is False and refused["code"] == "music_operation_unavailable"
    for attempt, selection in (("cover", cover), ("other", dict(standard, pluginId="local.music.fixture"))):
        _, trace = request(answers, attempt, "generate", selection=selection)
        expected(trace, PREPARE, APPLY)
        action, = trace[0][1]["actions"]
        assert action["selection"] == selection and "quality" not in action["input"]

    answers = responses([DEFAULT, SMALL])
    answers[PROBE + ":" + SMALL] = reply(SMALL, missing(SMALL))
    answers[PROBE + ":" + DEFAULT] = reply(DEFAULT)
    controls = dict(planning=True, seed=245, lmTemperature=0.85)
    fallback, trace = request(answers, "fallback", "generate", controls)
    expected(trace, DESCRIBE, PROBE, PROBE, PREPARE, APPLY)
    assert planners(trace) == [SMALL, DEFAULT] and fallback["data"]["plannerModel"] == DEFAULT
    assert trace[-2][1]["actions"][0]["input"]["quality"] == dict(controls, plannerModel=DEFAULT)

    answers[PROBE + ":" + DEFAULT] = reply(DEFAULT, missing(DEFAULT))
    blocked, trace = request(answers, "absent", "preflight")
    expected(trace, DESCRIBE, PROBE, PROBE)
    assert planners(trace) == [SMALL, DEFAULT]
    assert not blocked["data"]["ready"] and blocked["data"]["blockers"] == [missing(DEFAULT)]
    assert blocked["data"]["plannerUnavailable"] is True
    stopped, trace = request(answers, "absent", "generate", ok=False)
    expected(trace, DESCRIBE, PROBE, PROBE)
    assert stopped["submitted"] is False and stopped["code"] == "music_planner_unavailable"
    assert stopped["blockers"] == [missing(DEFAULT)]

    for key, extra in (("mixed", dict(code="RUNTIME_MISSING", component="ffmpeg")),
                       ("base", dict(code="MUSIC_RUNTIME_UNAVAILABLE", field="selection.modelId"))):
        answers[PROBE + ":" + SMALL] = reply(SMALL, missing(SMALL), extra)
        answers[PROBE + ":" + DEFAULT] = reply(DEFAULT)
        stopped, trace = request(answers, key, "generate", ok=False)
        expected(trace, DESCRIBE, PROBE)
        assert planners(trace) == [SMALL] and stopped["submitted"] is False

    # An incomplete declaration or an unverified/mismatched success must never
    # fall through to another planner or a write.
    broken = responses([DEFAULT, SMALL], paged=True)
    broken[DESCRIBE + ":page2"]["data"]["schemaJsonPart"] = "incomplete"
    stopped, trace = request(broken, "broken-schema", "generate", ok=False)
    expected(trace, DESCRIBE, DESCRIBE)
    assert stopped["submitted"] is False
    for attempt, override in (("wrong-id", dict(plannerModel=DEFAULT)),
                              ("not-verified", dict(resourcesVerified=False)),
                              ("not-local", dict(billingClass="remoteMetered"))):
        probe = reply(SMALL)
        probe["data"].update(override)
        answers[PROBE + ":" + SMALL] = probe
        stopped, trace = request(answers, attempt, "generate", ok=False)
        expected(trace, DESCRIBE, PROBE)
        assert stopped["submitted"] is False

    for key, explicit in (("disabled", dict(planning=False, seed=9)),
                          ("pinned", dict(planning=True, plannerModel=OTHER)),
                          ("model-only", dict(plannerModel=OTHER))):
        model = explicit.get("plannerModel")
        answers[PROBE] = reply(model)
        answers[PROBE + ":" + OTHER] = reply(OTHER)
        _, trace = request(answers, key, "preflight", explicit)
        expected(trace, PROBE)
        assert trace[0][1]["input"]["quality"] == explicit
        _, trace = request(answers, key, "generate", explicit)
        expected(trace, PREPARE, APPLY)
        assert trace[-2][1]["actions"][0]["input"]["quality"] == explicit
    print("PASS local planner discovery, priority, fallback, refusal, explicit controls and replay")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        check(Path(sys.argv[1]).resolve(), Path(work))
