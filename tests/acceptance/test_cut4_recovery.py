"""D05/D06. Supply staged manduo-cli.exe, new scratch directory and recovery/package/desktop."""
import program_client as pc
from contextlib import closing
from hashlib import sha256
from pathlib import Path
import json
import os
import shutil
import sqlite3
import sys

import test_cut4_reliability as t


def digests(folder):
    return {str(p.relative_to(folder)): sha256(p.read_bytes()).hexdigest()
            for p in folder.rglob("*") if p.is_file()}


def media(folder):
    with closing(sqlite3.connect(folder / "project.manduo")) as db:
        return {k: folder / rel for k, rel, orig in db.execute(
            "SELECT asset_version_id,relative_path,original_path FROM asset_version JOIN media_object USING(media_object_id)")
                if rel and not orig}


def render(folder, label):
    paths = media(folder)
    assert {"old", "motion-test"} <= set(paths), paths
    seq = t.invoke("dump-sequence", folder)["sequence"]
    assert [(c["timeline"]["begin"], c["timeline"]["end"]) for c in seq["videoTracks"][0]["clips"]] == [
        (0,25), (25,50), (50,75)]
    frozen = dict(sequence=seq, media={k:dict(kind="video", hasAudio=k!="motion-test", path=str(v))
                                      for k,v in paths.items()})
    output = t.root / (label + ".mp4")
    assert t.invoke("export-snapshot", "-", output, data=frozen)["ok"]
    frames = t.decode_frame_ids(output)
    assert len(frames)==75 and frames[:25]==list(range(25)) and frames[50:]==list(range(25,50)),frames
    rgb = t.run_ffmpeg("-ss","1.25","-i",output,"-frames:v","1","-vf","scale=1:1",
                       "-pix_fmt","rgb24","-f","rawvideo","-")
    assert rgb[0]>200 and max(rgb[1:])<40, rgb
    t.tone(output,.3,440)
    t.tone(output,2.3,440)


def broken():
    t.setup("broken")
    folder = t.project
    (folder / "motion-cards").mkdir()
    card = folder / "motion-cards" / "图卡.mov"
    t.run_ffmpeg("-f","lavfi","-i","color=red:s=320x180:d=1:r=25","-c:v","qtrle","-pix_fmt","argb",card)
    assert t.invoke("import-asset",folder,"motion-test","图卡",card,
                    '{"isCurrent":true,"probeLocal":true}')["ok"]
    last = t.clip("last",50,75)
    last.update(sourceStart=t.src(25),sourceEnd=t.src(50))
    assert t.commit(0,t.clip("a",0,25),t.clip("card",25,50,asset="motion-test"),last,
                    dict(op="setCaptions",cues=[dict(text="隐藏",begin=3,end=10,
                         visible=False,font="Manduo-Test-Unavailable")]))["ok"]
    valid = "r20261229130000000-" + "a"*32
    corrupt = "r20261229130100000-" + "b"*32
    points = folder / ".recovery"
    for point in (valid,corrupt):
        (points/point).mkdir(parents=True)
    with closing(sqlite3.connect(folder / "project.manduo")) as db:
        # All bindings are relative. Restoring from the recovery-point parent
        # instead of the original project's directory will fail.
        for k,src in dict(t.paths,**{"motion-test":str(card)}).items():
            f=Path(src)
            if f!=card:
                f=folder/"media"/f.name
                f.parent.mkdir(exist_ok=True)
                shutil.copyfile(src,f)
            db.execute("UPDATE media_object SET relative_path=?,original_path=NULL,collected=1 "
                       "WHERE media_object_id=(SELECT media_object_id FROM asset_version WHERE asset_version_id=?)",
                       (f.relative_to(folder).as_posix(),k))
        db.commit()
        with closing(sqlite3.connect(points / valid / "project.manduo")) as saved:
            db.backup(saved)
            saved.execute("PRAGMA journal_mode=DELETE")
    (folder / "project.manduo").write_bytes(b"broken main database")
    (points / corrupt / "project.manduo").write_bytes(b"broken snapshot")
    return folder,valid,corrupt


def recovery():
    folder,valid,corrupt=broken()
    original=digests(folder)
    scanned=t.invoke("recovery-list",folder)
    assert [(v["id"],v["valid"]) for v in scanned["points"]]==[(corrupt,False),(valid,True)],scanned
    assert scanned["points"][1]["revision"]==1
    destination=t.root/"恢复副本"
    for point in (corrupt,"../outside"):
        assert not t.invoke("recovery-restore",folder,point,destination)["ok"] and not destination.exists()
    destination.mkdir()
    assert not t.invoke("recovery-restore",folder,valid,destination)["ok"] and not any(destination.iterdir())
    destination.rmdir()
    assert not t.invoke("recovery-restore",folder,valid,folder/"inner")["ok"]
    private=t.root/"detached"
    (folder/"motion-cards").rename(private)
    assert not t.invoke("recovery-restore",folder,valid,destination)["ok"] and not destination.exists()
    private.rename(folder/"motion-cards")
    # Simulate a destination path that cannot be created, without filling a user's disk.
    occupied=t.root/"unwritable"
    occupied.write_bytes(b"keep")
    assert not t.invoke("recovery-restore",folder,valid,occupied/"sub")["ok"]
    assert occupied.read_bytes()==b"keep"
    assert t.invoke("recovery-restore",folder,valid,destination)["ok"]
    assert digests(folder)==original and not list(t.root.glob(".manduo-recovery-*"))
    folder.rename(t.root/"原工程离线")
    render(destination,"restored")
    print("PASS damaged main and latest, previous recovery, unchanged originals, offline card, audio and cuts")


