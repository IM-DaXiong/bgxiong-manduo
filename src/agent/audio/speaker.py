"""Offline comparison of one selected synthetic voice and two new takes.

Only Film.listen PCM is accepted on stdin. No source media, file paths,
speaker embeddings or user profiles cross the process boundary.
"""
import base64
import hashlib
import io
import json
import math
from pathlib import Path
import sys
import types
import wave


# Pinned engine member identity. Never deserialize a different checkpoint.
SHA256 = "3388cf5fd3493c9ac9c69851d8e7a8badcfb4f3dc631020c4961371646d5ada8"
WEIGHT_BYTES = 28_036_335
RATE = 16_000


class Refusal(Exception):
    pass


def checkpoint(root):
    store = root / "_store/hf_home/hub/models--funasr--campplus/snapshots"
    for path in store.glob("*/campplus_cn_common.bin"):
        if not path.resolve().is_relative_to(root) or not path.is_file():
            continue
        if path.stat().st_size != WEIGHT_BYTES:
            continue
        raw = path.read_bytes()
        if hashlib.sha256(raw).hexdigest() == SHA256:
            return io.BytesIO(raw)
    raise Refusal("weights_unavailable")


def encoder():
    # -I -B -S disables user imports, bytecode writes and .pth startup hooks.
    env = Path(sys.executable).parent.parent
    site = env / ("Lib" if sys.platform == "win32" else f"lib/python{sys.version_info.major}.{sys.version_info.minor}") / "site-packages"
    if env.name != ".venv" or env.parent.parent.name != "indextts" or site.resolve() != site:
        raise Refusal("runtime_unavailable")
    weights = checkpoint(env.parent.parent)
    sys.path.append(str(site))
    import torch
    from torchaudio.compliance.kaldi import fbank

    # Avoid importing the IndexTTS synthesizer, its model loaders and hub.
    package = types.ModuleType("indextts")
    package.__path__ = [str(site / "indextts")]
    sys.modules["indextts"] = package
    from indextts.s2mel.modules.campplus.DTDNN import CAMPPlus

    torch.set_num_threads(2)
    model = CAMPPlus(feat_dim=80, embedding_size=192)
    model.load_state_dict(torch.load(weights, map_location="cpu", weights_only=True))
    model.eval()

    @torch.inference_mode()
    def embed(pcm, minimum):
        samples = torch.frombuffer(pcm, dtype=torch.int16).float() / 32768
        # Count active 20 ms intervals, excluding long pauses and DC offsets.
        samples -= samples.mean()
        width = RATE // 50
        if len(samples) < width:
            return None, 0
        energy = samples.unfold(0, width, width).square().mean(1)
        active = (energy >= max(1e-5, float(energy.max()) * 0.001)).nonzero().flatten()
        active_ms = len(active) * 20
        if active_ms < minimum:
            return None, active_ms
        trimmed = samples[max(0, int(active[0])-2)*width:(int(active[-1])+3)*width]
        features = fbank(trimmed[None], num_mel_bins=80, dither=0, sample_frequency=RATE)
        features -= features.mean(0, keepdim=True)
        vector = model(features[None])[0]
        norm = vector.norm()
        if vector.shape != (192,) or not math.isfinite(float(norm)) or norm <= 1e-8:
            raise Refusal("bad_embedding")
        return vector / norm, active_ms

    return embed


def decode(item):
    with wave.open(io.BytesIO(base64.b64decode(item, validate=True))) as stream:
        if (stream.getnchannels(), stream.getsampwidth(), stream.getframerate()) != (1, 2, RATE):
            raise Refusal("bad_pcm")
        n = stream.getnframes()
        pcm = bytearray(stream.readframes(n))
        if not 0 < n <= RATE * 90 or len(pcm) != 2 * n:
            raise Refusal("bad_pcm")
        return pcm


def classify(scores, active_ms, rules):
    # A relative ranking alone would always admit a winner, even if neither
    # take matches the reference. Also decline a markedly worse runner-up.
    reasons = []
    for score, duration in zip(scores, active_ms):
        if duration < rules["minActiveMs"]:
            reasons.append("insufficient_audio")
        elif score < rules["minCosine"]:
            reasons.append("below_minimum")
        elif max(scores) - score > rules["maxBehindBest"]:
            reasons.append("behind_best")
        else:
            reasons.append("match")
    return reasons


def compare(request):
    rules, wav = request["rules"], request["wav"]
    if (not isinstance(wav, list) or len(wav) != 3 or
            any(type(rules[k]) not in (float, int) or not 0 < rules[k] <= 1
                for k in ("minCosine", "maxBehindBest")) or
            type(rules["minActiveMs"]) is not int or not 200 <= rules["minActiveMs"] <= 60000):
        raise Refusal("bad_request")
    pcm = list(map(decode, wav))
    embed = encoder()
    anchor, anchor_ms = embed(pcm[0], rules["minActiveMs"])
    if anchor is None:
        raise Refusal("anchor_unusable")
    scores, durations = [], []
    for candidate in pcm[1:]:
        v, ms = embed(candidate, rules["minActiveMs"])
        durations.append(ms)
        scores.append(float(anchor.dot(v).clamp(-1, 1)) if v is not None else -1.0)
    reasons = classify(scores, durations, rules)
    return dict(model="CAMPPlus", weightsSha256=SHA256, metric="cosine", rules=rules,
                anchorActiveMs=anchor_ms, activeMs=durations, scores=scores,
                eligible=[reason == "match" for reason in reasons], reasons=reasons)


if __name__ == "__main__":
    try:
        result = compare(json.loads(sys.stdin.buffer.read(12_000_000)))
        print(json.dumps(result, allow_nan=False))
    except Exception as exc:
        print(json.dumps({"error": str(exc) if isinstance(exc, Refusal) else "voice_check_failed"}))
        sys.exit(1)
