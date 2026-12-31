"""Exercise unpinned music and narration through the bound CLI, with an offline Creator."""
import program_client as pc
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

from test_music_planner import (APPLY, DEFAULT, DESCRIBE, MODELS, PREPARE, PROBE, SELECTION,
                                SMALL, catalog, reply, responses, split_catalog)


LIST, DETAIL, PREFLIGHT = "speech.models.list", "speech.model.describe", "speech.preflight"
QUOTE, SUBMIT = "generation.quote", "generation.submit"
SDK = "sdk:sha256:" + "b" * 64
NATIVE = "local:sha256:" + "c" * 64
OTHER = "sdk:sha256:" + "a" * 64


def narration():
    return dict(kind="tts", prompt="清晨，在第一杯咖啡里醒来。",
                input=dict(mode="voice_design", voiceDesign=dict(controlPrompt="温柔明亮的女声，语速舒缓"),
                           target=dict(kind="artifact"), seed="172"))


def model(ref=SDK, *, default=False, seed=True, ready="installed", billing="localFree"):
    native = ref == NATIVE
    caps = dict(supportsVoiceDesign=True, supportsPlain=True, supportsSeed=seed,
                supportsInference=native, supportsReferenceClone=True,
                requiresReferenceTranscript=not native, supportsVoiceId=False)
    if not native:
        caps.update(fieldSupport={"/seed": "supported" if seed else "unsupported",
                                  "/voiceDesign/controlPrompt": "supported", "/mode": "supported"})
    return dict(selectionRef=ref, billingClass=billing, default=default, readiness=ready,
                providerKind="speech_local" if native else "speech_vendor_adapter",
                engineType="voxcpm" if native else None, pluginId=None if native else "local.tts.breeze",
                version=None if native else "1.0.6", displayName="VoxCPM2" if native else "Breeze-TTS-2",
                capabilities=caps, voiceDesignRequirements=dict(
                    supported=True, checkTool=PREFLIGHT, mode="voice_design",
                    requiresReferenceTranscript=not native, requiresSpeakerReference=False if native else None,
                    requiresVoiceId=False if native else None))


def page(*items, cursor=None):
    return dict(ok=True, data=dict(items=items, hasMore=bool(cursor), nextCursor=cursor,
                                   revision="sha256:" + "0" * 64))


def speech_answers(ref=SDK, *, mode="voice_design", seed="172"):
    native = ref == NATIVE
    summary = model(ref, seed=not native, ready="configured" if native else "installed")
    detail = dict(summary, readiness="environmentPresent" if native else "installed")
    params = dict(mode=mode)
    if mode == "voice_design":
        params["voiceDesignDigest"] = "sha256:" + "e" * 64
    if seed is not None:
        params["seed"] = seed
    projection = dict(selectionRef=ref, executionChecked=False, parameters=params, referencesVerified=True,
                      inputDigest="sha256:" + "f" * 64, operationDigest="sha256:" + "1" * 64)
    quote = dict(kind="tts", billingClass="localFree", estimatedTotal=0.0, priceKnown=True)
    check = dict(ready=True, blockers=[], installationState="resources_present",
                 executionChecked=False, projection=projection, quote=quote)
    return {
        LIST: page(summary), DETAIL + ":" + ref: dict(ok=True, data=detail),
        PREFLIGHT + ":" + ref: dict(ok=True, data=check),
        QUOTE + ":" + ref: dict(ok=True, data=dict(quote, projection=dict(projection))),
        SUBMIT + ":" + ref: dict(ok=True, data=dict(aiTaskId="voice")),
    }


def expected(trace, *methods):
    assert [name for name, _ in trace] == list(methods), trace


