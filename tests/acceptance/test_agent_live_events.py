"""A05/A07/A10. Real isolated native editor + stdio MCP + persisted receipts."""
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import time

from jsonschema import Draft202012Validator
from test_agent_workspace import wait_for
from test_reference_breakdown import McpClient, make_color_concat_mp4


def stamp(frame):
    return {"pts": frame, "timeBase": {"num": 1, "den": 25}}


def insert(asset, i):
    return dict(op="insertClip", assetVersionId=asset, clipId=f"c{i}", trackId="V1",
                timeline=dict(begin=i*20, end=(i+1)*20), sourceStart=stamp(0), sourceEnd=stamp(20))


def check_gap(project, run, client, call, asset):
    # Only this test's newly created run is affected. No event, edit or source
    # is deleted. Simulate a cursor advancing ahead of its durable event.
    rid = run["runId"]
    sequence = run["sequenceId"]
    db = Path(project["path"]) / "project.manduo"
    assert run["projectId"] == project["projectId"] and run["eventCursor"] == 1

    def set_cursor(old, new):
        with sqlite3.connect(db.as_uri()+"?mode=rw", uri=True) as conn:
            cur = conn.execute("UPDATE roughcut_run SET event_cursor=? WHERE run_id=? "
                               "AND project_id=? AND status='running' AND event_cursor=?",
                               (new, rid, project["projectId"], old))
            assert cur.rowcount == 1

    def refused():
        probe = dict(projectId=project["projectId"], sequenceId=sequence, requestId="gap-probe",
                     runId=rid, expectedRevision=run["revision"], operations=[insert(asset, 0)])
        result = client.operation("manduo_commit_edit", {"batch": probe})
        assert result.get("code") == "workspace_binding_refused", result
        assert call("project_status")["revision"] == run["revision"]

    set_cursor(1, 2)
    refused()
    set_cursor(2, 1)
    observed = call("run_observe", runId=rid, observation={"note": "ready"})
    assert observed["eventSeq"] == 2
    set_cursor(2, 3)
    wait_for(lambda: not call("run_status", runId=rid)["canContinue"])
    refused()
    set_cursor(3, 2)
    assert call("run_stop", runId=rid)["run"]["status"] == "stopped"
    print("PASS transient gap recovered, persistent gap revoked subscription and blocked edits", flush=True)


