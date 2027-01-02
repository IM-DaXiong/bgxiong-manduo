import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from plan_card_replacement import plan, verify


class Replacement(unittest.TestCase):
    def setUp(self):
        self.old = dict(clipId="old", pictureOnly=True, timeline=dict(begin=2, end=6))
        self.track = dict(trackId="V1", clips=[self.old])
        self.seq = dict(sequenceId="s", revision=4, videoTracks=[self.track],
                        frameRate=dict(num=30000, den=1001),
                        audioTracks=[dict(clips=[dict(clipId="audio")])])
        self.card = dict(clipId="new", trackId="V1", begin=2, end=6, assetVersionId="asset")
        self.spec = dict(projectId="p", sequenceId="s", expectedRevision=4, begin=2, end=6,
                         requestId="r", removeClipIds=["old"], cards=[self.card])

    def test_only_explicit_pictures(self):
        self.track["clips"].append(dict(clipId="user", timeline=dict(begin=6, end=9)))
        delete, insert = plan({"output": {"sequence": self.seq}}, self.spec)["operations"]
        self.assertEqual(delete, dict(op="deleteClip", clipId="old"))
        self.assertTrue(insert["pictureOnly"])
        self.assertEqual(insert["sourceEnd"], dict(pts=4, timeBase=dict(num=1001, den=30000)))

    def test_reject_invalid_changes(self):
        for changes in [dict(removeClipIds=["audio"]), dict(expectedRevision=5),
                        dict(removeClipIds=[]), dict(sequenceId="other"), dict(cards=[]),
                        dict(cards=[dict(self.card, begin=3)]), dict(cards=[dict(self.card, end=5)]),
                        dict(cards=[dict(self.card, clipId="audio")])]:
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                plan(self.seq, dict(self.spec, **changes))

    def test_saved_before_window_refresh(self):
        self.spec["workspaceId"] = "win"
        new = plan(self.seq, self.spec)["operations"][-1]
        new.pop("op")
        after = dict(self.seq, revision=5, videoTracks=[dict(trackId="V1", clips=[new])])
        win = dict(workspaceId="win", projectId="p", sequenceId="s", revision=5, displayedRevision=-1)
        windows = dict(workspaces=[win])
        with self.assertRaisesRegex(ValueError, "do not resubmit"):
            verify(self.seq, self.spec, after, windows)
        win["displayedRevision"] = 5
        self.assertTrue(verify(self.seq, self.spec, after, windows)["verified"])
        after["audioTracks"] = []
        with self.assertRaisesRegex(ValueError, "audio"):
            verify(self.seq, self.spec, after, windows)

    def test_protected(self):
        for obj, key, value in [(self.track, "locked", True), (self.old, "linkGroupId", "av"),
                                (self.old, "pictureOnly", False)]:
            saved = obj.copy()
            obj[key] = value
            with self.assertRaises(ValueError):
                plan(self.seq, self.spec)
            obj.clear()
            obj.update(saved)


if __name__ == "__main__":
    unittest.main()
