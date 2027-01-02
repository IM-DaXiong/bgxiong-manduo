#!/usr/bin/env python3
"""Acceptance tests for full-timeline range notes (A1, A3, A4, A5, A6) across CLI & MCP."""
from __future__ import annotations
import json
import os
import shutil
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import program_client as pc


def find_bin(name: str) -> Path:
    if len(sys.argv) > 1:
        custom = Path(sys.argv[1]).resolve() / name
        if custom.exists():
            return custom
        raise FileNotFoundError(f"Missing binary: {custom}")
    repo = Path(__file__).resolve().parents[2]
    stage = repo / "build" / "notes-stage" / name
    if stage.exists():
        return stage
    build = repo / "build" / "windows-msvc-x64-release" / name
    if build.exists():
        return build
    raise FileNotFoundError(f"Missing binary: {build}")


def make_media(ffmpeg: str, out_path: Path, color: str, freq: int, duration: float = 12.0) -> None:
    cmd = [
        ffmpeg, "-y", "-loglevel", "error",
        "-f", "lavfi", "-i", f"color=c={color}:s=320x180:r=25:d={duration}",
        "-f", "lavfi", "-i", f"sine=frequency={freq}:sample_rate=48000:duration={duration}",
        "-c:v", "libx264", "-pix_fmt", "yuv420p", "-preset", "ultrafast",
        "-c:a", "aac", "-shortest", str(out_path),
    ]
    subprocess.run(cmd, check=True)


def make_audio(ffmpeg: str, out_path: Path, freq: int, duration: float = 12.0) -> None:
    cmd = [
        ffmpeg, "-y", "-loglevel", "error",
        "-f", "lavfi", "-i", f"sine=frequency={freq}:sample_rate=48000:duration={duration}",
        "-c:a", "pcm_s16le", str(out_path),
    ]
    subprocess.run(cmd, check=True)


def seed_notes_sql(project_dir: Path, sequence_id: str, notes: list[dict]) -> int:
    db = project_dir / "project.manduo"
    con = sqlite3.connect(str(db))
    try:
        con.execute(
            "CREATE TABLE IF NOT EXISTS sequence_notes ("
            "sequence_id TEXT PRIMARY KEY REFERENCES sequence(sequence_id) ON DELETE CASCADE, notes TEXT NOT NULL)"
        )
        con.execute(
            "INSERT OR REPLACE INTO sequence_notes(sequence_id, notes) VALUES(?, ?)",
            (sequence_id, json.dumps(notes, ensure_ascii=False)),
        )
        rev = con.execute("SELECT MAX(revision) FROM revision").fetchone()[0] or 0
        con.commit()
        return int(rev)
    finally:
        con.close()


def mcp_call(mcp: Path, ops: list[tuple[str, dict]], project: Path | None = None, profile: str = "full"):
    msgs = [
        dict(id=1, method="initialize", params=dict(protocolVersion="2025-06-18", capabilities={})),
        dict(method="notifications/initialized"),
        dict(id=2, method="tools/call", params=dict(name="manduo_describe", arguments=dict(view="version"))),
    ]
    nid = 3
    if project is not None:
        msgs.append(dict(id=nid, op="manduo_open_project", args=dict(path=str(project))))
        nid += 1
    for op, args in ops:
        msgs.append(dict(id=nid, op=op, args=args))
        nid += 1
    replies = pc.dialog(mcp, msgs, cwd=mcp.parent, options=["--profile", profile])
    return replies[2:] if project is None else replies[3:]


