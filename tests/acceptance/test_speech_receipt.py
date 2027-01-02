"""Pass manduo-cli. The test ASR server exercises terminal Any2Text receipts, without a host."""
import program_client as pc
import json
import os
import shutil
import sqlite3
import time
from pathlib import Path
import subprocess
import sys
import tempfile
import wave


def serve(case):
    for line in sys.stdin:
        request = json.loads(line)
        if "id" not in request:
            continue
        if request["method"] == "initialize":
            result = dict(capabilities={"tools": {}})
        else:
            i = Path(os.environ["ANY2TEXT_INPUT_ROOT"])
            o = Path(os.environ["ANY2TEXT_OUTPUT_ROOT"])
            item = o/"clip.wav.srt"
            assert (i/"clip.wav").is_file() and o.is_dir() and i.parent == o.parent
            params = request["params"]
            if params["name"] == "any2text_start":
                assert params["arguments"].get("modelId") == (None if case.startswith("default") else "installed")
                data = dict(batchId="test", running=True, total=1, files=[], modelId="installed")
            else:
                assert params["name"] == "any2text_status" and params["arguments"]["batchId"] == "test"
                if case != "missing":
                    end = {"overrun":670, "edge":500}.get(case, 220)
                    item.write_text(f"1\n00:00:00,010 --> 00:00:00,{end:03d}\n样本\n\n", encoding="utf8")
                output = o/"different.srt" if case == "mismatch" else item
                row = dict(status="saved", output=str(output))
                if case == "failed":
                    row = dict(status="failed", error="未识别到语音")
                if case == "skipped":
                    row["status"] = "skipped"
                data = dict(batchId="test", running=False, files=[row], modelId="installed")
            data.update(modelName="Test", modelSelection="default" if case.startswith("default") else "explicit",
                        timing="segmentTimed")
            if case == "default2":
                data["modelId"] = "other"
            if case == "wrong" or (case == "changed" and not data["running"]):
                data["modelId"] = "wrong"
            if case == "default_missing":
                del data["modelId"]
            result = dict(isError=False, content=[dict(type="text", text=json.dumps(data))])
        print(json.dumps(dict(jsonrpc="2.0", id=request["id"], result=result)), flush=True)


def test(cli, live=False):
    with tempfile.TemporaryDirectory(prefix="语音-") as folder:
        root = Path(folder)
        project, wav = root / "project", root / "input.wav"
        with wave.open(str(wav), "wb") as audio:
            audio.setparams((1, 2, 16000, 0, "NONE", ""))
            audio.writeframes(bytes(32000))
        subprocess.run([cli, "create", project, "test"], check=True, capture_output=True)
        subprocess.run([cli, "import-asset", project, "a", "A", wav], check=True, capture_output=True)
        for case, code in [("failed", "empty_transcript"), ("missing", "asr_no_output"),
                           ("skipped", "asr_file_failed"), ("mismatch", "asr_output_mismatch"),
                           ("overrun", "asr_range_error"), ("edge", ""), ("saved", ""),
                           ("changed", "asr_disconnected"), ("wrong", "asr_model_mismatch"),
                           ("default_missing", "asr_protocol_error"), ("default", ""), ("default2", "")]:
            args = dict(assetVersionId="a", modelId="installed", language="zh", startSec=.4, durationSec=.5,
                        asrCommand=sys.executable, asrArgs=[str(Path(__file__).resolve()), "--serve", case])
            if case.startswith("default"):
                del args["modelId"]
            data=pc.cli(cli,"manduo_transcribe_source",project,args,env=dict(os.environ, ANY2TEXT_INPUT_ROOT="bad", ANY2TEXT_OUTPUT_ROOT="bad"),ok=not bool(code),timeout=30)
            assert data["tempCleaned"], data
            assert not list((project/"cache").glob("speech-stage-*"))
            if code:
                assert not data["ok"] and data["code"] == code, data
            else:
                assert data["ok"] and data["savedToAnalysis"]
                assert data["modelSelection"] == ("default" if case.startswith("default") else "explicit")
                assert data["modelId"] == ("other" if case == "default2" else "installed")
                if case == "saved":
                    saved = data["analysisId"]
                if case == "default":
                    assert data["analysisId"] == saved and data["reusedAnalysis"]
                if case == "default2":
                    assert data["analysisId"] != saved
                assert round(data["segments"][0]["beginSec"], 2) == .41
            print("PASS", case)
        v8(cli, root, wav, live=live)