def main(app, mcp, out, gap_only=False):
    out.mkdir(exist_ok=True, parents=True)
    root = Path(tempfile.mkdtemp(prefix="events-", dir=out))
    os.environ.update(MANDUO_TEST_ROOT=str(root), QT_QPA_PLATFORM="offscreen",
                      QT_QUICK_BACKEND="software", QT_LOGGING_TO_CONSOLE="1")
    (root / "test.ini").write_text("[agent]\nfollowLive=false\n", encoding="utf-8")
    schemas = Path(__file__).resolve().parents[2] / "contracts/roughcut/v1"
    validators = {}
    for name in ["run", "event", "observation", "receipt-view"]:
        schema = json.loads((schemas / f"{name}.schema.json").read_text(encoding="utf-8"))
        Draft202012Validator.check_schema(schema)
        validators[name] = Draft202012Validator(schema)
    source = root / "sources"
    source.mkdir()
    make_color_concat_mp4(source / "a.mp4", [("red", 2)], fps=25)
    make_color_concat_mp4(source / "b.mp4", [("blue", 2)], fps=25)
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "color=c=yellow:s=320x180:r=25:d=2",
                    "-f", "lavfi", "-i", "sine=f=440:r=48000:d=2", "-c:v", "libx264", "-c:a", "aac",
                    "-ac", "2", str(source / "av.mp4")], check=True)
    print("evidence", root, flush=True)
    with (root / "editor.log").open("wb") as log:
        editor = subprocess.Popen([str(app)], cwd=app.parent, stdout=log, stderr=subprocess.STDOUT)
        client = None
        try:
            client = McpClient(str(mcp))

            def call(tool, **args):
                result = client.operation("manduo_" + tool, args)
                assert result.get("ok"), (tool, result)
                return result

            def window():
                rows = client.operation("manduo_list_workspaces", {})["workspaces"]
                return next((row for row in rows if row["pid"] == editor.pid), None)

            wid = wait_for(window)["workspaceId"]
            project = call("import_directory", workspaceId=wid, directory=str(source), importId="ev")
            db = Path(project["path"]) / "project.manduo"
            items = call("list_assets")["items"]
            a, b = [item for item in items if not item["hasAudio"]]
            av = next(item for item in items if item["hasAudio"])
            first, second = a["assetVersionId"], b["assetVersionId"]
            sid = project["sequenceId"]
            run = call("run_start", **project["runStart"])["run"]
            rid = run["runId"]
            status = call("run_status", runId=rid)
            assert not status["headlessOk"] and status["visibility"] == "live"
            assert status["run"]["workspaceId"] == wid and status["canContinue"]
            if gap_only:
                return check_gap(project, run, client, call, first)
            target = dict(action="select", assetVersionId=first,
                          sourceStart=dict(pts=0, timeBase=a["timeBase"]),
                          sourceEnd=dict(pts=a["durationTicks"], timeBase=a["timeBase"]))
            for bad in [dict(phase="committed"), dict(note="x"*1025), dict(receiptId="fake"),
                        dict(target={**target, "assetVersionId": "missing"}),
                        dict(target={**target, "action": "committed"}),
                        dict(target={**target, "sourceEnd": target["sourceStart"]}),
                        dict(target={**target, "sourceEnd": stamp(51)}),
                        dict(target={**target, "sourceEnd": dict(pts=a["durationTicks"]+1, timeBase=a["timeBase"])})]:
                result = client.operation("manduo_run_observe", dict(runId=rid, observation=bad))
                assert result.get("error", {}).get("code") == "invalid_observation", result
            assert call("run_status", runId=rid)["run"]["eventCursor"] == status["run"]["eventCursor"]
            print("PASS rejected forged receipts, invalid selection and note overflow", flush=True)

            def batch(request, rev, ops):
                return dict(projectId=project["projectId"], sequenceId=sid, requestId=request, runId=rid,
                            expectedRevision=rev, operations=ops)

            rev = run["revision"]
            blocked = batch("locked", rev, [dict(op="setTrackLock", trackId="V1", locked=True), insert(first, 0)])
            denied = client.operation("manduo_preview_edit", dict(batch=blocked))
            assert not denied["ok"] and denied["revision"] == rev, denied
            event = call("run_status", runId=rid)["events"][-1]
            assert event["phase"] == "preview" and not event["target"]["ok"] and not event["target"]["changes"]
            # A genuine burst, without waiting for the 200 ms editor polling timer.
            clips = batch("thirty", rev, [insert(first, i) for i in range(30)])
            start = time.perf_counter()
            call("run_observe", runId=rid, observation=dict(target={**target, "sourceEnd": stamp(25)}))
            preview = call("preview_edit", batch=clips)
            committed = call("commit_edit", previewRef=preview["previewRef"])
            elapsed = (time.perf_counter()-start)*1000
            assert committed["revision"] == rev+1
            assert committed["receiptId"] == call("commit_edit", batch=clips)["receiptId"]
            conflict = client.operation("manduo_commit_edit", dict(batch={**clips, "operations": [insert(second, 0)]}))
            assert conflict.get("error", {}).get("code") == "request_payload_conflict", conflict
            status = call("run_status", runId=rid)
            assert [row["phase"] for row in status["events"]] == ["ready", "preview", "observe", "preview", "committed"]
            committed_event = status["events"][-1]
            assert status["lastCommit"]["eventSeq"] == committed_event["eventSeq"]
            changes = committed_event["target"]["changes"]
            assert changes == status["events"][-2]["target"]["changes"] and len(changes) == 30
            assert [c["order"] for c in changes] == list(range(30))
            assert [c["after"]["begin"] for c in changes] == list(range(0, 600, 20))
            chunks = []
            for offset in (0, 11, 22):
                page = call("run_status", runId=rid, afterEventSeq=committed_event["eventSeq"]-1,
                            changeOffset=offset, changeLimit=11)["events"][0]["target"]
                assert page["changeCount"] == 30 and page["hasMoreChanges"] == (offset < 22)
                chunks.extend(page["changes"])
            assert chunks == changes
            final = call("run_finish", runId=rid)
            assert final["run"]["status"] == "completed"
            assert call("run_status", runId=rid)["events"][-1]["phase"] == "completed"
            print(f"PASS 30 clips, one revision, paged receipt and replay. Observe to commit {elapsed:.1f} ms", flush=True)
            call("undo", undoToken=committed["undoToken"], requestId="undo-thirty")
            seq = call("dump_sequence", sequenceId=sid)["sequence"]
            assert not any(t["clips"] for t in seq["videoTracks"])
            print("PASS single undo removed all 30 clips", flush=True)

            run = call("run_start", **project["runStart"])["run"]
            rid = run["runId"]
            ops = [
                insert(first, 0),
                dict(op="moveClip", clipId="c0", toTrackId="V2", toBegin=20),
                dict(op="trimClip", clipId="c0", newTimeline=dict(begin=20, end=36),
                     newSourceStart=stamp(0), newSourceEnd=stamp(16)),
                dict(op="replaceClip", clipId="c0", assetVersionId=second, sourceStart=stamp(1), sourceEnd=stamp(17)),
                dict(op="splitClip", clipId="c0", atTimelineFrame=28, rightClipId="right"),
                dict(op="deleteClip", clipId="right"),
                dict(op="setCaptions", cues=[dict(begin=20, end=28, text="测试")]),
                insert(av["assetVersionId"], 3),
                dict(op="setAudioParams", clipId="c3", audio=dict(gainDb=-3, muted=False, fadeInFrames=3, fadeOutFrames=4)),
            ]
            edited = batch("details", run["revision"], ops)
            preview = call("preview_edit", batch=edited)
            edit = call("commit_edit", previewRef=preview["previewRef"])
            status = call("run_status", runId=rid)
            rows = status["events"][-1]["target"]["changes"]
            assert rows == status["events"][-2]["target"]["changes"]
            move = next(row for row in rows if row["op"] == "moveClip")
            assert move["beforeTrackId"] == "V1" and move["trackId"] == "V2"
            assert move["before"]["begin"] == 0 and move["after"]["begin"] == 20
            trim = next(row for row in rows if row["op"] == "trimClip")
            assert trim["before"]["end"] == 40 and trim["after"]["end"] == 36
            swap = next(row for row in rows if row["op"] == "replaceClip")
            assert swap["beforeAssetVersionId"] == first and swap["assetVersionId"] == second
            assert sorted(row["after"]["begin"] for row in rows if row["op"] == "splitClip") == [20, 28]
            removed = next(row for row in rows if row["op"] == "deleteClip")
            assert "after" not in removed and removed["before"] == {"begin": 28, "end": 36}
            assert next(row for row in rows if row["object"] == "captions")["after"] == {"begin": 20, "end": 28}
            sounds = [row for row in rows if row["op"] == "setAudioParams"]
            assert len(sounds) == 2 and sounds[0]["linkGroupId"] == sounds[1]["linkGroupId"]
            for row in sounds:
                assert row["parameters"]["gainDb"] == dict(before=0, after=-3)
                assert row["parameters"]["fadeInFrames"]["after"] == 3
                assert row["parameters"]["fadeOutFrames"]["after"] == 4
            with sqlite3.connect(db.as_uri()+"?mode=ro", uri=True) as conn:
                saved = conn.execute("SELECT body FROM receipt WHERE receipt_id=?", (edit["receiptId"],)).fetchone()
                assert json.loads(saved[0])["changes"] == rows
            print("PASS move, trim, replace, split, delete, caption, linked audio, fades and durable receipt", flush=True)
            for i in range(70):
                call("run_observe", runId=rid, observation=dict(note=f"step {i}"))
            call("run_finish", runId=rid)
            page1 = call("run_status", runId=rid)
            assert len(page1["events"]) == 64 and page1["hasMore"]
            page2 = call("run_status", runId=rid, afterEventSeq=page1["nextEventSeq"])
            assert not page2["hasMore"] and page2["events"][-1]["phase"] == "completed"
            all_events = page1["events"] + page2["events"]
            assert [e["eventSeq"] for e in all_events] == list(range(1, 75))
            assert [e["target"]["note"] for e in all_events if e["phase"] == "observe"] == [f"step {i}" for i in range(70)]
            validators["run"].validate(page2["run"])
            for event in all_events:
                validators["event"].validate(event)
            print("PASS pages 64+10, ordered events including terminal state, run and event schemas", flush=True)
            revert = dict(sequenceId=sid, targetRunId=rid, expectedRevision=edit["revision"], requestId="revert-all")
            plan = call("revert_edit", mode="preview", **revert)
            reverted = call("revert_edit", mode="commit", previewRef=plan["previewRef"], **revert)
            assert reverted["revision"] == edit["revision"]+1
            seq = call("dump_sequence", sequenceId=sid)["sequence"]
            assert not any(t["clips"] for t in seq["videoTracks"]+seq["audioTracks"]) and not seq["captions"]
            print("PASS run compensation restored empty sequence", flush=True)

            run = call("run_start", **project["runStart"])["run"]
            rid = run["runId"]
            fast = batch("fast", run["revision"], [insert(first, 0)])
            start = time.perf_counter()
            call("run_observe", runId=rid, observation=dict(target=target))
            preview = call("preview_edit", batch=fast)
            call("commit_edit", previewRef=preview["previewRef"])
            call("run_finish", runId=rid)
            elapsed = (time.perf_counter()-start)*1000
            all_events = call("run_status", runId=rid)["events"]
            assert [e["phase"] for e in all_events] == ["ready", "observe", "preview", "committed", "completed"]
            after = call("run_status", runId=rid, afterEventSeq=3)["events"]
            assert after == all_events[3:]
            assert call("run_status", runId=rid, afterEventSeq=1)["events"] == all_events[1:]
            print(f"PASS repeated and out-of-order cursor reads. Observe to finish {elapsed:.1f} ms", flush=True)
            check_gap(project, call("run_start", **project["runStart"])["run"], client, call, first)
        finally:
            if client:
                client.close()
            if editor.poll() is None:
                editor.terminate()
            editor.wait(timeout=10)
            if "db" in locals() and db.is_file():
                with sqlite3.connect(db.as_uri()+"?mode=ro", uri=True) as source_db, sqlite3.connect(root / "project.manduo") as copy:
                    source_db.backup(copy)


if __name__ == "__main__":
    main(*(Path(arg).resolve() for arg in sys.argv[1:4]), gap_only="--gap-only" in sys.argv[4:])
