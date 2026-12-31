"""CUT4 A. Run against a staged Windows runtime with pywin32."""

import os, json, tempfile, math, array, sys, subprocess
from pathlib import Path
from test_speed_ramp import run_ffmpeg, decode_frame_ids, McpClient

cli = Path(sys.argv[1]).resolve()
root = Path(sys.argv[2]).resolve()
root.mkdir(parents=True)
print("scratch", root, flush=True)
os.environ.update(
    MANDUO_TEST_ROOT=str(root),
    QT_QPA_PLATFORM="offscreen",
    SDL_AUDIODRIVER="dummy",
    MLT_REPOSITORY=str(cli.parent / "lib/mlt"),
)
raw = root / "numbered.gray"
with raw.open("wb") as f:
    for i in range(100):
        row = b"".join(bytes([225 if i & (1 << k) else 16]) * 32 for k in range(10))
        f.write(row * 180)
paths = {}
for key, hz in [("old", 440), ("new", 880)]:
    p = root / (key + ".mov")
    run_ffmpeg(
        "-f",
        "rawvideo",
        "-pix_fmt",
        "gray",
        "-s",
        "320x180",
        "-r",
        "25",
        "-i",
        raw,
        "-f",
        "lavfi",
        "-i",
        f"sine=frequency={hz}:sample_rate=48000:duration=4",
        "-ac",
        "2",
        "-c:v",
        "mpeg4",
        "-q:v",
        "1",
        "-c:a",
        "pcm_s16le",
        p,
    )
    paths[key] = str(p)


def invoke(*args, data=None):
    res = subprocess.run(
        [cli, *args],
        capture_output=True,
        input=json.dumps(data).encode() if data != None else None,
        timeout=35,
    )
    try:
        j = json.loads(res.stdout)
    except ValueError:
        raise RuntimeError((res.returncode, res.stdout[:300], res.stderr[-300:]))
    if not j.get("ok", True):
        print("warning", args, json.dumps(j, ensure_ascii=False)[:500])
    return j


def setup(id):
    global project
    project = root / id
    assert invoke("create", project, "demo", "Demo", "25", "1", "320", "180")["ok"]
    for key, path in paths.items():
        assert invoke(
            "import-asset",
            project,
            key,
            key,
            path,
            '{"isCurrent":true,"probeLocal":true}',
        )["ok"]


def commit(i, *ops, mode="commit"):
    batch = dict(
        projectId="demo",
        sequenceId="seq-1",
        expectedRevision=i,
        requestId="req" + str(i),
        operations=ops,
    )
    (project / f"{mode}{i}.json").write_text(json.dumps(batch))
    return invoke(mode, project, "-", data=batch)


def read():
    seq = invoke("dump-sequence", project)["sequence"]
    (project / "snapshot.json").write_text(json.dumps(seq))
    return seq


def src(n):
    return dict(pts=n, timeBase=dict(num=1, den=25))


def clip(c, a, b, track="V1", asset="old", **options):
    return dict(
        op="insertClip",
        trackId=track,
        clipId=c,
        assetVersionId=asset,
        timeline=dict(begin=a, end=b),
        sourceStart=src(0),
        sourceEnd=src(b - a),
        **options,
    )


def export(seq, name, **opts):
    out = root / (name + ".mp4")
    snap = dict(
        sequence=seq,
        media={k: dict(kind="video", hasAudio=True, path=v) for k, v in paths.items()},
        output=opts,
    )
    (root / (name + ".json")).write_text(json.dumps(snap))
    print(name, invoke("export-snapshot", "-", out, data=snap))
    return out


def tone(out, start, expected):
    pcm = array.array(
        "f",
        run_ffmpeg("-i", out, "-vn", "-ac", "1", "-ar", "48000", "-f", "f32le", "-"),
    )
    samples = pcm[int(start * 48000) : int(start * 48000) + 12000]

    def amplitude(hz):
        return (
            abs(
                sum(
                    s
                    * complex(
                        math.cos(t * hz * math.pi / 24000),
                        math.sin(t * hz * math.pi / 24000),
                    )
                    for t, s in enumerate(samples)
                )
            )
            * 2
            / len(samples)
        )

    good, bad = amplitude(expected), amplitude(1320 - expected)
    print(out.name, start, expected, good, bad, flush=True)
    assert good > 0.05 and bad < good * 0.01


def ripple_fixture(name):
    setup(name)
    cues = [dict(begin=10, end=40, text="A"), dict(begin=110, end=150, text="B")]
    assert commit(
        0,
        clip("a", 0, 100),
        clip("b", 100, 200),
        dict(op="setCaptions", cues=cues),
        dict(op="setMarker", frame=25, name="old"),
        dict(op="setMarker", frame=125, name="new"),
    )["ok"]


