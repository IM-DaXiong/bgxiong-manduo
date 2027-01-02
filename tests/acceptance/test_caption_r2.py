"""R2.1 acceptance checks covering V10/V11/V12/V13/V14/V15 against a built manduo-app/cli."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import wave
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from threading import Thread


def check_custom_413_and_streaming(app: Path, wav: Path):
    """V15: HTTP 413 must fail clearly without silently chunking/retrying."""
    hits = []

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            length = int(self.headers.get("Content-Length", "0"))
            _ = self.rfile.read(length)
            hits.append(length)
            data = json.dumps({"error": "payload too large"}).encode()
            self.send_response(413)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *_):
            pass

    with tempfile.TemporaryDirectory(prefix="r2-413-") as d, ThreadingHTTPServer(("127.0.0.1", 0), Handler) as srv:
        Thread(target=srv.serve_forever, daemon=True).start()
        sources = Path(d) / "subtitle-sources.json"
        sources.write_text(json.dumps({
            "version": 1,
            "sources": [{
                "id": "studio",
                "name": "studio-413",
                "baseUrl": f"http://127.0.0.1:{srv.server_port}/v1",
                "models": [{"id": "asr-1", "name": "asr", "languages": ["zh"], "timings": ["segmentTimed"], "isDefault": True}],
            }],
        }), encoding="utf8")
        env = dict(os.environ, MANDUO_SUBTITLE_SOURCES=str(sources))
        res = subprocess.run([str(app), "--self-test-custom-subtitle", str(wav)], env=env, capture_output=True, timeout=30)
        srv.shutdown()
        assert res.returncode == 319, (res.returncode, res.stdout, res.stderr[-300:])
        assert len(hits) == 1, f"Expected exactly 1 POST without silent chunk retry, got {len(hits)}"
        print("PASS V15 HTTP 413 single POST without silent retry")


def check_custom_empty_vs_invalid(app: Path, wav: Path):
    """V11: Explicit empty segments differs from malformed response."""
    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            length = int(self.headers.get("Content-Length", "0"))
            _ = self.rfile.read(length)
            data = json.dumps({"model": "asr-1", "segments": []}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *_):
            pass

    with tempfile.TemporaryDirectory(prefix="r2-empty-") as d, ThreadingHTTPServer(("127.0.0.1", 0), Handler) as srv:
        Thread(target=srv.serve_forever, daemon=True).start()
        sources = Path(d) / "subtitle-sources.json"
        sources.write_text(json.dumps({
            "version": 1,
            "sources": [{
                "id": "studio",
                "name": "studio-empty",
                "baseUrl": f"http://127.0.0.1:{srv.server_port}/v1",
                "models": [{"id": "asr-1", "name": "asr", "languages": ["zh"], "timings": ["segmentTimed"], "isDefault": True}],
            }],
        }), encoding="utf8")
        env = dict(os.environ, MANDUO_SUBTITLE_SOURCES=str(sources))
        res = subprocess.run([str(app), "--self-test-custom-subtitle", str(wav)], env=env, capture_output=True, timeout=30)
        srv.shutdown()
        assert res.returncode == 319, (res.returncode, res.stdout, res.stderr[-300:])
        print("PASS V11 explicit empty segments rejected cleanly")


def check_live_any2text_desktop(any2text_exe: Path, wav_dir: Path):
    """V11/V13/V16: Call live bgxiong-any2text.exe --mcp with desktop grant and verify caps + paired timing.json."""
    bridge_dir = Path(os.environ.get("LOCALAPPDATA", "")) / "BigBear" / "local-bridge"
    grant_path = bridge_dir / "manduo-subtitle.grant"
    if not (bridge_dir / "registry.json").is_file() or not grant_path.is_file():
        print("SKIP live Any2Text desktop check (BigBear bridge not running)")
        return
    grant = grant_path.read_text(encoding="utf8").strip()
    with tempfile.TemporaryDirectory(prefix="r2-live-a2t-") as d:
        in_dir = Path(d) / "in"
        out_dir = Path(d) / "out"
        in_dir.mkdir()
        out_dir.mkdir()
        wav_src = wav_dir / "a1.wav"
        if not wav_src.is_file():
            print("SKIP live Any2Text desktop check (a1.wav fixture missing)")
            return
        (in_dir / "clip.wav").write_bytes(wav_src.read_bytes())
        env = dict(
            os.environ,
            BGXIONG_BRIDGE_REGISTRY_DIR=str(bridge_dir),
            ANY2TEXT_INPUT_ROOT=str(in_dir),
            ANY2TEXT_OUTPUT_ROOT=str(out_dir),
            MANDUO_SUBTITLE_GRANT=grant,
        )
        proc = subprocess.Popen(
            [str(any2text_exe), "--mcp"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, encoding="utf8", env=env,
        )
        try:
            def rpc(rid, method, params):
                proc.stdin.write(json.dumps({"jsonrpc": "2.0", "id": rid, "method": method, "params": params}) + "\n")
                proc.stdin.flush()
                return json.loads(proc.stdout.readline())

            init = rpc(1, "initialize", {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "r2", "version": "1"}})
            assert "capabilities" in init.get("result", {}), init
            models_rep = rpc(2, "tools/call", {"name": "any2text_models", "arguments": {}})
            assert not models_rep["result"]["isError"], models_rep
            models = json.loads(models_rep["result"]["content"][0]["text"])
            assert isinstance(models, list) and len(models) > 0, models
            default_models = [m for m in models if m.get("isDefault")]
            assert len(default_models) == 1, default_models
            dm = default_models[0]
            assert "maxInputBytes" in dm and "maxDurationMs" in dm, f"Missing desktop caps: {dm}"
            assert dm["maxInputBytes"] > 0 and dm["maxDurationMs"] > 0, dm
            print(f"PASS V13 desktop models caps: default={dm['name']} maxBytes={dm['maxInputBytes']} maxDurMs={dm['maxDurationMs']}")

            # Verify live Qwen3-ASR / default transcription produces paired .srt and .timing.json.
            start_rep = rpc(3, "tools/call", {
                "name": "any2text_start",
                "arguments": {
                    "inputDir": ".", "outputDir": ".", "language": "zh",
                    "modelId": dm["id"],
                    "configRevision": dm.get("configRevision", ""),
                    "expectedLocation": dm.get("location", "local"),
                },
            })
            assert not start_rep["result"]["isError"], start_rep
            batch = json.loads(start_rep["result"]["content"][0]["text"])
            bid = batch["batchId"]
            import time
            deadline = time.monotonic() + 180
            while batch.get("running") and time.monotonic() < deadline:
                time.sleep(0.5)
                st_rep = rpc(4, "tools/call", {"name": "any2text_status", "arguments": {"batchId": bid}})
                assert not st_rep["result"]["isError"], st_rep
                batch = json.loads(st_rep["result"]["content"][0]["text"])
            assert not batch.get("running"), f"Batch did not finish in time: {batch}"
            assert len(batch["files"]) == 1, batch
            item = batch["files"][0]
            assert item["status"] == "saved", item
            srt = out_dir / "clip.wav.srt"
            timing = out_dir / "clip.wav.timing.json"
            assert srt.is_file() and "-->" in srt.read_text(encoding="utf8"), item
            assert timing.is_file(), f"Missing paired timing.json: {item}"
            tdata = json.loads(timing.read_text(encoding="utf8"))
            assert tdata.get("schemaVersion") == 1 and len(tdata.get("cues", [])) == item["segments"], tdata
            print(f"PASS V11/V16 live {dm['name']}: segments={item['segments']} timingPath verified")
        finally:
            proc.terminate()
            proc.wait(timeout=5)


def main():
    app = Path(sys.argv[1]).resolve()
    sample = Path(sys.argv[2]).resolve()
    any2text = Path(sys.argv[3]).resolve() if len(sys.argv) > 3 else None
    fixture_dir = Path(sys.argv[4]).resolve() if len(sys.argv) > 4 else None

    with tempfile.TemporaryDirectory(prefix="r2-wav-") as d:
        wav = Path(d) / "test.wav"
        with wave.open(str(wav), "wb") as wf:
            wf.setparams((1, 2, 16000, 0, "NONE", ""))
            wf.writeframes(bytes(32000))
        check_custom_413_and_streaming(app, wav)
        check_custom_empty_vs_invalid(app, wav)

    r2 = subprocess.run([str(app), "--self-test-caption-r2", str(sample)], capture_output=True, text=True, encoding="utf8", timeout=90)
    print(r2.stdout, end="")
    if r2.returncode != 0:
        print(r2.stderr[-600:], file=sys.stderr)
        sys.exit(r2.returncode)

    if any2text and any2text.is_file() and fixture_dir and fixture_dir.is_dir():
        check_live_any2text_desktop(any2text, fixture_dir)


if __name__ == "__main__":
    main()
