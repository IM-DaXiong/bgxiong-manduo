"""Exercise admission and native receipt durability with faults in private databases."""
from pathlib import Path
import sqlite3
import sys
from program_pairs import Pair,batch,clip,step,ref,tracks

EXE, SOURCE, ROOT = (Path(a).resolve() for a in sys.argv[1:4])
points = {
    'admit': "INSERT ON program_control WHEN NEW.id='split'",
    'claim': "INSERT ON program_effect WHEN NEW.id='split'",
    'native': "INSERT ON revision WHEN NEW.request_id='native-split'",
    'record': "UPDATE ON program_effect WHEN NEW.id='split' AND NEW.state='succeeded'",
    'settle': "UPDATE ON program_control WHEN NEW.id='split' AND NEW.state='settled'"
}
for point, injection in points.items():
    c=Pair(EXE.parent,True,SOURCE,ROOT/point,False)
    try:
        c.start()
        c.create(24)
        c.call('commit_edit',batch=batch('insert',0,clip('base',0,96,0,24)))
        database=c.project/'project.manduo'
        assert database.is_file()
        request=batch('native-split',1,dict(op='splitClip',clipId='base',atTimelineFrame=48,rightClipId='right'))
        steps=[step('c','commit_edit',batch=request),step('d','dump_sequence',sequenceId='seq-1')]
        with sqlite3.connect(database) as conn:
            conn.execute(f"CREATE TRIGGER fault BEFORE {injection} BEGIN SELECT RAISE(ABORT,'fault'); END")
        reply=c.run(steps,ref('d'),program_id='split')
        assert reply['state'] in ('failed','unknown'),reply
        c.close()
        with sqlite3.connect(database) as conn:
            assert conn.execute('PRAGMA integrity_check').fetchone()==('ok',)
            facts=conn.execute("SELECT count(*) FROM revision WHERE request_id='native-split'").fetchone()[0]
            assert facts==int(point in ('record','settle'))
            ledger=conn.execute("SELECT state FROM program_control WHERE id='split'").fetchone()
            if point=='admit':
                assert ledger is None
            if point in ('record','settle'):
                assert reply['state']=='unknown',reply
                assert conn.execute("SELECT request_id FROM program_effect WHERE id='split'").fetchone()==('native-split',)
            conn.execute('DROP TRIGGER fault')
        assert c.reopen()==1+facts
        again=c.run(steps,ref('d'),program_id='split')
        if point=='admit':
            assert again['state']=='succeeded'
            facts=1
        else:
            assert again['error']['code'] in ('PROGRAM_UNKNOWN','RESULT_EXPIRED'),again
        assert c.reopen()==1+facts
        assert len(tracks(c.dump(),'V1'))==1+facts
        with sqlite3.connect(database.as_uri()+'?mode=ro',uri=True) as conn:
            assert conn.execute("SELECT count(*) FROM revision WHERE request_id='native-split'").fetchone()==(facts,)
        print('PASS',point,reply['state'],ledger,'retry',again['state'],'native split count',facts)
    finally:
        c.close()
        c.log.close()
        c.service.close()
