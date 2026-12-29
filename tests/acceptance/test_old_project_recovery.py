"""Exercise the real older CLI against disposable files only."""
import os, pathlib, shutil, sqlite3, subprocess, sys, tempfile
from contextlib import closing
new,old=map(lambda a:pathlib.Path(a).resolve(strict=True),sys.argv[1:3])
def call(cli,command,project,*args,fail=False):
    env=dict(os.environ,PATH=str(cli.parent)+os.pathsep+os.environ["PATH"],
             MLT_REPOSITORY=str(cli.parent/"lib/mlt"),QT_PLUGIN_PATH=str(cli.parent))
    res=subprocess.run([cli,command,project,*args],env=env,capture_output=True,timeout=30)
    assert bool(res.returncode)==fail,(res.returncode,res.stdout[-400:],res.stderr[-200:])
    return res.stdout+res.stderr
with tempfile.TemporaryDirectory() as temp:
    base=pathlib.Path(temp)
    root=base/"中文工程"
    call(old,"create",root,"before","original")
    # Pre-rename binaries created project.montaduo. Switch only this closed
    # disposable SQLite fixture to the filename understood by each binary.
    db=root/"project.manduo"
    old_db=db if db.is_file() else root/"project.montaduo"
    assert old_db.is_file() and not old_db.with_name(old_db.name + "-wal").exists()
    if old_db!=db:
        old_db.rename(db)
    with closing(sqlite3.connect(db)) as d:
        version=d.execute("select schema_version from project").fetchone()[0]
        assert version<7
        d.executescript("CREATE TRIGGER stop_upgrade BEFORE UPDATE OF schema_version ON project BEGIN SELECT RAISE(ABORT,'migration-interrupted');END;")
        original=d.execute("select type,name,sql from sqlite_master order by type,name").fetchall()
    assert b"migration-interrupted" in call(new,"open",root,fail=True)
    with closing(sqlite3.connect(db)) as d:
        assert d.execute("select type,name,sql from sqlite_master order by type,name").fetchall()==original
        assert d.execute("pragma quick_check").fetchone()[0]=="ok"
        d.execute("drop trigger stop_upgrade")
        d.commit()
    def reopen_old(fail=False):
        if old_db!=db:
            assert not old_db.exists() and not db.with_name(db.name+"-wal").exists()
            db.rename(old_db)
        try:
            return call(old,"open",root,fail=fail)
        finally:
            if old_db!=db:
                old_db.rename(db)
    reopen_old()
    call(new,"open",root)
    assert b"unsupported schema_version 7" in reopen_old(fail=True)
    call(new,"open",root)
    copies=list(root.glob("pre-v7-*.manduo"))
    assert len(copies)==2
    for i,backup in enumerate(copies):
        dest=base/str(i)
        dest.mkdir()
        shutil.copyfile(backup,dest/old_db.name)
        call(old,"open",dest)
    print("PASS v%d -> interrupted rollback -> v7, old rejection, two old backups reopened"%version)

    # Independent development builds assigned different shapes to v7. An
    # incompatible layout must be rejected before any journal or schema write.
    for variant in ("missing","partial","routing","mix","legacy-table","foreign"):
        work=base/("v7-"+variant)
        call(new,"create",work,"standalone","test")
        f=work/"project.manduo"
        with closing(sqlite3.connect(f)) as d:
            d.execute("pragma journal_mode=delete").fetchall()
            if variant in ("missing","foreign"):d.execute("drop table roughcut_audio_link")
            if variant=="partial":d.execute("alter table roughcut_audio_link drop column evidence")
            if variant in ("legacy-table","foreign"):
                d.execute("create table roughcut_music_link(run_id text primary key,request_key text not null,host_task_id text,state text not null,updated_at text not null)")
            if variant in ("routing","foreign"):
                d.execute("create table clip_routing(clip_id text primary key references clip(clip_id) on delete cascade,params text not null)")
            if variant in ("mix","foreign"):
                d.execute("create table sequence_mix(sequence_id text primary key references sequence(sequence_id) on delete cascade,master_db real not null,adjustments text not null)")
                d.execute("insert into sequence_mix values('seq-1',-7.5,'[]')")
            d.commit()
        before=f.read_bytes()
        refused=call(new,"open",work,fail=True)
        assert b"incompatible_schema_v7" in refused,(variant,refused[-400:])
        assert f.read_bytes()==before and not list(work.glob("project.manduo-*"))
    print("PASS six unrecognized v7 layouts refused before changing bytes, journal or tables")

    # The old build created the rough-cut tables lazily. Verify both layouts
    # as well as a populated one using the real old run and its original DDL.
    if version==6:
        import json
        for variant in ("absent","empty","legacy"):
            work=base/variant
            call(old,"create",work,"original","old")
            file=work/old_db.name
            start=base/(variant+".json")
            start.write_text(json.dumps(dict(sequenceId="seq-1",skillId="old",skillVersion="0",skillDigest="d")))
            p=subprocess.run([old,"call","manduo_run_start",work,start],capture_output=True,timeout=30)
            assert p.returncode==0,(p.stdout,p.stderr)
            rid=json.loads(p.stdout)["run"]["runId"]
            row=(rid,"request-original","accepted-task","intent","2026-12-27")
            with closing(sqlite3.connect(file)) as d:
                if variant=="absent":d.execute("drop table roughcut_music_link")
                if variant=="legacy":d.execute("insert into roughcut_music_link values(?,?,?,?,?)",row)
                d.commit()
            if file.name!=db.name:
                file=file.rename(work/db.name)
            call(new,"open",work)
            with closing(sqlite3.connect(file)) as d:
                assert not d.execute("select 1 from sqlite_master where name='roughcut_music_link'").fetchall()
                actual=d.execute("select run_id,request_key,host_task_id,state,updated_at,origin,selection,placement from roughcut_audio_link").fetchall()
                assert actual==([(*row,"legacy",None,None)] if variant=="legacy" else []),actual
                assert not d.execute("pragma foreign_key_check").fetchall()
            assert len(list(work.glob("pre-v7-*.manduo")))==1
        print("PASS legacy music links absent, empty and populated")