def check_ripple(seq):
    assert [(c["text"], c["begin"], c["end"]) for c in seq["captions"]] == [
        ("B", 10, 50)
    ], seq["captions"]
    assert [(m["name"], m["frame"]) for m in seq["markers"]] == [("new", 25)], seq[
        "markers"
    ]
    assert all(len(seq[k][0]["clips"]) == 1 for k in ["videoTracks", "audioTracks"])


def prepare():
    setup("speed")
    assert commit(0, clip("a", 0, 100))["ok"]
    speed = dict(
        durationMode="ripple",
        preservePitch=False,
        keys=[
            dict(source=0, speed=2, preset="hold", lastPreset="hold"),
            dict(source=50, speed=1, preset="linear", lastPreset="linear"),
        ],
    )
    assert commit(
        1, dict(op="setSpeedCurve", clipId="a", durationMode="ripple", speed=speed)
    )["ok"]
    seq = read()
    a = decode_frame_ids(export(seq, "speed25"))
    b = decode_frame_ids(export(seq, "speed50", fps=50))
    assert (
        len(a) == 75 and len(b) == 150 and a == b[::2] and a[25] == 50 and a[-1] == 99
    )
    setup("gui-audio")
    assert commit(0, clip("a", 0, 100))["ok"]
    ripple_fixture("gui-ripple")
    return a


def desktop(flag="--self-test-cut4"):
    import win32service, win32event, win32con, win32process, uuid

    name = "Cut4" + uuid.uuid4().hex
    desktop = win32service.CreateDesktop(name, 0, win32con.GENERIC_ALL, None)
    startup = win32process.STARTUPINFO()
    startup.lpDesktop = "winsta0\\" + name
    app = cli.parent / "manduo-app.exe"
    for n in ["local", "roaming"]:
        (root / n).mkdir(exist_ok=True)
    env = dict(
        os.environ,
        QT_QPA_PLATFORM="windows",
        QT_QUICK_BACKEND="software",
        LOCALAPPDATA=str(root / "local"),
        APPDATA=str(root / "roaming"),
        MANDUO_REPO=str(Path(__file__).resolve().parents[2]),
        QT_PLUGIN_PATH=str(cli.parent),
        QML_IMPORT_PATH=str(cli.parent / "qml"),
    )
    args = [
        app,
        flag,
        "--self-test-gestures",
        "--self-test-panels",
        "--self-test-layout",
        root,
        paths["old"],
    ]
    handle, thread, pid, _ = win32process.CreateProcess(
        str(app),
        subprocess.list2cmdline(args),
        None,
        None,
        False,
        win32con.CREATE_NO_WINDOW | win32con.CREATE_UNICODE_ENVIRONMENT,
        env,
        str(cli.parent),
        startup,
    )
    if win32event.WaitForSingleObject(handle, 180000) != win32con.WAIT_OBJECT_0:
        raise TimeoutError(pid)
    code = win32process.GetExitCodeProcess(handle)
    print("desktop", code, flush=True)
    assert code == 0, code


def verify(a):
    global project
    assert decode_frame_ids(root / "gui25.mp4") == a
    for name in ["gui50", "gui-rate-copy"]:
        ids = decode_frame_ids(root / (name + ".mp4"))
        assert len(ids) == 150 and ids[::2] == a
    assert decode_frame_ids(root / "gui-copy.mp4") == a + a
    for name in ["gui-drop", "gui-overwrite"]:
        tone(root / (name + ".mp4"), 0.5, 880)
    project = root / "gui-ripple"
    check_ripple(read())
    project = root / "gui-audio"
    assert read()["audioTracks"][0]["clips"][0]["assetVersionId"] == "new"


def audio_checks():
    for how in ["mcp", "picture", "both", "locked"]:
        setup(how)
        assert commit(0, clip("a", 0, 100))["ok"]
        op = clip("ow", 25, 75, asset="new", pictureOnly=how == "picture")
        op["op"] = "overwriteClip"
        if how == "locked":
            before = read()
            assert not commit(
                1, dict(op="setTrackLock", trackId="A1", locked=True), op
            )["ok"]
            assert read() == before
            continue
        if how == "mcp":
            client = McpClient(cli.with_name("manduo-mcp.exe"))
            try:
                assert client.operation("manduo_open_project", dict(path=str(project)))["ok"]
                ret = client.operation(
                    "manduo_commit_edit",
                    dict(
                        batch=dict(
                            projectId="demo",
                            sequenceId="seq-1",
                            expectedRevision=1,
                            requestId="mcp-over",
                            operations=[op],
                        )
                    ),
                )
                assert ret["ok"], ret
            finally:
                client.close()
        else:
            assert commit(1, op)["ok"]
        seq = read()
        out = export(seq, how)
        tone(out, 0.25, 440)
        tone(out, 1.5, 440 if how == "picture" else 880)
        tone(out, 3.25, 440)