def check(build, root):
    fixture, cli = build / "manduo-audio-fixture.exe", build / "manduo-cli.exe"
    assert fixture.is_file() and cli.is_file()
    env = dict(os.environ, BGXIONG_CREATOR_CLI=str(fixture), BGXIONG_CREATOR_DATA_ROOT=str(root))
    project, calls = root / "project", root / "calls.jsonl"

    def invoke(*command, data=None, ok=True):
        proc = subprocess.run([cli, *command], env=env, capture_output=True,
                              input=json.dumps(data).encode(), timeout=40)
        out = json.loads(proc.stdout)
        assert (proc.returncode == 0) == ok and out["ok"] == ok, (command, data, str(out)[:850])
        return out

    invoke("create", project, "film", "Automatic audio")
    run = pc.cli(cli, 'manduo_run_start', project, data=dict(
        sequenceId="seq-1", skillId="check", skillVersion="1", skillDigest="fixture"), env=env)["run"]["runId"]
    bind = dict(name="manduo_run_status", arguments=dict(runId=run, bind=True))

    def request(answers, key, action="generate", params=None, *, kind="speech", ok=True, bound=True):
        (root / "answers.json").write_text(json.dumps(answers), encoding="utf8")
        calls.write_text("", encoding="utf8")
        args = dict(action=action, params=params if params is not None else narration())
        if bound:
            args.update(runId=run, sequenceId="seq-1", cueId=kind, attemptId=key, requestKey=key)
            step = dict(name="manduo_" + kind, arguments=args)
            out = pc.cli_many(cli,project,*pc.sequence([bind,step]),env=env,ok=ok)
            result = out[-1] if ok else out
        else:
            separate = root / "unmanaged"
            invoke("create", separate, "film", "Unmanaged")
            result = pc.cli(cli, 'manduo_' + kind, separate, data=args, ok=ok, env=env)
        trace = [json.loads(line) for line in calls.read_text("utf8").splitlines()]
        if not ok and action == "generate" and result.get("code") != "request_payload_conflict":
            assert result["submitted"] is False, result
        return result, trace

    answers = speech_answers()
    # Default cannot override the requested seed. A later eligible installed default wins.
    answers[LIST] = page(model(NATIVE, default=True, seed=False, ready="configured"), model(OTHER),
                         cursor="more")
    answers[LIST + ":more"] = page(model(default=True))
    answers[DETAIL + ":" + SDK]["data"]["default"] = True
    for action, tail in (("preflight", ()), ("quote", (QUOTE,)), ("generate", (QUOTE, SUBMIT))):
        params = narration()
        if action != "quote":
            params["billingClass"] = "localFree"
        result, trace = request(answers, "narrate", action, params)
        expected(trace, LIST, LIST, DETAIL, PREFLIGHT, *tail)
        for index, (_, query) in enumerate(trace[:2]):
            assert query["localOnly"] is True and query["mode"] == "voice_design"
            assert query.get("cursor") == ("more" if index else None)
        assert trace[2][1]["selectionRef"] == SDK
        for method, payload in trace[3:]:
            assert payload["kind"] == "tts" and payload["prompt"] == params["prompt"]
            expected_input = dict(params["input"], selectionRef=SDK)
            if method == SUBMIT:
                expected_input["expectedInputDigest"] = answers[PREFLIGHT + ":" + SDK]["data"]["projection"]["inputDigest"]
                assert payload["billingClass"] == "localFree"
                sent_program=json.loads((root/"programs.jsonl").read_text("utf8").splitlines()[-1])
                assert sent_program["programId"] == "narrate" and sent_program["steps"][0]["op"] == SUBMIT
                assert "callContext" not in payload and "hostIdempotencyKey" not in sent_program["callContext"]
            else:
                assert "callContext" not in payload
            assert payload["input"] == expected_input, payload
        if action == "generate":
            assert result["data"]["taskId"] == "voice" and result["data"]["selectionRef"] == SDK
        else:
            assert result["data"]["projection"]["selectionRef"] == SDK
    replay, trace = request({}, "narrate", params=params)
    assert not trace and replay["replayed"] and replay["data"]["taskId"] == "voice"
    params["input"]["voiceDesign"]["controlPrompt"] = "低沉的男声"
    conflict, trace = request({}, "narrate", params=params, ok=False)
    assert not trace and conflict["code"] == "request_payload_conflict"

    # The first model's detail may pass, but still lack resources for this exact request.
    answers = speech_answers()
    alternate = speech_answers(OTHER)
    answers[LIST] = page(model(OTHER), model())
    answers[DETAIL + ":" + OTHER] = alternate[DETAIL + ":" + OTHER]
    answers[PREFLIGHT + ":" + OTHER] = alternate[PREFLIGHT + ":" + OTHER]
    answers[PREFLIGHT + ":" + OTHER]["data"].update(
        ready=False, installationState="missing", blockers=[dict(code="TTS_INSTALLATION_MISSING")])
    answers[SUBMIT + ":" + SDK]["data"]["aiTaskId"] = "fallback"
    sent, trace = request(answers, "fallback")
    expected(trace, LIST, DETAIL, PREFLIGHT, DETAIL, PREFLIGHT, QUOTE, SUBMIT)
    assert trace[2][1]["input"]["selectionRef"] == OTHER
    assert trace[-1][1]["input"]["selectionRef"] == SDK and trace[-1][1]["billingClass"] == "localFree"
    assert sent["data"]["taskId"] == "fallback"

    # A configured engine needs both the runtime check and a clean preflight.
    plain = dict(kind="tts", prompt="新鲜烘焙。", input=dict(target=dict(kind="artifact")))
    answers = speech_answers(NATIVE, mode="plain", seed=None)
    answers[PREFLIGHT + ":" + NATIVE]["data"]["installationState"] = "ready"
    _, trace = request(answers, "native", "preflight", plain)
    expected(trace, LIST, DETAIL, PREFLIGHT)
    assert trace[0][1]["mode"] == "plain" and trace[-1][1]["input"]["selectionRef"] == NATIVE
    answers[DETAIL + ":" + NATIVE]["data"]["readiness"] = "environmentIncomplete"
    failed, trace = request(answers, "incomplete", params=plain, ok=False)
    expected(trace, LIST, DETAIL)
    assert failed["code"] == "speech_local_model_unavailable"

    answers = speech_answers(mode="plain", seed=None)
    answers[LIST] = page(model(NATIVE, default=True, seed=False, ready="configured"), model())
    _, trace = request(answers, "installed-first", "preflight", plain)
    expected(trace, LIST, DETAIL, PREFLIGHT)
    assert trace[1][1]["selectionRef"] == SDK

    for key, entries in (("empty", []), ("unsupported", [model(seed=False)]),
                         ("remote", [model(billing="remoteMetered")]),
                         ("missing", [model(ready="runtimeUnavailable")])):
        failed, trace = request({LIST: page(*entries)}, key, ok=False)
        expected(trace, LIST)
        assert failed["code"] == "speech_local_model_unavailable"

    # Incomplete discovery must not commit even if an earlier page had a viable model.
    loop = {LIST: page(model(), cursor="again"), LIST + ":again": page(cursor="again")}
    failed, trace = request(loop, "cursor-loop", ok=False)
    expected(trace, LIST, LIST)
    assert failed["code"] == "speech_host_invalid_reply"

    # A local automatic request never spends a grant or authorizes paid service.
    for key, override in (("grant", dict(grantId="unused")), ("paid", dict(billingClass="remoteMetered"))):
        failed, trace = request({}, key, "preflight", dict(narration(), **override), ok=False)
        assert not trace and failed["code"] == "speech_local_only"

    for key, update in (("repair", dict(installationState="repair_required")),
                        ("blocked", dict(blockers=[dict(code="TTS_OPTION_UNSUPPORTED")])),
                        ("unready", dict(ready=False))):
        answers = speech_answers()
        answers[PREFLIGHT + ":" + SDK]["data"].update(update)
        failed, trace = request(answers, key, ok=False)
        expected(trace, LIST, DETAIL, PREFLIGHT)
        assert failed["code"] == "speech_local_model_unavailable"

    for op in (PREFLIGHT, QUOTE):
        for key, value in (("billingClass", "remoteMetered"), ("priceKnown", False),
                           ("estimatedTotal", 0.01), ("selectionRef", OTHER)):
            answers = speech_answers()
            data = answers[op + ":" + SDK]["data"]
            if key == "selectionRef":
                data["projection"][key] = value
            else:
                (data["quote"] if op == PREFLIGHT else data)[key] = value
            failed, trace = request(answers, op + "-" + key, ok=False)
            expected(trace, LIST, DETAIL, PREFLIGHT, *((QUOTE,) if op == QUOTE else ()))
            assert failed["code"] == "speech_quote_mismatch"

    answers = speech_answers()
    answers[QUOTE + ":" + SDK]["data"]["projection"]["inputDigest"] = "sha256:" + "2" * 64
    failed, trace = request(answers, "input-drift", ok=False)
    expected(trace, LIST, DETAIL, PREFLIGHT, QUOTE)
    assert failed["code"] == "speech_quote_mismatch"

    # Creator detected a digest change at submission and explicitly ruled out a write.
    answers = speech_answers()
    error = dict(code="TTS_INPUT_CHANGED", logCode="TTS_INPUT_CHANGED", userSpeech="fixture",
                 detail=dict(writeOutcome="nothingWritten", nextToolId=None, retryable=False))
    answers[SUBMIT + ":" + SDK] = dict(structuredContent=dict(
        ok=False, toolId=SUBMIT, error=error, summary="fixture", timelineChanged=False))
    failed, trace = request(answers, "changed", ok=False)
    expected(trace, LIST, DETAIL, PREFLIGHT, QUOTE, SUBMIT)
    assert failed["error"] == error and failed["submitted"] is False
    replay, trace = request({}, "changed", ok=False)
    assert not trace and replay["code"] == "audio_submission_refused" and replay["replayed"]
    status, trace = request({}, "changed", "status", {})
    assert not trace and status["data"] == dict(status="failed", submitted=False, requestKey="changed")
    answers = speech_answers()
    answers[SUBMIT + ":" + SDK]["data"]["aiTaskId"] = "recovered"
    sent, trace = request(answers, "rechecked")
    expected(trace, LIST, DETAIL, PREFLIGHT, QUOTE, SUBMIT)
    assert sent["data"]["taskId"] == "recovered"

    # Explicit identities and ordinary (unbound) requests keep the host's existing behavior.
    for field, value in (("selectionRef", OTHER), ("speechModelId", "voxcpm")):
        params = dict(narration(), billingClass="localFree")
        params["input"][field] = value
        answers = {SUBMIT: dict(ok=True, data=dict(aiTaskId="explicit-" + field))}
        _, trace = request(answers, "explicit-" + field, params=params)
        expected(trace, SUBMIT)
        assert trace[0][1]["input"] == params["input"]
    _, trace = request({PREFLIGHT: dict(ok=True, data=dict(ready=True))}, "direct", "preflight", bound=False)
    expected(trace, PREFLIGHT)
    assert trace[0][1] == narration()

    # Unpinned music must discover the native generation operation and the available small planner.
    music = dict(input=dict(schemaVersion=1, prompt="coffee at sunrise", instrumental=True,
                            durationSec=24, quality=dict(seed=245)), sources=[])
    answers = responses([DEFAULT, SMALL])
    cover = dict(SELECTION, operationId="local.music.acestep/music.cover.turbo")
    standard = dict(SELECTION, operationId="std/music.generate")
    split_catalog(answers, [cover, standard], [SELECTION])
    answers[PROBE + ":" + SMALL] = reply(SMALL)
    for action in ("preflight", "generate"):
        result, trace = request(answers, "music", action, music, kind="music")
        tail = (PREPARE, APPLY) if action == "generate" else ()
        expected(trace, MODELS, MODELS, DESCRIBE, PROBE, *tail)
        assert trace[0][1] == dict(limit=100, localOnly=True)
        assert trace[1][1] == dict(limit=100, localOnly=True, cursor="more")
        assert trace[2][1]["selection"] == trace[3][1]["selection"] == SELECTION
        checked = trace[3][1]["input"]
        assert checked == dict(music["input"], quality=dict(seed=245, planning=True, plannerModel=SMALL))
        if action == "generate":
            prepared, = trace[4][1]["actions"]
            assert prepared["selection"] == SELECTION and prepared["input"] == checked
            assert result["data"]["taskId"] == "job"
    replay, trace = request({}, "music", params=music, kind="music")
    assert not trace and replay["replayed"]

    # Both models are present, but only Base supports this particular adaptation.
    base = dict(SELECTION, modelId="acestep-v15-base", operationId="local.music.acestep/music.generate.base",
                inputSchemaDigest="d" * 64)
    quality = dict(seed=245, adaptationId="coffee-style")
    adapted = dict(music, input=dict(music["input"], quality=quality))
    answers = responses([DEFAULT, SMALL])
    answers[MODELS] = catalog(SELECTION, base)
    answers[DESCRIBE + ":" + SELECTION["modelId"]] = answers.pop(DESCRIBE)
    base_description = responses([DEFAULT, SMALL])[DESCRIBE]
    base_description["data"]["selection"] = base
    base_description["data"]["blockers"][0]["modelId"] = base["modelId"]
    answers[DESCRIBE + ":" + base["modelId"]] = base_description
    blocker = dict(code="MUSIC_ADAPTATION_UNAVAILABLE", field="input.quality.adaptationId", nextAction=DESCRIBE)
    answers[PROBE + ":" + SELECTION["modelId"]] = reply(SMALL, blocker)
    answers[PROBE + ":" + base["modelId"]] = reply(SMALL)
    answers[PROBE + ":" + base["modelId"]]["data"]["selection"] = base
    answers[PREPARE]["data"]["changeSetId"] = "adapted-change"
    answers[APPLY]["data"]["receipt"]["resultByActionId"]["music"]["jobId"] = "adapted-job"
    for action in ("preflight", "generate"):
        result, trace = request(answers, "adapted", action, adapted, kind="music")
        tail = (PREPARE, APPLY) if action == "generate" else ()
        expected(trace, MODELS, DESCRIBE, PROBE, DESCRIBE, PROBE, *tail)
        checked = dict(adapted["input"], quality=dict(quality, planning=True, plannerModel=SMALL))
        for index, selection in ((1, SELECTION), (3, base)):
            assert trace[index][1]["selection"] == trace[index + 1][1]["selection"] == selection
            assert trace[index + 1][1]["input"] == checked
        assert result["data"]["selection"] == base and result["data"]["plannerModel"] == SMALL
        if action == "generate":
            prepared, = trace[-2][1]["actions"]
            assert prepared["selection"] == base and prepared["input"] == checked
            assert result["data"]["taskId"] == "adapted-job"

    for field, value in (("authorized", False), ("ready", False), ("packageInstalled", False),
                         ("resourcesVerified", False), ("billingClass", "remoteMetered")):
        invalid = catalog(SELECTION)
        invalid["data"]["items"][0][field] = value
        _, trace = request({MODELS: invalid}, "music-" + field, params=music, kind="music", ok=False)
        expected(trace, MODELS)
    print("PASS automatic local speech and music discovery, controls, refusals, replay and explicit models")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        check(Path(sys.argv[1]).resolve(), Path(work))