def main() -> int:
    cli = find_bin("manduo-cli.exe")
    mcp = find_bin("manduo-mcp.exe")
    ffmpeg = shutil.which("ffmpeg") or "ffmpeg"
    with tempfile.TemporaryDirectory(prefix="manduo-notes-acc-") as tmp:
        root = Path(tmp)
        vid = root / "clip.mp4"
        bgm = root / "bgm.wav"
        make_media(ffmpeg, vid, "0x336699", 440, 20.0)
        make_audio(ffmpeg, bgm, 880, 20.0)
        proj = root / "proj"

        # 1. Create project and import video + bgm
        subprocess.run([
            str(cli), "create", str(proj), "np1", "NotesAcc", "25", "1", "320", "180",
        ], check=True)
        iv = pc.cli(cli, "manduo_import_asset", proj, {
            "assetVersionId": "v1", "alias": "clip", "mediaPath": str(vid), "probeLocal": True,
        })
        assert iv["ok"], iv
        ia = pc.cli(cli, "manduo_import_asset", proj, {
            "assetVersionId": "m1", "alias": "bgm", "mediaPath": str(bgm), "probeLocal": True,
        })
        assert ia["ok"], ia

        rev = pc.cli(cli, "manduo_project_status", proj, {})["revision"]
        ins = pc.cli(cli, "manduo_commit_edit", proj, {"batch": {
            "projectId": "np1", "sequenceId": "seq-1", "expectedRevision": rev, "requestId": "seed-clips",
            "operations": [
                {"op": "insertClip", "trackId": "V1", "clipId": "c1", "assetVersionId": "v1",
                 "timeline": {"begin": 0, "end": 250},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 25}},
                 "sourceEnd": {"pts": 250, "timeBase": {"num": 1, "den": 25}}, "pictureOnly": True},
                {"op": "insertClip", "trackId": "A1", "clipId": "a1", "assetVersionId": "m1",
                 "timeline": {"begin": 0, "end": 500},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 25}},
                 "sourceEnd": {"pts": 500, "timeBase": {"num": 1, "den": 25}}},
            ],
        }})
        assert ins["ok"], ins
        rev = ins["revision"]

        # 2. Export baseline before notes (A5: export identical before & after notes)
        out_before = root / "before.mp4"
        exp_b = pc.cli(cli, "manduo_export_job", proj, {
            "sequenceId": "seq-1", "outputPath": str(out_before), "codec": "h264", "view": "full",
        })
        assert exp_b["ok"], exp_b

        # 3. Verify discovery in lite/standard/full finds Chinese "便签" and English "notes"
        for prof in ("lite", "standard", "full"):
            r_zh = mcp_call(mcp, [("manduo_find_marked_clips", {"view": "notes"})], proj, prof)
            body = pc.native(r_zh[0])
            assert body["ok"] and body["total"] == 0 and body["notes"] == [], (prof, body)
            # Discovery query via manduo_find
            find_r = pc.dialog(mcp, [
                dict(id=1, method="initialize", params=dict(protocolVersion="2025-06-18", capabilities={})),
                dict(method="notifications/initialized"),
                dict(id=2, method="tools/call", params=dict(name="manduo_find", arguments={"query": "便签"})),
                dict(id=3, method="tools/call", params=dict(name="manduo_find", arguments={"query": "notes"})),
            ], cwd=mcp.parent, options=["--profile", prof])
            assert any(op["operationId"] == "manduo_find_marked_clips" for op in pc.body(find_r[1])["operations"]), prof
            assert any(op["operationId"] == "manduo_find_marked_clips" for op in pc.body(find_r[2])["operations"]), prof
        print("PASS discovery (zh/en) and 0-note read across lite/standard/full")

        # 4. Seed 10 empty notes (A3) with one overlap and test read + hits + dump redaction
        ten_notes = [
            {"id": f"n{i}", "begin": i * 40 + 10, "end": i * 40 + 35, "text": ""}
            for i in range(1, 11)
        ]
        # Force overlap between n2 and n3
        ten_notes[1] = {"id": "n2", "begin": 80, "end": 120, "text": ""}
        ten_notes[2] = {"id": "n3", "begin": 100, "end": 140, "text": ""}
        rev = seed_notes_sql(proj, "seq-1", ten_notes)

        # Separate MCP session reads all 10 empty notes with hits
        replies = mcp_call(mcp, [
            ("manduo_find_marked_clips", {"view": "notes", "includeHits": True}),
            ("manduo_dump_sequence", {"summaryOnly": True}),
            ("manduo_dump_sequence", {"summaryOnly": False}),
        ], proj, "full")
        read_res = pc.native(replies[0])
        assert read_res["ok"] and read_res["total"] == 10 and len(read_res["notes"]) == 10, read_res
        assert [n["index"] for n in read_res["notes"]] == list(range(1, 11))
        assert all(n["text"] == "" for n in read_res["notes"])
        # n10 [410,435) hits A1 only (V1 ends at 250)
        n10_hits = read_res["notes"][9]["hits"]
        assert any(h["trackId"] == "A1" for h in n10_hits) and not any(h["trackId"] == "V1" for h in n10_hits)
        # dump_sequence includes noteCount and strips raw notes text
        dump_sum = pc.native(replies[1])
        dump_full = pc.native(replies[2])
        assert dump_sum["sequence"]["noteCount"] == 10
        assert dump_full["sequence"]["noteCount"] == 10
        assert "notes" not in dump_full["sequence"]
        print("PASS A3 read 10 empty notes, hits, dump redaction")

        # 5. Export after notes -> duration/stream identity identical (A5)
        out_after = root / "after.mp4"
        exp_a = pc.cli(cli, "manduo_export_job", proj, {
            "sequenceId": "seq-1", "outputPath": str(out_after), "codec": "h264", "view": "full",
        })
        assert exp_a["ok"], exp_a
        probe = lambda p: json.loads(subprocess.check_output([
            shutil.which("ffprobe") or "ffprobe", "-v", "error", "-show_entries",
            "format=duration:stream=codec_type,nb_frames", "-of", "json", str(p),
        ]))
        pb, pa = probe(out_before), probe(out_after)
        assert pb["format"]["duration"] == pa["format"]["duration"], (pb, pa)
        assert pb["streams"] == pa["streams"], (pb, pa)
        print("PASS A5 export identical before/after notes")

        # 6. Write text for notes #2 and #5 only (A3), preview + commit, verify rest unchanged
        n2_id, n5_id = read_res["notes"][1]["id"], read_res["notes"][4]["id"]
        msgs = [
            dict(id=1, method="initialize", params=dict(protocolVersion="2025-06-18", capabilities={})),
            dict(method="notifications/initialized"),
            dict(id=2, method="tools/call", params=dict(name="manduo_describe", arguments=dict(view="version"))),
            dict(id=3, op="manduo_open_project", args=dict(path=str(proj))),
            dict(id=4, op="manduo_preview_edit", args={"batch": {
                "projectId": "np1", "sequenceId": "seq-1", "expectedRevision": rev,
                "requestId": "note-text-batch-1",
                "operations": [
                    {"op": "setNoteText", "id": n2_id, "text": "第二段换镜头"},
                    {"op": "setNoteText", "id": n5_id, "text": "第五段人声加清晰"},
                ],
            }}),
        ]
        prev_replies = pc.dialog(mcp, msgs, cwd=mcp.parent, options=["--profile", "lite"])
        prv = pc.native(prev_replies[3])
        assert prv["ok"] and prv.get("previewRef"), prv

        # Commit using previewRef inside same session
        msgs2 = msgs + [
            dict(id=5, op="manduo_commit_edit", args={"previewRef": prv["previewRef"]}),
        ]
        # Need fresh previewRef in same session -> do in one dialog
        msgs_one = [
            dict(id=1, method="initialize", params=dict(protocolVersion="2025-06-18", capabilities={})),
            dict(method="notifications/initialized"),
            dict(id=2, method="tools/call", params=dict(name="manduo_describe", arguments=dict(view="version"))),
            dict(id=3, op="manduo_open_project", args=dict(path=str(proj))),
            dict(id=4, op="manduo_preview_edit", args={"batch": {
                "projectId": "np1", "sequenceId": "seq-1", "expectedRevision": rev,
                "requestId": "note-text-batch-2",
                "operations": [
                    {"op": "setNoteText", "id": n2_id, "text": "第二段换镜头"},
                    {"op": "setNoteText", "id": n5_id, "text": "第五段人声加清晰"},
                ],
            }}),
            dict(id=5, method="tools/call", params=dict(name="manduo_run", arguments={
                "programVersion": 1, "programId": "commit-notes",
                "catalogRev": "IGNORED", "rulesRev": "IGNORED",
                "steps": [], "return": None,
            })),
        ]
        # Use CLI program with $ref for clean preview->commit
        steps = [
            pc.instruction("p", "manduo_preview_edit", pc.literal({"batch": {
                "projectId": "np1", "sequenceId": "seq-1", "expectedRevision": rev,
                "requestId": "note-text-batch-3",
                "operations": [
                    {"op": "setNoteText", "id": n2_id, "text": "第二段换镜头"},
                    {"op": "setNoteText", "id": n5_id, "text": "第五段人声加清晰"},
                ],
            }})),
            pc.instruction("c", "manduo_commit_edit", {"previewRef": {"$ref": "p#/previewRef"}}),
        ]
        c_out = pc.cli_many(cli, proj, steps, {"$ref": "c#"})
        assert c_out["ok"], c_out
        new_rev = c_out["revision"]

        # Read back from a fresh MCP session
        rb = pc.native(mcp_call(mcp, [
            ("manduo_find_marked_clips", {"view": "notes"}),
            ("manduo_find_marked_clips", {"view": "notes", "emptyOnly": True}),
        ], proj, "lite")[0])
        assert rb["notes"][1]["text"] == "第二段换镜头"
        assert rb["notes"][4]["text"] == "第五段人声加清晰"
        assert sum(1 for n in rb["notes"] if n["text"] == "") == 8
        # Verify emptyOnly preserves original 1-based indices
        rb_empty = pc.native(mcp_call(mcp, [("manduo_find_marked_clips", {"view": "notes", "emptyOnly": True})], proj, "lite")[0])
        assert rb_empty["total"] == 8 and 2 not in [n["index"] for n in rb_empty["notes"]] and 5 not in [n["index"] for n in rb_empty["notes"]]

        # Receipt lookup (A6) and no note text in receipt
        rcpt = pc.cli(cli, "manduo_edit_receipt", proj, {"requestId": "note-text-batch-3"})
        assert rcpt["ok"] and "第二段换镜头" not in json.dumps(rcpt, ensure_ascii=False), rcpt

        # Clear #2 back to empty -> still 10 notes
        clr_steps = [
            pc.instruction("p", "manduo_preview_edit", pc.literal({"batch": {
                "projectId": "np1", "sequenceId": "seq-1", "expectedRevision": new_rev,
                "requestId": "note-clear-2",
                "operations": [{"op": "setNoteText", "id": n2_id, "text": ""}],
            }})),
            pc.instruction("c", "manduo_commit_edit", {"previewRef": {"$ref": "p#/previewRef"}}),
        ]
        clr_out = pc.cli_many(cli, proj, clr_steps, {"$ref": "c#"})
        assert clr_out["ok"], clr_out
        new_rev = clr_out["revision"]
        rb2 = pc.cli(cli, "manduo_find_marked_clips", proj, {"view": "notes"})
        assert rb2["total"] == 10 and rb2["notes"][1]["text"] == ""
        print("PASS A3 fill, clear, emptyOnly index preservation, receipt redaction")

        # 7. Reject stale revision, external addNote/setNoteRange/deleteNote, duplicate IDs, conflicting args (H04/H05/A6)
        stale = pc.cli(cli, "manduo_preview_edit", proj, {"batch": {
            "projectId": "np1", "sequenceId": "seq-1", "expectedRevision": rev,
            "requestId": "stale-1",
            "operations": [{"op": "setNoteText", "id": n2_id, "text": "过期写入"}],
        }}, ok=None)
        assert not stale["ok"] and stale["error"]["code"] == "revision_conflict", stale

        for bad_op in (
            {"op": "addNote", "id": "x1", "begin": 0, "end": 10, "text": ""},
            {"op": "setNoteRange", "id": n2_id, "begin": 0, "end": 10},
            {"op": "deleteNote", "id": n2_id},
            {"op": "setNoteText", "id": n2_id, "text": "ok", "begin": 0},
        ):
            r_bad = pc.cli(cli, "manduo_preview_edit", proj, {"batch": {
                "projectId": "np1", "sequenceId": "seq-1", "expectedRevision": new_rev,
                "requestId": f"bad-{bad_op['op']}", "operations": [bad_op],
            }}, ok=None)
            assert not r_bad["ok"], (bad_op, r_bad)

        dup = pc.cli(cli, "manduo_preview_edit", proj, {"batch": {
            "projectId": "np1", "sequenceId": "seq-1", "expectedRevision": new_rev,
            "requestId": "dup-1",
            "operations": [
                {"op": "setNoteText", "id": n2_id, "text": "a"},
                {"op": "setNoteText", "id": n2_id, "text": "b"},
            ],
        }}, ok=None)
        assert not dup["ok"], dup

        conflict = pc.cli(cli, "manduo_find_marked_clips", proj, {"view": "notes", "labelColor": "red"}, ok=None)
        assert not conflict["ok"] and conflict["code"] == "CONFLICTING_ARGUMENTS", conflict
        conflict2 = pc.cli(cli, "manduo_find_marked_clips", proj, {"emptyOnly": True}, ok=None)
        assert not conflict2["ok"] and conflict2["code"] == "CONFLICTING_ARGUMENTS", conflict2
        print("PASS H04/H05/A6 rejections (stale, internal ops, extra fields, duplicates, arg conflicts)")

        # 8. 11 notes pagination + oversized text continuation + multi-sequence ambiguity (A3/A6)
        eleven = list(ten_notes) + [{"id": "n11", "begin": 450, "end": 490, "text": "超长中文" * 6000}]
        new_rev = seed_notes_sql(proj, "seq-1", eleven)
        p1 = pc.cli(cli, "manduo_find_marked_clips", proj, {"view": "notes", "limit": 5})
        assert p1["ok"] and p1["total"] == 11 and len(p1["notes"]) == 5 and p1["nextCursor"], p1
        p2 = pc.cli(cli, "manduo_find_marked_clips", proj, {"view": "notes", "limit": 5, "cursor": p1["nextCursor"]})
        assert p2["ok"] and len(p2["notes"]) == 5 and p2["nextCursor"], p2
        p3 = pc.cli(cli, "manduo_find_marked_clips", proj, {"view": "notes", "limit": 5, "cursor": p2["nextCursor"]})
        assert p3["ok"] and len(p3["notes"]) == 1 and p3["nextCursor"] is None, p3
        big = p3["notes"][0]
        assert big["id"] == "n11" and not big["textComplete"] and big["nextTextOffset"] > 0
        # Continue oversized text via noteId + textOffset
        cont = pc.cli(cli, "manduo_find_marked_clips", proj, {
            "view": "notes", "noteId": "n11", "textOffset": big["nextTextOffset"],
        })
        assert cont["ok"] and len(cont["notes"]) == 1
        assert cont["notes"][0]["text"] + "" != "" and len(big["text"] + cont["notes"][0]["text"]) > len(big["text"])
        # Multi-sequence ambiguity returns SEQUENCE_REQUIRED
        cp = pc.cli(cli, "manduo_sequence", proj, {
            "action": "copy", "sequenceId": "seq-1", "expectedRevision": new_rev,
            "requestId": "seq-copy-notes", "name": "CopySeq",
        })
        assert cp["ok"], cp
        ambig = pc.cli(cli, "manduo_find_marked_clips", proj, {"view": "notes"}, ok=None)
        assert not ambig["ok"] and ambig["code"] == "SEQUENCE_REQUIRED" and len(ambig["sequences"]) == 2, ambig
        print("PASS 11-note pagination, UTF-8 continuation, multi-sequence SEQUENCE_REQUIRED")

        # 9. A4: Uniform edit (-3 dB) on union of overlapping note ranges on A1 (no double apply, gaps untouched)
        rb_a4 = pc.cli(cli, "manduo_find_marked_clips", proj, {
            "sequenceId": "seq-1", "view": "notes", "includeHits": True,
        })
        # Union of [80, 120) and [100, 140) is [80, 140) -> apply once on A1 clip a1
        union_begin, union_end = 80, 140
        ops_a4 = [
            {"op": "splitClip", "clipId": "a1", "atTimelineFrame": union_begin, "rightClipId": "a1_mid"},
            {"op": "splitClip", "clipId": "a1_mid", "atTimelineFrame": union_end, "rightClipId": "a1_tail"},
            {"op": "setAudioParams", "clipId": "a1_mid", "audio": {
                "gainDb": -3.0, "fadeInFrames": 0, "fadeOutFrames": 0, "muted": False,
            }},
        ]
        a4_steps = [
            pc.instruction("p", "manduo_preview_edit", pc.literal({"batch": {
                "projectId": "np1", "sequenceId": "seq-1", "expectedRevision": cp["revision"],
                "requestId": "a4-duck-union", "operations": ops_a4,
            }})),
            pc.instruction("c", "manduo_commit_edit", {"previewRef": {"$ref": "p#/previewRef"}}),
        ]
        a4_out = pc.cli_many(cli, proj, a4_steps, {"$ref": "c#"})
        assert a4_out["ok"], a4_out
        seq_after = pc.cli(cli, "manduo_dump_sequence", proj, {"sequenceId": "seq-1"})["sequence"]
        a1_clips = seq_after["audioTracks"][0]["clips"]
        gains = {(c["timeline"]["begin"], c["timeline"]["end"]): c["audio"]["gainDb"] for c in a1_clips}
        assert gains[(0, 80)] == 0.0 and gains[(80, 140)] == -3.0 and gains[(140, 500)] == 0.0, gains
        print("PASS A4 union range audio edit (-3 dB once, outside untouched)")

    print("PASS test_timeline_notes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