def desktop():
    folder,_,_=broken()
    before=digests(folder)
    t.desktop("--self-test-cut4-portable")
    assert before==digests(folder)
    assert not list(t.root.glob(".manduo-packing-*")) and not list(t.root.glob(".manduo-recovery-*"))
    assert not (t.root/"cancelled-package").exists() and not (t.root/"cancelled-recovery").exists()
    render(t.root/"gui-used","gui-used")
    print("PASS native recovery and package preflight, cancellation, stale selection and playback")


def disk_full():
    folder,_,_=broken()
    before=digests(folder)
    t.desktop("--self-test-cut4-restore-full")
    assert not (t.root/"disk-full").exists() and not list(t.root.glob(".manduo-recovery-*"))
    assert before==digests(folder)
    print("PASS SQLite FULL on restore staging, original unchanged and no partial copy")


def package():
    import test_nested_sequences as seq
    unused=Path(t.paths["new"])
    old=Path(t.paths["old"])
    silent=t.root/"silent.mov"
    t.run_ffmpeg("-i",unused,"-an","-c:v","copy",silent)
    t.paths.update(clone=str(old),silent=str(silent))
    t.setup("source")
    original=t.project
    # A disabled copy and a disabled processed clip still count as edit dependencies.
    assert t.commit(0,t.clip("take",0,50),t.clip("reverse",0,25,"V2","silent",pictureOnly=True),
                    t.clip("dupe",25,50,"V2","clone",pictureOnly=True),
                    dict(op="setCaptions",cues=[dict(text="保留",begin=1,end=11,visible=False,
                         font="Manduo-Test-Unavailable")]))["ok"]
    processed=pc.cli(t.cli, 'manduo_process_clip', original, data=dict(
        sequenceId="seq-1",clipId="reverse",action="reverse",expectedRevision=1,requestId="derive"), ok=None)
    assert processed["ok"],processed
    derived=processed["derivedAssetVersionId"]
    lut="LUT_3D_SIZE 2\n"+"".join(f"{x} {y} {z}\n" for z in (0,1) for y in (0,1) for x in (0,1))
    digest=sha256(lut.encode()).hexdigest()
    assert t.commit(2,*(dict(op="setClipMembership",clipId=k,pictureOnly=True,enabled=False)
                        for k in ("dupe","reverse")),
                    dict(op="setTransform",clipId="dupe",transform=dict(scale=1,rotationDeg=0,x=0,y=0,
                         effects=dict(cube=lut,cubeSha=digest))))["ok"]
    child=seq.seq("compound",3,clipIds=["take"],name="已用子序列")
    assert child["ok"],child
    key=child["sequenceId"]
    assert seq.seq("insert",4,childId=key,begin=50)["ok"]
    other=seq.seq("new",5,name="未用序列")
    assert other["ok"],other
    untouched=seq.read("seq-1")
    complete=t.root/"complete"
    all_report=t.invoke("package",original,complete)
    assert all_report["ok"] and all_report["historyIncluded"] and all_report["mode"]=="all",all_report
    assert len(all_report["sequences"])==3 and all_report["uniqueFiles"]==4,all_report
    with closing(sqlite3.connect(complete/"project.manduo")) as db:
        assert db.execute("SELECT COUNT(*) FROM history_stack").fetchone()[0]>0
    # H05. Removing an unused original must fail the full copy only.
    unused.rename(t.root/"detached-unused.mov")
    bad=t.invoke("package",original,t.root/"full-offline")
    assert not bad["ok"] and bad["issues"]==[dict(id="media-new",reason="missing")],bad
    assert not (t.root/"full-offline").exists()
    target=t.root/"portable"
    chosen=("--used","seq-1")
    preflight=t.invoke("package",original,target,*chosen,"--check")
    print("preflight",preflight)
    assert preflight["ok"] and preflight["omittedAssets"]==1 and preflight["revision"]==6
    assert preflight["missingFonts"]==["Manduo-Test-Unavailable"] and preflight["luts"]==[digest]
    assert not target.exists() and set(preflight["sequences"])=={"seq-1",key}
    assert not t.invoke("package",original,target,"--used","no-such")["ok"]
    # A proxy or identical sibling elsewhere must not replace offline sources.
    proxy=original/"cache"/"proxy"/"old.mov"
    proxy.parent.mkdir(parents=True)
    old.rename(proxy)
    for mode in [(),chosen]:
        failed=t.invoke("package",original,target,*mode)
        assert not failed["ok"] and not target.exists()
        assert {"media-old","media-clone"} <= {r["id"] for r in failed["issues"]},failed
    proxy.rename(old)
    client=t.McpClient(t.cli.with_name("manduo-mcp.exe"))
    try:
        assert client.operation("manduo_open_project",dict(path=str(original)))["ok"]
        args=dict(mode="used",sequenceId="seq-1",path=str(target))
        assert not client.operation("manduo_package",dict(args,expectedRevision=5))["ok"]
        packed=client.operation("manduo_package",dict(args,expectedRevision=6))
        assert packed["ok"] and not packed["historyIncluded"] and packed["uniqueFiles"]==3,packed
    finally:
        client.close()
    assert not list(t.root.glob(".manduo-packing-*")) and untouched==seq.read("seq-1")
    with closing(sqlite3.connect(original/"project.manduo")) as db:
        assert db.execute("SELECT COUNT(*) FROM history_stack").fetchone()[0]>0
    project=t.root/"relocated"
    target.rename(project)
    for path in (original,old,silent):
        path.rename(path.with_name("detached-"+path.name))
    def check(folder):
        manifest=json.loads((folder/"manifest.json").read_bytes())
        dbfile=folder/"project.manduo"
        assert manifest["projectSha256"]==sha256(dbfile.read_bytes()).hexdigest()
        for item in manifest["media"]:
            assert sha256((folder/item["path"]).read_bytes()).hexdigest()==item["sha256"]
        with closing(sqlite3.connect(dbfile)) as db:
            assert not db.execute("PRAGMA foreign_key_check").fetchall()
            assert not db.execute("SELECT * FROM history_stack").fetchall()
            assert not db.execute("SELECT * FROM roughcut_audio_link").fetchall()
            assert not db.execute("SELECT * FROM roughcut_run").fetchall()
            assert not db.execute("SELECT * FROM edit_batch").fetchall()
            assert not db.execute("SELECT * FROM media_object WHERE original_path IS NOT NULL").fetchall()
            assert db.execute("SELECT COUNT(*) FROM clip WHERE enabled=0").fetchone()[0]==2
        media_paths=media(folder)
        assert set(media_paths)=={"clone","old","silent",derived} and media_paths["clone"]==media_paths["old"]
        assert t.decode_frame_ids(media_paths[derived])==list(range(24,-1,-1))
    check(project)
    linked=t.root/"repack"
    assert t.invoke("package",project,linked,*chosen)["ok"]
    check(linked)
    project.rename(t.root/"first-package-detached")
    t.project=linked
    assert len(seq.read("seq-1")["nested"])==2 and len(seq.seq("list")["sequences"])==2
    out=seq.render("nested")
    assert t.decode_frame_ids(out)==list(range(50))*2
    t.tone(out,.4,440)
    t.tone(out,2.4,440)
    print("PASS full/used, nested twice, derived original, disabled duplicate, LUT, offline source, repackage, 100 frames")


