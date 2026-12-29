"""Exercise visible MCP and CLI reads, direct writes and bound edits in a real editor."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

from PIL import Image, ImageChops

from test_agent_workspace import McpClient, make_color_concat_mp4, wait_for


def main(app, mcp, out):
    out.mkdir(exist_ok=True, parents=True)
    root = Path(tempfile.mkdtemp(prefix="timeline-loading-", dir=out)).resolve()
    print("evidence", root, flush=True)
    os.environ.update(MANDUO_TEST_ROOT=str(root), QT_QPA_PLATFORM="offscreen",
                      QT_QUICK_BACKEND="software", QT_LOGGING_TO_CONSOLE="1",
                      SDL_AUDIODRIVER="dummy", TEMP=str(root), TMP=str(root))
    source = root / "media"
    source.mkdir()
    make_color_concat_mp4(source / "take.mp4", [("red", 1), ("blue", 1)], fps=25)
    log = root / "editor.log"
    with log.open("wb") as stream, (root / "steps.jsonl").open("w", encoding="utf-8") as trace:
        editor = subprocess.Popen([str(app), "--record-live-test"], cwd=app.parent,
                                  stdout=stream, stderr=subprocess.STDOUT)
        client = None

        def call(tool, **args):
            result = client.call("manduo_" + tool, args)
            assert result["ok"], (tool, result)
            return result

        def current():
            assert editor.poll() is None, editor.returncode
            return next((w for w in call("list_workspaces")["workspaces"] if w["pid"] == editor.pid), None)

        def lines(offset):
            assert editor.poll() is None, editor.returncode
            with log.open("rb") as reader:
                reader.seek(offset)
                return reader.read().decode("utf-8", errors="replace").splitlines()

        def phase(line):
            return line[6:].strip().partition(" ")[0]

        def phases(offset):
            return [phase(line) for line in lines(offset) if line.startswith("[flow]")]

        def check_flow(label, offset, expected, revision):
            def ended():
                rows = phases(offset)
                return rows and rows[-1] == "" and expected.intersection(rows)

            try:
                wait_for(ended)
            except AssertionError as exc:
                raise AssertionError((label, phases(offset), log)) from exc
            # A logged phase alone can be too short for a frame. Keep the frame names
            # for inspection and require a real window capture inside the interval.
            active = False
            frames = []
            rows = []
            for line in lines(offset):
                if line.startswith("[flow]"):
                    rows.append(phase(line))
                    active = rows[-1] in expected
                elif active and line.startswith("[live-frame] "):
                    frames.append(line.split()[1])
            print(json.dumps(dict(action=label, revision=revision, phases=rows, frames=frames)),
                  file=trace, flush=True)
            assert len(frames) >= 2, (label, rows, log)
            # In the default offscreen layout the original monitor spans the middle third.
            # Two different source frames rule out a status text change with no star field.
            def field(frame):
                with Image.open(root / "frames" / frame) as image:
                    w, h = image.size
                    return image.crop((w*0.27, h*0.12, w*0.54, h*0.37)).convert("L")
            first = field(frames[0])
            assert any(ImageChops.difference(first, field(f)).getextrema()[1] > 40
                       for f in frames[1:]), (label, "no source monitor animation")
            print("PASS", label, rows, flush=True)

        def check_read(label, offset, source, action, *details, outcome="已完成"):
            check_flow(label, offset, {"read"}, rev)
            assert set(phases(offset)) == {"read", ""}, phases(offset)
            assert current()["revision"] == rev
            events = [line for line in lines(offset) if line.startswith("[read] ")]
            visible = [line for line in lines(offset) if line.startswith("[flow] read ")]
            for rows, state in [(events, "正在"), (events, outcome), (visible, outcome)]:
                terms = (source, action, state, *details)
                assert any(all(term in line for term in terms) for line in rows), (terms, rows)
            assert not any("timeline-loading-" in line or "private-id" in line for line in events + visible)
            return events

        try:
            client = McpClient(str(mcp))
            window = wait_for(current)
            project = call("import_directory", workspaceId=window["workspaceId"], directory=str(source))
            assert project["pid"] == editor.pid and project["importSummary"]["registered"] == 1
            check_flow("import", 0, {"pool"}, project["revision"])
            # The editing process knows the project path but did not import the directory.
            client.close()
            client = McpClient(str(mcp))
            opened = call("open_project", path=project["path"])
            assert opened["projectId"] == project["projectId"] and not opened["runId"]
            sid = project["sequenceId"]
            rev = opened["revision"]
            asset, = call("list_assets")["items"]

            def position():
                seq = call("dump_sequence", sequenceId=sid, summaryOnly=True)["sequence"]
                clips = {c["clipId"]: c for track in seq["videoTracks"] for c in track["clips"]}
                assert len(clips) == 5
                clip = clips["take"]
                assert clip["end"] == clip["start"] + 20
                return clip["start"]

            def write(name, begin, operations=None, undo=None, run=None, cli=False):
                nonlocal rev
                offset = log.stat().st_size
                if undo:
                    reply = call("undo", undoToken=undo, requestId=name)
                else:
                    ops = operations or [dict(op="moveClip", clipId="take", toTrackId="V1", toBegin=begin)]
                    batch = dict(projectId=project["projectId"], sequenceId=sid, requestId=name,
                                 expectedRevision=rev, operations=ops)
                    if run:
                        batch["runId"] = run
                    if cli:
                        answer = subprocess.check_output(
                            [str(app.with_name("manduo-cli.exe")), "commit", project["path"], "-"],
                            input=json.dumps(batch).encode(), cwd=app.parent, timeout=60)
                        reply = json.loads(answer)
                    else:
                        reply = call("commit_edit", batch=batch)
                assert reply["ok"] and reply["revision"] == rev + 1, reply
                rev = reply["revision"]
                wait_for(lambda: current()["displayedRevision"] == rev)
                assert position() == begin, name
                if run:
                    seq = call("run_status", runId=run)["lastCommit"]["eventSeq"]
                    wait_for(lambda: current()["presentedCursor"] >= seq)
                    assert call("run_finish", runId=run)["run"]["status"] == "completed"
                check_flow(name, offset, {"cut"} if operations else {"timeline"}, rev)
                if operations:
                    assert any("5 / 5" in line for line in lines(offset) if line.startswith("[flow] cut "))
                return reply

            inserts = [dict(
                op="insertClip", clipId=f"extra-{i}" if i else "take", trackId="V1",
                assetVersionId=asset["assetVersionId"], timeline=dict(begin=i*60, end=i*60+20),
                sourceStart=dict(pts=0, timeBase=dict(num=1, den=25)),
                sourceEnd=dict(pts=20, timeBase=dict(num=1, den=25))) for i in range(5)]
            write("insert", 0, operations=inserts)
            offset = log.stat().st_size
            rejected = client.call("manduo_commit_edit", {"batch": dict(
                projectId=project["projectId"], sequenceId=sid, requestId="conflict",
                expectedRevision=rev-1, operations=inserts)})
            assert not rejected["ok"] and current()["revision"] == rev and position() == 0
            check_flow("conflict", offset, {"timeline"}, rev)
            assert "cut" not in phases(offset)
            move = write("move", 25)

            # These independent reads have no runId. The last, very short one must
            # still be legible, and subsequent events must not restart the animation.
            offset = log.stat().st_size
            assert call("project_status")["revision"] == rev
            assert call("list_assets")["items"][0]["assetVersionId"] == asset["assetVersionId"]
            assert position() == 25
            assert call("asset_detail", assetVersionId=asset["assetVersionId"])["online"]
            events = check_read("mcp-continuous", offset, "MCP", "读取素材详情", "take")
            starts = [line for line in events if "正在" in line]
            actions = ["读取工程状态", "读取素材箱", "读取时间线", "读取素材详情"]
            assert len(starts) == len(actions) and all("MCP" in s and a in s for a, s in zip(actions, starts)), events
            counts = [int(re.search(r"第\s*(\d+)\s*次", s)[1]) for s in starts]
            assert counts == list(range(counts[0], counts[0] + len(actions))), events
            assert phases(offset).count("") == 1, phases(offset)

            cli = app.with_name("manduo-cli.exe")
            offset = log.stat().st_size
            frame = json.loads(subprocess.check_output(
                [str(cli), "call", "manduo_read_source_frames", project["path"], "-"],
                input=json.dumps(dict(assetVersionId=asset["assetVersionId"], frames=[5])).encode(),
                cwd=app.parent, timeout=30))
            assert frame["ok"], frame
            events = check_read("cli-single-frame", offset, "CLI", "读取素材画面", "take", "5", "帧")
            assert not any("打开工程" in line for line in events), events

            offset = log.stat().st_size
            attached = json.loads(subprocess.check_output(
                [str(cli), "call", "manduo_open_project", "-", "-"],
                input=json.dumps(dict(path=project["path"])).encode(), cwd=app.parent, timeout=30))
            assert attached["projectId"] == project["projectId"]
            check_read("cli-explicit-open", offset, "CLI", "打开工程")

            offset = log.stat().st_size
            batch = call("read_source_frames", items=[
                dict(assetVersionId=asset["assetVersionId"], frames=[f]) for f in (3, 13)])
            assert batch["succeededCount"] == 2
            events = check_read("mcp-batch", offset, "MCP", "读取素材画面", "take", "2 / 2", "13", "帧")
            assert any("1 / 2" in line and "第 3 帧" in line for line in events), events

            offset = log.stat().st_size
            rendered = call("review_program_range", sequenceId=sid, beginFrame=23, endFrame=113)
            returned = time.time_ns() // 1000000
            assert rendered["revision"] == rev and rendered["frameCount"] == 90
            assert Path(rendered["outputPath"]).stat().st_size > 1000
            # There must be a window capture with the running range before the
            # operation returns, not just a post-hoc receipt or an idle summary.
            live = False
            for line in lines(offset):
                if line.startswith("[flow]"):
                    live = line.startswith("[flow] read ") and "正在读取成片区间" in line and "23" in line
                elif live and line.startswith("[live-frame] ") and int(line.split()[2]) <= returned:
                    break
            else:
                raise AssertionError(("no in-flight review frame", lines(offset)))
            check_read("mcp-review", offset, "MCP", "读取成片区间", "23", "90", "帧")

            offset = log.stat().st_size
            missing = client.call("manduo_asset_detail", {"assetVersionId": "C:/private-id/not-a-file"})
            assert not missing["ok"] and missing["code"] == "asset_not_found", missing
            check_read("mcp-failed", offset, "MCP", "读取素材详情", outcome="未完成")

            # Interrupt only our own isolated CLI mid-review. A lost connection
            # must neither count as completion nor leave the animation running.
            offset = log.stat().st_size
            with subprocess.Popen([str(cli), "call", "manduo_review_program_range", project["path"], "-"],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, cwd=app.parent) as worker:
                try:
                    worker.stdin.write(json.dumps(dict(sequenceId=sid, beginFrame=0, endFrame=260)).encode())
                    worker.stdin.close()
                    wait_for(lambda: any(s.startswith("[flow] read ") and "CLI" in s and "正在读取成片区间" in s
                                         for s in lines(offset)))
                    # Finishing a newer, overlapping MCP read must restore the
                    # still-running CLI task, even when both target this project.
                    overlap = log.stat().st_size
                    assert call("project_status")["revision"] == rev
                    wait_for(lambda: any(s.startswith("[read] CLI") and "正在读取成片区间" in s
                                         for s in lines(overlap)))
                    assert any(s.startswith("[read] MCP") and "读取工程状态" in s for s in lines(overlap))
                    assert worker.poll() is None
                finally:
                    if worker.poll() is None:
                        worker.terminate()
            check_read("cli-interrupted", offset, "CLI", "读取成片区间", outcome="已中断")

            # An immediate edit should replace a short read without waiting for its timer.
            assert position() == 25
            write("undo", 0, undo=move["undoToken"])
            write("cli-move", 40, cli=True)
            started = call("run_start", **project["runStart"])
            assert started["workspaceId"] == window["workspaceId"]
            write("bound-move", 10, run=started["run"]["runId"])
            client.close()
            client = McpClient(str(mcp))
            assert call("open_project", path=project["path"])["revision"] == rev
            for name, op in [
                ("trim", dict(op="trimClip", clipId="take", newTimeline=dict(begin=10, end=26),
                              newSourceStart=dict(pts=0, timeBase=dict(num=1, den=25)),
                              newSourceEnd=dict(pts=16, timeBase=dict(num=1, den=25)))),
                ("remove", dict(op="deleteClip", clipId="take")),
            ]:
                offset = log.stat().st_size
                preview = call("preview_edit", batch=dict(
                    projectId=project["projectId"], sequenceId=sid, requestId=name,
                    expectedRevision=rev, operations=[op]))
                assert current()["revision"] == rev
                check_flow(name+"-preview", offset, {"timeline"}, rev)
                offset = log.stat().st_size
                reply = call("commit_edit", previewRef=preview["previewRef"])
                rev += 1
                assert reply["revision"] == rev
                wait_for(lambda: current()["displayedRevision"] == rev)
                check_flow(name, offset, {"timeline"}, rev)
                offset = log.stat().st_size
                rows = call("dump_sequence", sequenceId=sid, summaryOnly=True)["sequence"]
                take = [c for t in rows["videoTracks"] for c in t["clips"] if c["clipId"] == "take"]
                assert [c["end"] for c in take] == ([26] if name == "trim" else [])
            check_read("mcp-after-edit", offset, "MCP", "读取时间线", "序列摘要")

            # Same project ID, different root. Rebinding the reader must not notify
            # the window that still has the first project open.
            other = root / "other"
            subprocess.check_output([str(cli), "create", str(other), project["projectId"]], timeout=30)
            offset = log.stat().st_size
            assert call("open_project", path=str(other))["projectId"] == project["projectId"]
            assert call("project_status")["revision"] == 0
            assert call("list_assets")["items"] == []
            wait_for(lambda: sum(line.startswith("[live-frame] ") for line in lines(offset)) >= 4)
            assert not any(line.startswith("[read] ") for line in lines(offset)), lines(offset)
            assert current()["revision"] == rev
            print("PASS headless reads of another project with the same ID stayed isolated", flush=True)
        finally:
            if client:
                client.close()
            if editor.poll() is None:
                editor.terminate()
            editor.wait(timeout=10)


if __name__ == "__main__":
    main(*(Path(arg).resolve() for arg in sys.argv[1:]))
