"""A declined request may be corrected, an unknown submission must not be replayed."""
import program_client as pc
import json
import os
import sqlite3
import subprocess
import sys
import tempfile
from contextlib import closing
from pathlib import Path

from test_audio_choices import fixtures


def check(build, root):
    a, b, c = fixtures(root)
    env = dict(os.environ, BGXIONG_CREATOR_CLI=str(build / "manduo-audio-fixture.exe"),
               BGXIONG_CREATOR_DATA_ROOT=str(root))
    project = root / "project"
    answers = root / "answers.json"
    original = json.loads(answers.read_text("utf8"))
    calls = root / "calls.jsonl"

    def invoke(*command, data=None, ok=True):
        proc = subprocess.run([build / "manduo-cli.exe", *command], env=env, capture_output=True,
                              input=json.dumps(data).encode(), timeout=35)
        out = json.loads(proc.stdout)
        assert (proc.returncode == 0) == ok and out["ok"] == ok, (command, str(out)[:700])
        return out

    def start():
        return pc.cli(build / "manduo-cli.exe", 'manduo_run_start', project, data=dict(
            sequenceId="seq-1", skillId="check", skillVersion="1", skillDigest="fixture"), env=env)["run"]["runId"]

    def batch(*steps, ok=True):
        bind = dict(name="manduo_run_status", arguments=dict(runId=run, bind=True))
        out=pc.cli_many(build/"manduo-cli.exe",project,*pc.sequence([bind,*steps]),env=env,ok=ok)
        return out[-1] if ok else out

    def step(kind, action, attempt, **kwargs):
        return dict(name="manduo_" + kind, arguments=dict(
            action=action, runId=run, sequenceId="seq-1", cueId="cue", attemptId=attempt, **kwargs))

    def generate(kind, attempt, key=None):
        params = dict(selection={}, input={}, sources=[]) if kind == "music" else dict(
            kind="tts", billingClass="localFree", input=dict(target=dict(kind="artifact")))
        return step(kind, "generate", attempt, requestKey=key or attempt, params=params)

    def stored(attempt):
        with closing(sqlite3.connect(project / "project.manduo")) as con:
            return con.execute("""select state,request_key,host_task_id,change_set_id from roughcut_audio_link
                where run_id=? and attempt_id=?""", (run, attempt)).fetchone()

    def response(method, content):
        answers.write_text(json.dumps({**original, method: content}), encoding="utf8")

    def denial(code, **more):
        return dict(structuredContent=dict(ok=False, error=dict(code=code, userSpeech="fixture"), **more))

    def host_result(outcome, code="TTS_INSTALLATION_REPAIR", **extra):
        # Mirror the CLI's error envelope. The fixture exits nonzero so that
        # CreatorProcess adds its outer failure code, as in a real submission.
        detail = dict(nextToolId=None, retryable=False, writeOutcome=outcome,
                      remedy="Inspect the original error code and reread the target before any new write.")
        detail.update(extra)
        error = dict(code=code, logCode=code, userSpeech="fixture", detail=detail)
        return dict(structuredContent=dict(ok=False, toolId="generation.submit", error=error,
                                          summary="fixture", timelineChanged=False))

    invoke("create", project, "film", "Demo")
    run = start()
    for invalid in ({"forbidden": 1}, {"input": 1}, {"sources": {}}):
        bad = generate("music", "bad")
        bad["arguments"]["params"].update(invalid)
        assert batch(bad, ok=False)["code"] == "invalid_music_parameter"
        assert stored("bad") is None and not calls.exists()

    for kind, attempt, method, reply in [
        ("music", "blocked", "audio.change.prepare", dict(ok=True, data=dict(readyToApply=False))),
        ("music", "invalid", "audio.change.prepare", denial("INVALID_ACTION_FIELDS")),
        ("speech", "grant", "generation.submit", denial("COST_GRANT_EXPIRED")),
        ("speech", "model", "generation.submit", denial("TTS_INSTALLATION_MISSING")),
        ("speech", "option", "generation.submit", denial("TTS_OPTION_UNSUPPORTED")),
        ("speech", "repair", "generation.submit", host_result("nothingWritten")),
        ("speech", "reference", "generation.submit", host_result("nothingWritten", "TTS_REFERENCE_INVALID")),
    ]:
        response(method, reply)
        request = generate(kind, attempt)
        result = batch(request, ok=False)
        assert result["submitted"] is False and stored(attempt) == ("failed", attempt, None, None), result
        if "structuredContent" in reply:
            assert result["error"] == reply["structuredContent"]["error"]
            if attempt == "repair":
                assert result["code"] == "speech_host_call_failed" and result["toolId"] == "generation.submit"
        saved = calls.read_bytes()
        assert batch(request, ok=False)["code"] == "audio_submission_refused"
        assert batch(generate(kind, attempt + "-reuse", attempt), ok=False)["code"] == "request_key_conflict"
        assert batch(step(kind, "status", attempt))["data"] == dict(status="failed", submitted=False, requestKey=attempt)
        assert calls.read_bytes() == saved

    answers.write_text(json.dumps(original), encoding="utf8")
    for rev, (kind, attempt, refs) in enumerate([("music", "good-score", [a, b]), ("speech", "good-voice", [c])]):
        task = batch(generate(kind, attempt))["data"]["taskId"]
        assert task == refs[0]["taskId"]
        status = batch(step(kind, "status", attempt))
        reviews = []
        for ref in refs:
            heard = batch(step(kind, "review", attempt, **ref))["data"]
            reviews.append(dict(ref, reason="fixture", heardRangesMs=[dict(startMs=0, endMs=500,
                                                                    evidenceRef=heard["evidenceRef"])]))
        choice = batch(step(kind, "select", attempt, choiceRevision=status["choiceRevision"], reviews=reviews, **refs[0]))
        placement = dict(refs[0], choiceRevision=choice["choiceRevision"], expectedRevision=rev,
                         requestId=attempt, trackId=attempt, begin=0, createTrack=True)
        done = batch(step(kind, "preview", attempt, **placement),
                     step(kind, "commit", attempt, **placement, previewRef={"$ref":"s1#/previewRef"}))
        assert done["revision"] == rev + 1
    assert batch(dict(name="manduo_run_finish", arguments=dict(runId=run)))["run"]["status"] == "completed"
    print("PASS refused attempts retained, corrected keys selected, placed and completed on the original run")

    run = start()
    for kind, attempt, method, reply in [
        ("music", "timeout", "audio.change.prepare", dict(ok=False, code="motion_outcome_unknown")),
        ("speech", "offline", "generation.submit", dict(ok=False, code="motion_host_unavailable")),
        ("speech", "unknown", "generation.submit", denial("GENERATION_SUBMIT_FAILED")),
        ("speech", "guard", "generation.submit", host_result("unknown")),
        ("speech", "committed", "generation.submit", host_result("committedThenFailed")),
        ("speech", "task", "generation.submit", host_result("nothingWritten", taskId="accepted")),
        ("speech", "receipt", "generation.submit", host_result("nothingWritten", receipt=dict(jobId="job"))),
        ("speech", "contradiction", "generation.submit", host_result("nothingWritten", writesPerformed=True)),
        ("speech", "other-code", "generation.submit", host_result("nothingWritten", "GENERATION_SUBMIT_FAILED")),
        ("speech", "conflict", "generation.submit", denial("INVALID_ACTION_FIELDS", data=dict(taskId="sent"))),
        ("speech", "bad-receipt", "generation.submit", denial("COST_GRANT_EXPIRED", jobId="queued")),
        ("speech", "missing-id", "generation.submit", dict(ok=True, data={})),
    ]:
        response(method, reply)
        request = generate(kind, attempt)
        result = batch(request, ok=False)
        assert result.get("submitted") is not False
        if attempt == "guard":
            assert result["code"] == "speech_host_call_failed"
            assert result["error"] == reply["structuredContent"]["error"]
        assert stored(attempt) == ("intent", attempt, None, None)
        saved = calls.read_bytes()
        assert batch(request, ok=False)["code"] == "audio_submission_unknown"
        assert batch(step(kind, "status", attempt), ok=False)["code"] == "audio_submission_unknown"
        assert calls.read_bytes() == saved

    # A pending request must stay pending even while another cue in the
    # original run corrects a known refusal by adopting an existing narration.
    response("generation.submit", host_result("nothingWritten"))
    def other_cue(command):
        command["arguments"]["cueId"] = "other"
        return command
    assert batch(other_cue(generate("speech", "other-repair")), ok=False)["submitted"] is False
    saved = calls.read_bytes()
    adopted = other_cue(step("speech", "adopt", "reuse", requestKey="reuse", params=dict(taskId=c["taskId"])))
    assert batch(adopted)["data"]["taskId"] == c["taskId"]
    assert batch(other_cue(step("speech", "candidates", "reuse")))["items"][0]["source"] == c
    assert [json.loads(row)[0] for row in calls.read_bytes()[len(saved):].splitlines()] == ["task.get"]
    assert stored("guard") == ("intent", "guard", None, None)
    print("PASS original unknown retained, confirmed refusal on another cue corrected by existing audio")

    response("change.apply", denial("INVALID_ACTION_FIELDS"))
    request = generate("music", "applying")
    batch(request, ok=False)
    assert stored("applying") == ("prepared", "applying", None, "cs")
    saved = calls.read_bytes()
    assert batch(request, ok=False)["code"] == "audio_submission_unknown"
    assert [json.loads(row)[0] for row in calls.read_bytes()[len(saved):].splitlines()] == ["change.status"]
    assert batch(dict(name="manduo_run_finish", arguments=dict(runId=run)), ok=False)["error"]["code"] == "audio_incomplete"
    print("PASS transport and ambiguous outcomes remain pending, no repeated submissions or apply")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        check(Path(sys.argv[1]).resolve(), Path(work))