def interrupt(child):
    if os.name != "nt":
        child.send_signal(2)
        return
    # Same private-console membership check as test_exchange_render.interrupt.
    action = """
import ctypes as c, os, sys, time
pid=int(sys.argv[1])
k=c.windll.kernel32
k.FreeConsole()
assert k.AttachConsole(pid)
try:
    assert k.SetConsoleCtrlHandler(None,True)
    members=(c.c_ulong*3)()
    assert k.GetConsoleProcessList(members,3)==2 and set(members[:2])=={pid,os.getpid()}
    assert k.GenerateConsoleCtrlEvent(0,0)
    time.sleep(.2)
finally:
    k.FreeConsole()
"""
    subprocess.run([sys.executable, "-B", "-c", action, str(child.pid)], check=True, timeout=5,
                   creationflags=subprocess.CREATE_NO_WINDOW)


def find_csc():
    roots = [
        Path(r"C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\Roslyn\csc.exe"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\Roslyn\csc.exe"),
    ]
    for path in roots:
        if path.is_file():
            return path
    vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
    if vswhere.is_file():
        found = subprocess.check_output(
            [str(vswhere), "-latest", "-find", r"MSBuild\**\Roslyn\csc.exe"], text=True
        ).strip().splitlines()
        if found:
            return Path(found[0])
    raise RuntimeError("csc.exe is required to build the Any2Text test double")


def compile_mock(folder):
    src = folder / "mock_any2text.cs"
    exe = folder / "mock-any2text.exe"
    src.write_text(r"""
using System;
using System.IO;
using System.Text;
using System.Threading;
class Mock {
    static string Esc(string s) { return s.Replace("\\","\\\\").Replace("\"","\\\""); }
    static void Reply(int id, string result) {
        Console.WriteLine("{\"jsonrpc\":\"2.0\",\"id\":"+id+",\"result\":"+result+"}");
        Console.Out.Flush();
    }
    static void Main() {
        var utf8 = new UTF8Encoding(false);
        Console.InputEncoding = utf8;
        Console.OutputEncoding = utf8;
        string line;
        while ((line = Console.ReadLine()) != null) {
            int idAt = line.IndexOf("\"id\":");
            if (idAt < 0) continue;
            int id = int.Parse(line.Substring(idAt+5).Split(',', '}')[0]);
            if (line.Contains("\"method\":\"initialize\"")) {
                Reply(id, "{\"capabilities\":{\"tools\":{}}}");
                continue;
            }
            string output = Environment.GetEnvironmentVariable("ANY2TEXT_OUTPUT_ROOT");
            string item = Path.Combine(output, "clip.wav.srt");
            File.WriteAllText(item, "1\n00:00:00,010 --> 00:00:00,220\n\u6837\u672c\n\n", utf8);
            if (Environment.GetEnvironmentVariable("MANDUO_ASR_HOLD") == "1") Thread.Sleep(30000);
            string data = "{\"batchId\":\"test\",\"running\":false,\"total\":1,\"modelId\":\"installed\",\"modelName\":\"Test\",\"modelSelection\":\"default\",\"timing\":\"segmentTimed\",\"files\":[{\"status\":\"saved\",\"output\":\""+Esc(item)+"\"}]}";
            Reply(id, "{\"isError\":false,\"content\":[{\"type\":\"text\",\"text\":\""+Esc(data)+"\"}]}");
        }
    }
}
""", encoding="utf-8")
    subprocess.run([str(find_csc()), "/nologo", "/out:" + str(exe), str(src)], check=True, capture_output=True)
    assert exe.is_file()
    return exe


def api(cli, entry, project, steps, output, env, ok=True, timeout=60):
    version = json.loads(subprocess.check_output(
        [str(cli), "api", "describe", "--project", str(project), "--args", '{"view":"version"}'],
        env=env, timeout=30))
    payload = dict(programVersion=1, catalogRev=version["catalogRev"], programId="t7-"+entry,
                   steps=steps, **{"return": output})
    result = subprocess.run(
        [str(cli), "api", entry, "--project", str(project), "--file", "-"],
        input=json.dumps(payload), capture_output=True, text=True, encoding="utf8",
        env=env, timeout=timeout)
    body = json.loads(result.stdout)
    if ok:
        assert result.returncode == 0 and body.get("state") == "succeeded", body
    return result.returncode, body


def step(op, **args):
    return dict(id="s", op=op, args=args)


def analysis_count(cli, project, env):
    data = pc.cli(cli, "manduo_list_analysis", project, dict(kind="speech_transcript"), env=env)
    return len(data["rows"])


def v8(cli, root, wav, live=False):
    mock = compile_mock(root)
    env = dict(os.environ, MANDUO_ANY2TEXT=str(mock), MANDUO_ASR_HOLD="")
    project = root / "readonly"
    subprocess.run([cli, "create", project, "ro"], check=True, capture_output=True)
    subprocess.run([cli, "import-asset", project, "a", "A", wav], check=True, capture_output=True)
    before_rev = json.loads(subprocess.check_output([cli, "status", project], env=env))["revision"]
    before_n = analysis_count(cli, project, env)

    unsaved = api(cli, "read", project, [step("manduo_transcribe_source", assetVersionId="a",
                                            saveToAnalysis=False, language="zh")],
                  {"$ref": "s#"}, env)
    assert unsaved[1]["output"]["ok"] and unsaved[1]["output"]["savedToAnalysis"] is False, unsaved[1]
    assert json.loads(subprocess.check_output([cli, "status", project], env=env))["revision"] == before_rev
    assert analysis_count(cli, project, env) == before_n
    print("PASS V8 saveToAnalysis false via manduo_read")

    insert = dict(projectId="ro", sequenceId="seq-1", expectedRevision=before_rev, requestId="ins-a",
                  operations=[dict(op="insertClip", trackId="A1", clipId="clip-a", assetVersionId="a",
                                   timeline=dict(begin=0, end=25),
                                   sourceStart=dict(pts=0, timeBase=dict(num=1, den=25)),
                                   sourceEnd=dict(pts=25, timeBase=dict(num=1, den=25)))])
    committed = json.loads(subprocess.check_output([cli, "commit", project, "-"], input=json.dumps(insert).encode(), env=env))
    rev = committed["revision"]
    ranged = api(cli, "read", project, [step("manduo_dump_sequence", sequenceId="seq-1",
                                            range=dict(beginFrame=0, endFrame=25))],
                 {"$ref": "s#/sequence"}, env)[1]["output"]
    clip = ranged["audioTracks"][0]["clips"][0]
    draft = api(cli, "read", project, [step("manduo_transcribe_source", scope="range", clipId="clip-a",
                                           expectedRevision=rev, beginFrame=0, endFrame=25)],
                {"$ref": "s#"}, env)[1]["output"]
    assert draft["ok"] and draft["cues"] and draft["parts"], draft
    part = draft["parts"][0]
    half = 0.5 / 25
    assert abs(clip["sourceSeconds"][0] - part["startSec"]) <= half, (clip, part)
    assert abs((clip["sourceSeconds"][1] - clip["sourceSeconds"][0]) - part["durationSec"]) <= half, (clip, part)
    assert json.loads(subprocess.check_output([cli, "status", project], env=env))["revision"] == rev
    assert analysis_count(cli, project, env) == before_n
    print("PASS V8 timeline draft via manduo_read and V5 sourceSeconds vs parts")

    denied = api(cli, "read", project, [step("manduo_transcribe_source", assetVersionId="a",
                                            asrCommand=str(root / "missing-asr.exe"))],
                 {"$ref": "s#"}, env, ok=False)
    assert denied[0] == 3 and denied[1]["error"]["code"] == "READ_ONLY", denied[1]
    print("PASS V8 asrCommand rejected by manduo_read")

    saved = pc.cli(cli, "manduo_transcribe_source", project, dict(assetVersionId="a", language="zh"), env=env)
    assert saved["ok"] and saved["savedToAnalysis"] is True, saved
    assert analysis_count(cli, project, env) == before_n + 1
    print("PASS V8 default save via manduo_run")

    old = api(cli, "run", project, [step("manduo_transcribe_source", assetVersionId="a",
                                        cancelBeforeWrite=True)],
              {"$ref": "s#"}, env, ok=False)
    assert old[1]["error"]["code"] == "INVALID_ARGUMENTS", old[1]
    print("PASS V8 cancelBeforeWrite rejected")

    hold_env = dict(env, MANDUO_ASR_HOLD="1")
    version = json.loads(subprocess.check_output(
        [str(cli), "api", "describe", "--project", str(project), "--args", '{"view":"version"}'],
        env=hold_env, timeout=30))
    payload = dict(programVersion=1, catalogRev=version["catalogRev"], programId="t7-interrupt",
                   steps=[step("manduo_transcribe_source", assetVersionId="a", language="zh",
                               startSec=0.0, durationSec=0.4)],
                   **{"return": {"$ref": "s#"}})
    request = root / "interrupt.json"
    request.write_text(json.dumps(payload), encoding="utf8")
    options = {}
    if os.name == "nt":
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = subprocess.SW_HIDE
        # CREATE_NEW_PROCESS_GROUP is required for GenerateConsoleCtrlEvent to reach the child.
        options.update(creationflags=subprocess.CREATE_NEW_CONSOLE | subprocess.CREATE_NEW_PROCESS_GROUP,
                       startupinfo=startup)
    before_interrupt = analysis_count(cli, project, env)
    child = subprocess.Popen([str(cli), "api", "run", "--project", str(project), "--file", str(request)],
                             stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                             env=hold_env, **options)
    deadline = time.monotonic() + 20
    saw = False
    while child.poll() is None and time.monotonic() < deadline:
        if list((project / "cache").glob("speech-stage-*/output/clip.wav.srt")):
            interrupt(child)
            saw = True
            break
        time.sleep(0.05)
    raw, err = child.communicate(timeout=20)
    assert saw and child.returncode, (saw, child.returncode, raw[:400], err[:200])
    body = json.loads(raw)
    assert body.get("state") in ("failed", "cancelled") or not body.get("output", {}).get("ok", True), body
    assert analysis_count(cli, project, env) == before_interrupt
    print("PASS V8 interrupt after ASR output, no new analysis")

    if live:
        v9(cli, root, env)
    else:
        print("SKIP V9 live host (pass --live to run)")


def speak_wav(path):
    script = path.with_suffix(".ps1")
    script.write_text(
        "Add-Type -AssemblyName System.Speech\n"
        "$s = New-Object System.Speech.Synthesis.SpeechSynthesizer\n"
        "$s.SelectVoice('Microsoft Huihui Desktop')\n"
        "$s.SetOutputToWaveFile('" + str(path).replace("'", "''") + "')\n"
        "$s.Speak([string]::Join('', [char]0x4ECA, [char]0x5929, [char]0x5929, [char]0x6C14,"
        " [char]0x5F88, [char]0x597D, [char]0x6211, [char]0x4EEC, [char]0x5F00, [char]0x59CB,"
        " [char]0x526A, [char]0x8F91, [char]0x3002, [char]0x4ECA, [char]0x5929, [char]0x5929,"
        " [char]0x6C14, [char]0x5F88, [char]0x597D))\n"
        "$s.Dispose()\n",
        encoding="utf-8-sig")
    subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script)],
                   check=True, capture_output=True)
    assert path.is_file() and path.stat().st_size > 1000, path