def concurrent():
    """Edit the source after the staged media copy starts, before it finishes."""
    import subprocess
    import time
    old=Path(t.paths["old"])
    size=192*1024*1024
    with old.open("ab") as file:
        # ISO BMFF free-space box, valid video and PCM remain unchanged.
        file.write(size.to_bytes(4,"big")+b"free")
        file.truncate(file.tell()+size-8)
    t.paths.update(duplicate1=old,duplicate2=old)
    t.setup("concurrent")
    assert t.commit(0,t.clip("take",0,50))["ok"]
    target=t.root/"during-write"
    worker=subprocess.Popen([t.cli,"package",t.project,target],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
    try:
        limit=time.monotonic()+30
        while worker.poll() is None and time.monotonic()<limit:
            staged=next(t.root.glob(".manduo-packing-*/media/*"),None)
            if staged and staged.stat().st_size>0:
                break
            time.sleep(.002)
        assert worker.poll() is None and staged and time.monotonic()<limit,worker.returncode
        start=time.monotonic()
        assert t.commit(1,dict(op="setMarker",frame=10,name="复制时的编辑"))["ok"]
        assert worker.poll() is None and staged.exists(), "the original edit did not finish during packaging"
        print("live edit ms",round(1000*(time.monotonic()-start),2),flush=True)
        out,err=worker.communicate(timeout=90)
        assert worker.returncode==0 and json.loads(out)["revision"]==1,(out,err)
        snap=t.invoke("dump-sequence",target)["sequence"]
        current=t.invoke("dump-sequence",t.project)["sequence"]
        assert snap["revision"]==1 and snap["markers"]==[]
        assert current["revision"]==2 and current["markers"][0]["name"]=="复制时的编辑"
        assert media(target)["old"].stat().st_size==old.stat().st_size
        print("PASS live edit rev 2 while portable snapshot stays at rev 1")
        # Drop only the two large padding fixtures after recording their identity.
        media(target)["old"].unlink()
        old.unlink()
    finally:
        if worker.poll() is None:
            worker.communicate(timeout=90)


if __name__=="__main__":
    {"recovery":recovery, "package":package, "desktop":desktop,
     "full":disk_full, "concurrent":concurrent}[sys.argv[3]]()
