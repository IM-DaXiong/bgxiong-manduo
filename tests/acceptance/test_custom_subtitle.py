"""Pass manduo-app. Isolated custom subtitle source against a loopback fixture."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Thread
import wave


def main(app, mode="ok"):
    calls = []

    class Speech(BaseHTTPRequestHandler):
        def do_POST(self):
            length = int(self.headers.get("Content-Length", "0"))
            body = self.rfile.read(length)
            calls.append(self.path)
            if self.path != "/v1/audio/transcriptions" or b"verbose_json" not in body:
                self.send_error(400)
                return
            if mode == "plain":
                payload = {"text": "没有时间码"}
            else:
                payload = {"model": "asr-1", "segments": [{"start": 0.5, "end": 2.2, "text": "沿着海岸往前走"}]}
            data = json.dumps(payload).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *_):
            pass

    with TemporaryDirectory(prefix="subtitle-src-") as folder, ThreadingHTTPServer(("127.0.0.1", 0), Speech) as server:
        root = Path(folder)
        Thread(target=server.serve_forever, daemon=True).start()
        wav = root / "clip.wav"
        with wave.open(str(wav), "wb") as audio:
            audio.setparams((1, 2, 16000, 0, "NONE", ""))
            audio.writeframes(bytes(32000))
        sources = root / "subtitle-sources.json"
        sources.write_text(json.dumps({
            "version": 1,
            "sources": [{
                "id": "studio",
                "name": "studio",
                "baseUrl": "http://127.0.0.1:%s/v1" % server.server_port,
                "models": [{"id": "asr-1", "name": "studio-asr", "languages": ["zh"], "timings": ["segmentTimed"], "isDefault": True}],
            }],
        }), encoding="utf8")
        env = dict(os.environ, MANDUO_SUBTITLE_SOURCES=str(sources))
        result = subprocess.run([app, "--self-test-custom-subtitle", str(wav)], env=env, capture_output=True, timeout=40)
        if mode == "plain":
            assert result.returncode == 319, (result.returncode, result.stdout, result.stderr[-400:])
            print("PASS custom subtitle rejects text without segments")
        else:
            assert result.returncode == 0, (result.returncode, result.stdout, result.stderr[-400:])
            print(result.stdout.decode())
        server.shutdown()

        sources.write_text(json.dumps({
            "version": 1,
            "sources": [{
                "id": "studio",
                "name": "remote",
                "baseUrl": "http://speech.example.invalid/v1",
                "models": [{"id": "asr-1", "name": "studio-asr", "languages": ["zh"], "timings": ["segmentTimed"]}],
            }],
        }), encoding="utf8")
        denied = subprocess.run([app, "--self-test-custom-subtitle", str(wav)], env=env, capture_output=True, timeout=20)
        assert denied.returncode == 316, (denied.returncode, denied.stdout, denied.stderr[-400:])
        print("PASS custom subtitle rejects non-loopback HTTP")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else "ok")
