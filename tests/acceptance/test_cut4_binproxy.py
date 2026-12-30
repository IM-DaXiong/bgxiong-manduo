"""D03/D04. Run with staged manduo-cli.exe and a fresh scratch directory."""
import json
import os
import sqlite3
from PIL import Image, ImageChops, ImageStat
import test_cut4_reliability as t


def prepare():
    # Only these three source lengths vary; all aliases are identical. Stable
    # asset IDs at offsets 0, 60 and 120 must survive sorting and filtering.
    many = t.root / "many"
    assert t.invoke("create", many, "many", "Demo", "25", "1", "320", "180")["ok"]
    short, medium = t.root / "short.mov", t.root / "medium.mov"
    for dest, duration in ((short, "1"), (medium, "2")):
        t.run_ffmpeg("-i", t.paths["old"], "-t", duration, "-c", "copy", dest)
    for i in range(121):
        path = short if i == 0 else t.paths["old"] if i == 120 else medium
        assert t.invoke("import-asset", many, f"asset{i:03}", "同名镜头", path,
                        json.dumps(dict(isCurrent=True, keywords="画布保留")))["ok"]
    print("121 same-name versions imported", flush=True)


def prepare_proxy():
    lost = t.root / "lost.mov"
    t.run_ffmpeg("-i", t.paths["new"], "-t", "3", "-c", "copy", lost)
    t.paths["lost"] = str(lost)
    t.setup("gui-bin")
    lost.rename(t.root / "parked.mov")
    mask = dict(shape="rect", points=[[0, .1], [.40, .9]], local="alpha")
    assert t.commit(0, t.clip("mask", 0, 100, pictureOnly=True),
                    dict(op="setTransform", clipId="mask",
                         transform=dict(scale=1, rotationDeg=0, x=0, y=0, effects=mask)))["ok"]
    print("masked clip and offline source ready", flush=True)


def verify_bin():
    with sqlite3.connect(t.root / "many" / "project.manduo") as db:
        selected = db.execute(
            "SELECT id, directory, tags FROM bin_organization WHERE tags!='[]' ORDER BY id"
        ).fetchall()
        assert selected == [(f"asset{i:03}", "改名/内景", '["精选","B-roll"]') for i in (0, 60, 120)], selected
        assert db.execute("SELECT COUNT(*) FROM intent WHERE keywords='画布保留'").fetchone()[0] == 121


def verify_proxy():
    old, new = [Image.open(t.root / ("mask-" + name + ".png")).convert("RGB")
                for name in ("original", "proxy")]
    delta = ImageStat.Stat(ImageChops.difference(old, new))
    print("masked preview", old.size, new.size, "mean difference", delta.mean, flush=True)
    assert old.size == new.size == (320, 180) and max(delta.mean) < 4
    for img in [old, new]:
        assert min(img.getpixel((80, 90))) > 180 and max(img.getpixel((144, 90))) < 20
    frames = [t.run_ffmpeg("-i", t.root / (name + ".mp4"), "-an", "-pix_fmt", "rgb24", "-f", "rawvideo", "-")
              for name in ("original", "proxy-on", "cache-on")]
    assert len(frames[0]) == 320 * 180 * 100 * 3 and frames[0] == frames[1]
    assert frames[0] == frames[2]
    print("100 exported frames identical for original, ordinary proxy and light proxy + timeline cache", flush=True)


if __name__ == "__main__":
    prepare()
    prepare_proxy()
    os.environ["MANDUO_TRACE_PROXY"] = "1"
    t.desktop("--self-test-cut4-binproxy")
    verify_bin()
    verify_proxy()
    t.desktop("--self-test-cut4-bin-filters")
