"""Exercise the real older CLI against disposable files only."""
import program_client as pc
import argparse, json, os, pathlib, shutil, sqlite3, subprocess, tempfile
from contextlib import closing
parser=argparse.ArgumentParser(description=__doc__)
for arg in ("new","old","--aa29-v7","--cut4-v7","--main-v8"):
    parser.add_argument(arg,type=lambda a:pathlib.Path(a).resolve(strict=True))
args=parser.parse_args()
new,old=args.new,args.old

def invoke(cli,*command,fail=False):
    env=dict(os.environ,PATH=str(cli.parent)+os.pathsep+os.environ["PATH"],
             MLT_REPOSITORY=str(cli.parent/"lib/mlt"),QT_PLUGIN_PATH=str(cli.parent))
    res=subprocess.run([cli,*command],env=env,capture_output=True,timeout=30)
    assert bool(res.returncode)==fail,(res.returncode,res.stdout[-400:],res.stderr[-200:])
    return res

def call(cli,*command,fail=False):
    res=invoke(cli,*command,fail=fail)
    return res.stdout+res.stderr

def start_run(cli,work):
    start=work/"start.json"
    start.write_text(json.dumps(dict(sequenceId="seq-1",skillId="old",skillVersion="0",skillDigest="d")))
    return pc.cli(cli,"manduo_run_start",work,json.loads(start.read_text()))["run"]["runId"]

def versions(db):
    return (db.execute("select schema_version from project").fetchone()[0],
            db.execute("select version from schema_version").fetchone()[0])

def tables(db):
    return {r[0] for r in db.execute("select name from sqlite_master where type='table'")}

def snapshot(db):
    # Compare persisted rows, including the full evidence, selection and placement JSON.
    keep={"sequence","track","asset_version","clip","roughcut_run","roughcut_step","roughcut_event",
          "clip_routing","sequence_mix","sequence_nested","roughcut_audio_link","roughcut_music_link"}
    return {name:db.execute(f"select * from {name} order by 1,2").fetchall() for name in keep & tables(db)}

def seed_cut(db,nested=False):
    db.executescript("""
        insert into asset_version(asset_version_id,alias,created_at,duration_ticks,time_base_num,time_base_den)
          values('source','原声','2026-12-29',25,1,25);
        insert into clip(clip_id,track_id,asset_version_id,timeline_begin,timeline_end,source_start_pts,
                         source_end_pts,source_time_base_num,source_time_base_den)
          values('dialogue','A1','source',0,25,0,25,1,25);
        insert into clip_routing values('dialogue',
          '{"channel":"left","audioStreamIndex":1,"gainDb":-2,"fadeInFrames":2,"fadeOutFrames":3,"muted":false}');
        insert into sequence_mix values('seq-1',-7.5,'[{"id":"grade","trackId":"V1","begin":0,"end":25}]');
    """)
    if nested:
        db.executescript("""
            insert into sequence select 'parent','组合',frame_rate_num,frame_rate_den,width,height,
              audio_sample_rate,audio_channels,color_space from sequence where sequence_id='seq-1';
            insert into sequence_nested values('parent','[{"id":"child","childId":"seq-1","begin":0,"end":25}]');
        """)

def seed_audio(db,rid):
    db.execute("""insert into roughcut_audio_link(run_id,cue_id,kind,attempt_id,request_key,
        fingerprint,host_task_id,change_set_id,plan_ref,state,outputs,evidence,choice_revision,selection,placement)
        values(?,'intro','speech','take-2','request-speech','frozen','host-speech','change-id','plan-id',
          'placed','[{"version":2}]','[{"review":"中文试听"}]',3,'{"version":2}','{"clipId":"speech-clip"}')""",(rid,))

