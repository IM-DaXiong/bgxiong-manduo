#!/usr/bin/env python3
"""Verify real BPM / beat detection on synthetic 120 BPM pulse WAV and silence."""
from __future__ import annotations
import json, math, struct, subprocess, sys, tempfile, wave
from pathlib import Path

def write_pulse_wav(path: Path, bpm: float = 120.0, seconds: float = 10.0, sr: int = 16000) -> None:
    interval = 60.0 / bpm
    n = int(seconds * sr)
    samples = []
    for i in range(n):
        t = i / sr
        pos = t % interval
        env = math.exp(-pos * 35.0) if pos < 0.15 else 0.0
        val = env * math.sin(2.0 * math.pi * 120.0 * t) * 0.85
        samples.append(max(-32767, min(32767, int(val * 32767))))
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1); wf.setsampwidth(2); wf.setframerate(sr)
        wf.writeframes(struct.pack(f"<{len(samples)}h", *samples))

def write_silence_wav(path: Path, seconds: float = 4.0, sr: int = 16000) -> None:
    n = int(seconds * sr)
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1); wf.setsampwidth(2); wf.setframerate(sr)
        wf.writeframes(b"\x00\x00" * n)

def main() -> int:
    cli = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix="manduo-beats-") as raw:
        pulse = Path(raw) / "pulse120.wav"
        sil = Path(raw) / "silence.wav"
        write_pulse_wav(pulse, bpm=120.0, seconds=10.0)
        write_silence_wav(sil, seconds=4.0)
        p1 = subprocess.run([str(cli), "call", "manduo_analyze_source_audio", "-", "-"],
                            input=json.dumps({"filePath": str(pulse), "includeBeats": True, "buckets": 256}),
                            capture_output=True, text=True, encoding="utf-8", cwd=str(cli.parent), check=True)
        r1 = json.loads(p1.stdout)
        assert r1.get("ok") and r1.get("beatsStatus") in ("detected", "weak_rhythm"), r1
        bpm = float(r1.get("bpm", 0.0))
        # Allow octave factor (60 / 120 / 240) check? Check direct ±5% around 120
        assert abs(bpm - 120.0) <= 3.6, f"expected ~120 BPM, got {bpm}: {r1}"
        assert len(r1.get("beats", [])) >= 10, r1

        p2 = subprocess.run([str(cli), "call", "manduo_analyze_source_audio", "-", "-"],
                            input=json.dumps({"filePath": str(sil), "includeBeats": True, "buckets": 128}),
                            capture_output=True, text=True, encoding="utf-8", cwd=str(cli.parent), check=True)
        r2 = json.loads(p2.stdout)
        assert r2.get("ok") and r2.get("beatsStatus") == "no_beats_detected" and r2.get("beats") == [], r2
        print(f"PASS test_beat_detection: bpm={bpm}, status={r1['beatsStatus']}, beats={len(r1['beats'])}, conf={r1['beatConfidence']}")
    for raw in sys.argv[2:]:
        path = Path(raw).resolve()
        # Both source edits have strong half/double tempo peaks, measured
        # independently by spectral flux autocorrelation at 5 ms.
        assert path.name in ("0622-30s.mp4", "0622-婚礼精彩片段.mp4")
        result=json.loads(subprocess.check_output([str(cli),"call","manduo_analyze_source_audio","-","-"],
            input=json.dumps(dict(filePath=str(path),includeBeats=True,buckets=256)),encoding="utf-8"))
        tempo=result["bpm"]
        assert result["beatsStatus"]=="detected" and len(result["beats"])>=10
        assert min(abs(tempo/t-1) for t in (79.47,158.94))<=0.03, tempo
        print(path.name,tempo,len(result["beats"]),result["beatConfidence"])
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
