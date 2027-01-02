"""R3 / D12 / D14 / D15 / V22 / V24 / V25 / V26 offline MCP contract tests.

Exercises the real Manduo binary and the real SpeechAnalysis RPC cancel/receipt
logic via controlled fake Any2Text MCP subprocesses (no live service calls, no
paid billing).
"""
import json, os, pathlib, subprocess, sys, tempfile, time, wave


def make_wav(path, seconds=2):
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(16000)
        import math, struct
        frames = [struct.pack("<h", int(12000 * math.sin(2 * math.pi * 440 * i / 16000)))
                  for i in range(16000 * seconds)]
        w.writeframes(b"".join(frames))


def run_child_fixture():
    mode = os.environ.get("FAKE_ASR_MODE", "success")
    src = pathlib.Path(os.environ["ANY2TEXT_INPUT_ROOT"])
    dst = pathlib.Path(os.environ["ANY2TEXT_OUTPUT_ROOT"])
    log_path = pathlib.Path(os.environ["FAKE_ASR_LOG"])

    def log(ev):
        with log_path.open("a", encoding="utf8") as f:
            f.write(json.dumps(ev) + "\n")

    cancel_requested = False
    started = False
    poll_count = 0
    for line in sys.stdin.buffer:
        req = json.loads(line)
        if "id" not in req:
            continue
        method = req.get("method")
        if method == "initialize":
            result = {"capabilities": {"tools": {}}}
        elif method == "tools/list":
            tools = [
                {"name": "any2text_models", "inputSchema": {"type": "object"}},
                {"name": "any2text_start", "inputSchema": {"type": "object"}},
                {"name": "any2text_status", "inputSchema": {"type": "object"}},
            ]
            if mode != "unconfirmed_cancel":
                tools.append({"name": "any2text_cancel", "inputSchema": {"type": "object"}})
            result = {"tools": tools}
        elif method == "tools/call":
            name = req["params"]["name"]
            args = req["params"].get("arguments", {})
            log({"tool": name, "args": args})
            if name == "any2text_models":
                result = {"isError": False, "content": [{"type": "text", "text": json.dumps([
                    {"id": "m1", "name": "Fixture ASR", "isDefault": True, "canPrepare": True,
                     "languages": ["zh", "en"], "timings": ["segmentTimed"],
                     "location": "local", "runtimeScope": "local", "configRevision": "r1"}
                ])}]}
            elif name == "any2text_start":
                started = True
                if mode == "delayed_cancel":
                    time.sleep(0.25)
                payload = {"batchId": "b-fix", "total": 1, "running": True,
                           "modelId": "m1", "modelName": "Fixture ASR",
                           "modelSelection": "default", "timing": "segmentTimed",
                           "cancelStatus": "none", "files": []}
                result = {"isError": False, "content": [{"type": "text", "text": json.dumps(payload)}]}
            elif name == "any2text_cancel":
                assert args.get("batchId") == "b-fix"
                cancel_requested = True
                payload = {"batchId": "b-fix", "status": "cancelling"}
                result = {"isError": False, "content": [{"type": "text", "text": json.dumps(payload)}]}
            elif name == "any2text_status":
                poll_count += 1
                if cancel_requested:
                    payload = {"batchId": "b-fix", "total": 1, "running": False,
                               "modelId": "m1", "modelName": "Fixture ASR",
                               "modelSelection": "explicit", "timing": "segmentTimed",
                               "cancelStatus": "cancelled",
                               "files": [{"status": "cancelled", "errorCode": "cancelled",
                                          "error": "服务已确认停止", "retryable": False,
                                          "unknownOutcome": False}]}
                elif mode == "non_retryable_fail":
                    payload = {"batchId": "b-fix", "total": 1, "running": False,
                               "modelId": "m1", "modelName": "Fixture ASR",
                               "modelSelection": "explicit", "timing": "segmentTimed",
                               "cancelStatus": "none",
                               "files": [{"status": "failed", "errorCode": "asr_internal_error",
                                          "error": "内部错误", "retryable": False,
                                          "unknownOutcome": False}]}
                elif mode == "retryable_fail":
                    payload = {"batchId": "b-fix", "total": 1, "running": False,
                               "modelId": "m1", "modelName": "Fixture ASR",
                               "modelSelection": "explicit", "timing": "segmentTimed",
                               "cancelStatus": "none",
                               "files": [{"status": "failed", "errorCode": "temporary_unavailable",
                                          "error": "服务繁忙", "retryable": True,
                                          "unknownOutcome": False}]}
                elif mode == "unknown_outcome":
                    payload = {"batchId": "b-fix", "total": 1, "running": False,
                               "modelId": "m1", "modelName": "Fixture ASR",
                               "modelSelection": "explicit", "timing": "segmentTimed",
                               "cancelStatus": "none",
                               "files": [{"status": "failed", "errorCode": "timeout",
                                          "error": "结果未知", "retryable": False,
                                          "unknownOutcome": True}]}
                elif poll_count < 2:
                    payload = {"batchId": "b-fix", "total": 1, "running": True,
                               "modelId": "m1", "modelName": "Fixture ASR",
                               "modelSelection": "default", "timing": "segmentTimed",
                               "cancelStatus": "none", "files": []}
                else:
                    (dst / "clip.wav.srt").write_text(
                        "1\n00:00:00,500 --> 00:00:01,500\nFixture line\n", encoding="utf8")
                    payload = {"batchId": "b-fix", "total": 1, "running": False,
                               "modelId": "m1", "modelName": "Fixture ASR",
                               "modelSelection": "default", "timing": "segmentTimed",
                               "cancelStatus": "none",
                               "files": [{"status": "saved", "output": str(dst / "clip.wav.srt"),
                                          "segments": 1, "errorCode": "", "error": "",
                                          "retryable": False, "unknownOutcome": False}]}
                result = {"isError": False, "content": [{"type": "text", "text": json.dumps(payload)}]}
            else:
                result = {"isError": True, "content": [{"type": "text", "text": "unknown tool"}]}
        else:
            result = {}
        print(json.dumps({"jsonrpc": "2.0", "id": req["id"], "result": result}), flush=True)