def bridge_registry_dir():
    candidates = []
    local = os.environ.get("LOCALAPPDATA")
    if local:
        candidates.append(Path(local) / "BigBear" / "local-bridge")
    candidates.append(Path.home() / "AppData" / "Local" / "BigBear" / "local-bridge")
    for folder in candidates:
        if (folder / "registry.json").is_file():
            return folder
    raise FileNotFoundError("BigBear local-bridge registry.json")


def v9(cli, root, env):
    media_src = root / "v9-base.mp4"
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-f", "lavfi",
                    "-i", "color=c=0x1e293b:s=640x360:r=24:d=4",
                    "-c:v", "libx264", "-pix_fmt", "yuv420p", str(media_src)], check=True, capture_output=True)
    assert media_src.is_file(), media_src
    wav = root / "v9-speech.wav"
    speak_wav(wav)
    copy = root / "v9-clip.mp4"
    # Pad speech to the picture length so -shortest keeps the original 4s fixture.
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-i", str(media_src), "-i", str(wav),
                    "-filter_complex", "[1:a]apad[a]", "-map", "0:v:0", "-map", "[a]",
                    "-c:v", "copy", "-c:a", "aac", "-shortest", str(copy)], check=True, capture_output=True)
    assert copy.is_file(), copy
    probe = json.loads(subprocess.check_output(
        ["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries", "stream=nb_frames,duration",
         "-of", "json", str(copy)]))
    frames = int(probe["streams"][0].get("nb_frames") or 0)
    if frames <= 0:
        frames = int(float(probe["streams"][0]["duration"]) * 24)
    assert frames >= 48, probe
    project = root / "v9"
    subprocess.run([cli, "create", project, "v9", "V9", "24", "1", "640", "360"], check=True, capture_output=True)
    subprocess.run([cli, "import-asset", project, "av-1", "clip", copy], check=True, capture_output=True)
    status = json.loads(subprocess.check_output([cli, "status", project], env=env))
    insert = dict(projectId="v9", sequenceId="seq-1", expectedRevision=status["revision"], requestId="v9-ins",
                  operations=[dict(op="insertClip", trackId="V1", clipId="clip-m", assetVersionId="av-1",
                                   timeline=dict(begin=0, end=frames),
                                   sourceStart=dict(pts=0, timeBase=dict(num=1, den=24)),
                                   sourceEnd=dict(pts=frames, timeBase=dict(num=1, den=24)))])
    committed = json.loads(subprocess.check_output([cli, "commit", project, "-"], input=json.dumps(insert).encode(), env=env))
    rev = committed["revision"]
    db = sqlite3.connect(project / "project.manduo")
    try:
        db.execute("CREATE TABLE IF NOT EXISTS sequence_notes (sequence_id TEXT PRIMARY KEY, notes TEXT NOT NULL)")
        db.execute("INSERT OR REPLACE INTO sequence_notes(sequence_id, notes) VALUES(?, ?)",
                   ("seq-1", json.dumps([dict(id="n-v9", begin=0, end=48, text="v9 note")], ensure_ascii=False)))
        db.commit()
    finally:
        db.close()
    started = time.monotonic()
    ranged = api(cli, "read", project, [step("manduo_dump_sequence", sequenceId="seq-1",
                                            range=dict(beginFrame=0, endFrame=48))],
                 {"$ref": "s#/sequence"}, env)[1]
    dump_bytes = len(json.dumps(ranged, ensure_ascii=False).encode())
    seq = ranged["output"]
    assert seq["videoTracks"][0]["clips"] and any(n["id"] == "n-v9" for n in seq["notes"]), seq
    real_env = dict(os.environ)
    registry = bridge_registry_dir()
    real_env["BGXIONG_BRIDGE_REGISTRY_DIR"] = str(registry)
    real_env["LOCALAPPDATA"] = str(registry.parent.parent)
    any2 = Path(r"L:\00Dev\bgxiong-00-release\dev-bgxiong-any2text\bgxiong-any2text.exe")
    if any2.is_file():
        real_env["MANDUO_ANY2TEXT"] = str(any2)
    t1 = time.monotonic()
    draft_code, draft = api(cli, "read", project, [step("manduo_transcribe_source", scope="range", clipId="clip-m",
                                                       expectedRevision=rev, beginFrame=0, endFrame=48, language="zh")],
                            {"$ref": "s#"}, real_env, ok=False, timeout=300)
    elapsed = time.monotonic() - started
    transcribe_bytes = len(json.dumps(draft, ensure_ascii=False).encode())
    print("V9 calls=2 dumpBytes=%d transcribeBytes=%d elapsedSec=%.3f transcribeElapsed=%.3f code=%s" % (
        dump_bytes, transcribe_bytes, elapsed, time.monotonic() - t1, draft.get("state")))
    assert draft_code == 0 and draft["state"] == "succeeded", draft
    cues = draft["output"].get("cues") or []
    assert cues, draft
    print("PASS V9 range dump plus read-only transcribe, cues", len(cues))


if __name__ == "__main__":
    if sys.argv[1] == "--serve":
        serve(sys.argv[2])
    else:
        live = "--live" in sys.argv[2:]
        test(Path(sys.argv[1]).resolve(), live=live)