def edge_cases():
    setup("edges")
    assert commit(0, clip("a", 0, 100))["ok"]
    before = read()
    assert not commit(
        1, dict(op="setMarker", frame=110, name="bad", binding="clip", clipId="a")
    )["ok"]
    assert read() == before
    assert commit(
        1,
        dict(op="setMarker", frame=20, name="fixed", binding="fixed"),
        dict(op="setMarker", frame=40, name="right"),
        dict(
            op="setCaptions",
            cues=[dict(begin=12, end=42, binding="clip", clipId="a", text="bound")],
        ),
    )["ok"]
    before = read()
    bad = dict(
        op="extractRange",
        timeline=dict(begin=20, end=40),
        tracks=["V1", "A1"],
        splitPrefix="split",
    )
    for mode in ["preview", "commit"]:
        result = commit(2, bad, mode=mode)
        assert not result["ok"] and result["error"]["code"] == "marker_collision"
    assert read() == before
    assert commit(2, dict(op="moveClip", clipId="a", toTrackId="V2", toBegin=5))["ok"]
    cue = read()["captions"][0]
    assert cue["begin"] == 17 and cue["id"] == before["captions"][0]["id"]
    setup("range")
    assert commit(0, clip("a", 0, 100))["ok"]
    seq = read()
    ids = decode_frame_ids(export(seq, "normal50", fps=50))
    assert len(ids) == 200 and ids[::2] == list(range(100))
    snap = json.loads((root / "normal50.json").read_bytes())
    snap.update(beginFrame=25, endFrame=75)
    out = root / "range.mp4"
    assert invoke("export-snapshot", "-", out, data=snap)["ok"]
    assert decode_frame_ids(out)[::2] == list(range(25, 75))
    snap["output"]["fps"] = 1
    snap["sequence"]["videoTracks"][0]["clips"][0]["timeline"]["end"] = 1
    assert not invoke("export-snapshot", "-", root / "bad.mp4", data=snap)["ok"]
    assert not (root / "bad.mp4").exists() and read() == seq
    setup("source")
    assert commit(0, clip("a", 0, 100))["ok"]
    original = Path(paths["old"])
    backup = root / "backup"
    backup.mkdir()
    (backup / "replacement.mov").write_bytes(original.read_bytes())
    foreign = Path(paths["new"]).read_bytes()
    original.write_bytes(foreign)
    try:
        assert invoke("relink", project, backup)["relinked"] == 1
        assert original.read_bytes() == foreign
        assert invoke("package", project, root / "portable")["uniqueFiles"] == 2
    finally:
        original.write_bytes((backup / "replacement.mov").read_bytes())


def hold_and_relink():
    setup("hold")
    assert commit(0, clip("a", 0, 100))["ok"]
    keys = [
        dict(source=0, speed=1),
        dict(source=50, speed=0, holdFrames=25),
        dict(source=100, speed=1),
    ]
    assert commit(
        1,
        dict(
            op="setSpeedCurve",
            clipId="a",
            durationMode="ripple",
            speed=dict(keys=keys, durationMode="ripple", preservePitch=True),
        ),
    )["ok"]
    seq = read()
    a = decode_frame_ids(export(seq, "hold25"))
    b = decode_frame_ids(export(seq, "hold50", fps=50))
    assert len(a) == 125 and len(b) == 250 and a == b[::2] and b[100:150] == [50] * 50
    setup("recover")
    assert commit(0, clip("a", 0, 100))["ok"]
    source = Path(paths["old"])
    backups = root / "safe"
    backups.mkdir()
    copy = backups / "exact.mov"
    copy.write_bytes(source.read_bytes())
    source.write_bytes(Path(paths["new"]).read_bytes())
    client = McpClient(cli.with_name("manduo-mcp.exe"))
    try:
        assert client.operation("manduo_open_project", dict(path=str(project)))["ok"]
        assert client.operation("manduo_relink", dict(path=str(backups)))["relinked"] == 1
        out = root / "relinked.mp4"
        report = client.operation(
            "manduo_export_job", dict(outputPath=str(out), requestId="export-relinked")
        )
        assert report["ok"], report
        tone(out, 0.5, 440)
        assert source.read_bytes() == Path(paths["new"]).read_bytes()
    finally:
        client.close()
        source.write_bytes(copy.read_bytes())


if __name__ == "__main__":
    a = prepare()
    desktop()
    verify(a)
    audio_checks()
    edge_cases()
    hold_and_relink()
    desktop("--self-test-cut4-move")
    print("PASS CUT4 native pointer, keyboard, undo, reopen, copy, retime, CLI and MCP")