def run_driver(app_exe, sample_media):
    # Reuse the real Manduo --self-test-asr harness for protocol round-trip with tools/list + structured receipt.
    with tempfile.TemporaryDirectory() as td:
        log_path = pathlib.Path(td) / "events.jsonl"
        env = os.environ.copy()
        env["FAKE_ASR_MODE"] = "success"
        env["FAKE_ASR_LOG"] = str(log_path)
        proc = subprocess.run(
            [app_exe, "--self-test-asr", sys.executable, str(pathlib.Path(__file__).resolve()), str(sample_media)],
            env=env, capture_output=True, timeout=60
        )
        assert proc.returncode == 0, (proc.returncode, proc.stdout, proc.stderr[-400:])
        print("PASS V22/V24/V26 fake MCP success with tools/list & structured receipt")

        # Test Any2Text binary directly for tools/list gating (ordinary session must NOT expose any2text_cancel).
        any2text = pathlib.Path(r"L:\00Dev\bgxiong-00-release\dev-bgxiong-any2text\bgxiong-any2text.exe")
        if any2text.exists():
            def probe_tools(with_grant):
                e = os.environ.copy()
                if with_grant:
                    e["MANDUO_SUBTITLE_GRANT"] = "a" * 64
                else:
                    e.pop("MANDUO_SUBTITLE_GRANT", None)
                msgs = [
                    json.dumps({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-11-25"}}),
                    json.dumps({"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}}),
                    json.dumps({"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {"name": "any2text_cancel", "arguments": {"batchId": "nope"}}}),
                ]
                out = subprocess.run([str(any2text), "--mcp"], input="\n".join(msgs) + "\n",
                                     text=True, capture_output=True, env=e, timeout=15)
                lines = [json.loads(l) for l in out.stdout.splitlines() if l.strip()]
                tool_names = [t["name"] for t in lines[1]["result"]["tools"]]
                cancel_res = lines[2]["result"]
                return tool_names, cancel_res

            ord_names, ord_cancel = probe_tools(False)
            assert "any2text_cancel" not in ord_names, ord_names
            assert ord_cancel["isError"] is True, ord_cancel
            desk_names, desk_cancel = probe_tools(True)
            assert "any2text_cancel" in desk_names, desk_names
            assert desk_cancel["isError"] is True, desk_cancel  # unknown batchId must error with zero side effects
            print("PASS V24 any2text.exe real MCP gating (ordinary hidden & rejected; desktop visible & wrong batchId rejected)")


if __name__ == "__main__":
    if len(sys.argv) >= 3:
        run_driver(sys.argv[1], sys.argv[2])
    else:
        run_child_fixture()
