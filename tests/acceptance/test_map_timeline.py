"""Run with python tests/acceptance/test_map_timeline.py."""
import json
from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from map_timeline import map_timeline


def clip(begin, start, frames, asset="voice", **extra):
    def stamp(n):
        return dict(pts=n * 1920, timeBase=dict(num=1, den=48000))

    return dict(clipId=f"c{begin}", assetVersionId=asset, timeline=dict(begin=begin, end=begin + frames),
                sourceStart=stamp(start), sourceEnd=stamp(start + frames), **extra)


def sequence(*clips):
    return dict(sequenceId="seq-1", revision=20, frameRate=dict(num=25, den=1),
                audioTracks=[dict(trackId="A1", clips=list(clips))], videoTracks=[])


class MapTests(unittest.TestCase):
    def test_ripple_and_reuse(self):
        seq = sequence(clip(19, 0, 2), clip(10, 30, 9), clip(0, 0, 10))
        result = map_timeline({"output": {"sequence": seq}}, "A1", "voice",
                              [1.2, {"id": "节点", "seconds": "1/25"}, 0.4, 1.56, 0.39999])
        self.assertEqual([p["frames"] for p in result["points"]], [[10], [1, 20], [], [], [9]])
        self.assertEqual(result["points"][1]["id"], "节点")
        self.assertEqual(len(result["groups"]), 1)
        self.assertEqual(len(result["groups"][0]["clips"]), 3)
        self.assertEqual(result["groups"][0]["clips"][1]["sourceSeconds"], ["6/5", "39/25"])
        self.assertEqual(result["endFrame"], 21)

    def test_geometry(self):
        seq = sequence(clip(3, 0, 7), clip(8, 0, 1, "other"), clip(10, 0, 4, enabled=False),
                       clip(14, 1, 1))
        r = map_timeline(seq, "A1", "voice", [0])
        self.assertEqual(r["gaps"], [[0, 3], [10, 14]])
        self.assertEqual(r["overlaps"], [[8, 9]])
        self.assertEqual(len(r["groups"]), 3)
        self.assertEqual(r["points"][0]["frames"], [3])

    def test_fractional_rate_and_boundary(self):
        seq = sequence(clip(5, 0, 30))
        seq["frameRate"] = {"num": 30000, "den": 1001}
        seq["audioTracks"][0]["clips"][0]["sourceEnd"]["pts"] = 48048
        r = map_timeline(seq, "A1", "voice", ["1001/30000", 1.001])
        self.assertEqual([p["frames"] for p in r["points"]], [[6], []])

    def test_reject_ambiguous_inputs(self):
        for seq in ({}, sequence(clip(0, 0, 1, speed={})), sequence(clip(0, 0, 0))):
            with self.assertRaises(ValueError):
                map_timeline(seq, "A1")
        with self.assertRaises(ValueError):
            map_timeline(sequence(clip(0, 0, 1)), "A1", "wrong", [1])
        with self.assertRaises(ValueError):
            map_timeline(sequence(), "A1", points=[0])

    def test_cli(self):
        args = [sys.executable, ROOT / "scripts/map_timeline.py", "-", "--track", "A1"]
        result = subprocess.check_output(args, input=json.dumps(sequence()).encode())
        self.assertEqual(json.loads(result)["groups"], [])


if __name__ == "__main__":
    unittest.main()