def check_upgrade(work,previous,version):
    path=work/"project.manduo"
    with closing(sqlite3.connect(path)) as d:
        assert versions(d)==(version,version)
        before=snapshot(d)
    call(new,"open",work)
    call(new,"open",work)
    backups=list(work.glob("pre-v9-*.manduo"))
    assert len(backups)==1
    restored=work/"restore"
    restored.mkdir()
    copy=restored/path.name
    shutil.copyfile(backups[0],copy)
    with closing(sqlite3.connect(copy)) as d:
        assert versions(d)==(version,version) and snapshot(d)==before
        assert d.execute("pragma quick_check").fetchone()==("ok",)
    if previous:
        call(previous,"open",restored)
        assert b"unsupported schema_version 9" in call(previous,"open",work,fail=True)
    with closing(sqlite3.connect(path)) as d:
        assert versions(d)==(9,9) and "roughcut_music_link" not in tables(d)
        assert {"clip_routing","sequence_mix","sequence_nested","roughcut_audio_link"} <= tables(d)
        assert d.execute("pragma quick_check").fetchone()==("ok",)
        assert not d.execute("pragma foreign_key_check").fetchall()
        legacy=before.pop("roughcut_music_link",[])
        creators=before.pop("roughcut_audio_link",[])
        assert d.execute("select * from roughcut_audio_link where origin='creator' order by 1,2").fetchall()==creators
        assert d.execute("""select run_id,request_key,host_task_id,state,updated_at,selection,placement
            from roughcut_audio_link where origin='legacy' order by 1,2""").fetchall()==[(*row,None,None) for row in legacy]
        assert d.execute("select count(*) from roughcut_audio_link").fetchone()[0]==len(legacy)+len(creators)
        after=snapshot(d)
        for name,rows in before.items():
            assert after[name]==rows,(name,rows,after[name])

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
        assert 1<=version<=8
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
    assert b"unsupported schema_version 9" in reopen_old(fail=True)
    call(new,"open",root)
    copies=list(root.glob("pre-v9-*.manduo"))
    assert len(copies)==2
    for i,backup in enumerate(copies):
        dest=base/str(i)
        dest.mkdir()
        shutil.copyfile(backup,dest/old_db.name)
        call(old,"open",dest)
    print("PASS v%d -> interrupted rollback -> v9, old rejection, two old backups reopened"%version)

    # The old build created the rough-cut tables lazily. Verify both layouts
    # as well as a populated one using the real old run and its original DDL.
    if version==6:
        for variant in ("absent","empty","legacy"):
            work=base/variant
            call(old,"create",work,"original","old")
            file=work/old_db.name
            rid=start_run(old,work)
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
            assert len(list(work.glob("pre-v9-*.manduo")))==1
        print("PASS legacy music links absent, empty and populated")

    # Use the actual historical binaries when supplied. Keep the two-argument
    # test portable by deriving equivalent layouts from a disposable project.
    legacy_sql="""create table roughcut_music_link(run_id text primary key,request_key text not null,
                  host_task_id text,state text not null,updated_at text not null)"""
    fixtures={}
    for label,cli,v in (("aa29",args.aa29_v7,7),("cut4",args.cut4_v7,7),("main",args.main_v8,8)):
        work=base/label
        call(cli or new,"create",work,label,"升级")
        rid=start_run(cli or new,work)
        path=work/"project.manduo"
        with closing(sqlite3.connect(path)) as d:
            d.execute("pragma foreign_keys=on")
            if not cli:
                d.execute("update project set schema_version=?",(v,))
                d.execute("update schema_version set version=?",(v,))
                if v==7:
                    d.execute("drop table sequence_nested")
                if label=="aa29":
                    d.execute("drop table clip_routing")
                    d.execute("drop table sequence_mix")
                else:
                    d.execute("drop table roughcut_audio_link")
                    d.execute(legacy_sql)
            assert versions(d)==(v,v),(label,versions(d))
            assert ("roughcut_audio_link" in tables(d))==(label=="aa29")
            assert ("sequence_nested" in tables(d))==(v==8)
            if label=="aa29":
                assert not {"clip_routing","sequence_mix","roughcut_music_link"} & tables(d)
                seed_audio(d,rid)
                audio_ddl=d.execute("""select sql from sqlite_master where tbl_name='roughcut_audio_link'
                                       and sql is not null order by type desc""").fetchall()
            else:
                seed_cut(d,nested=v==8)
                d.execute("insert into roughcut_music_link values(?,?,?,?,?)",
                          (rid,"legacy-request","accepted-task","intent","2026-12-28"))
            d.commit()
        assert not path.with_name(path.name+"-wal").exists()
        fixture=base/(label+".manduo")
        shutil.copyfile(path,fixture)
        fixtures[label]=fixture
        check_upgrade(work,cli,v)
        print(f"PASS {label} v{v} -> v9: preserved data and backup ({cli or 'derived layout'})")

    for variant in ("no-music","mixed"):
        work=base/variant
        work.mkdir()
        path=work/"project.manduo"
        shutil.copyfile(fixtures["cut4"],path)
        with closing(sqlite3.connect(path)) as d:
            if variant=="mixed":
                for (statement,) in audio_ddl:
                    d.execute(statement)
                seed_audio(d,d.execute("select run_id from roughcut_run").fetchone()[0])
            else:
                d.execute("drop table roughcut_music_link")
            d.commit()
        check_upgrade(work,None,7)
    print("PASS cut4 v7 without music links and mixed v7 with both audio and music links")

    # Both development branches may retain a copy of the same historic job.
    # A conflicting record must roll back the entire upgrade, without discarding either copy.
    for divergent in (False,True):
        work=base/("divergent" if divergent else "equivalent")
        work.mkdir()
        path=work/"project.manduo"
        shutil.copyfile(fixtures["cut4"],path)
        with closing(sqlite3.connect(path)) as d:
            for (statement,) in audio_ddl:
                d.execute(statement)
            d.execute('''insert into roughcut_audio_link(run_id,cue_id,kind,attempt_id,request_key,
                fingerprint,host_task_id,state,origin,updated_at)
                select run_id,'legacy','music','legacy',request_key,'',host_task_id,state,'legacy',updated_at
                from roughcut_music_link''')
            if divergent:
                d.execute("update roughcut_audio_link set host_task_id='other-task'")
            d.commit()
            before=snapshot(d)
        result=call(new,"open",work,fail=divergent)
        with closing(sqlite3.connect(path)) as d:
            if divergent:
                assert b"music link migration incomplete" in result and versions(d)==(7,7)
                assert snapshot(d)==before
            else:
                assert versions(d)==(9,9) and "roughcut_music_link" not in tables(d)
                assert snapshot(d)["roughcut_audio_link"]==before["roughcut_audio_link"]
    print("PASS mixed v7 duplicate preserved once and divergent legacy identity rolled back")

    # Invalid layouts must fail before any backup, journal or schema change.
    current=base/"current"
    call(new,"create",current,"current","test")
    fixtures["current"]=current/"project.manduo"
    bad=[
        ("aa29",7,"drop table roughcut_audio_link"),
        ("aa29",7,"alter table roughcut_audio_link drop column evidence"),
        ("aa29",7,legacy_sql),
        ("cut4",7,"drop table clip_routing"),
        ("cut4",7,"drop table sequence_mix"),
        ("cut4",7,"alter table clip_routing drop column params"),
        ("cut4",7,"alter table sequence_mix drop column master_db"),
        ("cut4",7,"alter table roughcut_music_link drop column host_task_id"),
        ("main",8,"drop table sequence_nested"),
        ("current",9,"alter table roughcut_audio_link drop column evidence"),
        ("current",9,legacy_sql),
    ]+[("current",9,"drop table "+name)
       for name in ("roughcut_audio_link","clip_routing","sequence_mix","sequence_nested")]
    for i,(label,v,change) in enumerate(bad):
        work=base/f"bad-{i}"
        work.mkdir()
        path=work/"project.manduo"
        shutil.copyfile(fixtures[label],path)
        with closing(sqlite3.connect(path)) as d:
            d.execute("pragma journal_mode=delete").fetchall()
            d.execute(change)
            d.commit()
        before=path.read_bytes()
        refused=call(new,"open",work,fail=True)
        assert f"incompatible_schema_v{v}".encode() in refused,(label,change,refused[-400:])
        assert path.read_bytes()==before and not list(work.glob("project.manduo-*"))
        assert not list(work.glob("pre-v*.manduo"))
    print(f"PASS {len(bad)} incomplete v7/v8/v9 layouts refused without writing")
