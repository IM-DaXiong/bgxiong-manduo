"""Terminate only the private test server at deterministic transport boundaries."""
from pathlib import Path
import json
import sqlite3
import sys
import time
from program_pairs import Pair,batch,clip,step,tracks

EXE,SOURCE,ROOT=(Path(s).resolve() for s in sys.argv[1:4])
for dispatched in (False,True):
    c=Pair(EXE.parent,True,SOURCE,ROOT/('lost_reply' if dispatched else 'truncated_request'),False)
    try:
        c.start()
        c.create(24)
        c.call('commit_edit',batch=batch('insert',0,clip('base',0,96,0,24)))
        database=c.project/'project.manduo'
        change=batch('split-once',1,dict(op='splitClip',clipId='base',atTimelineFrame=48,rightClipId='right'))
        # Keep the private pipe unread. A large response cannot fit before the lost client reconnects.
        payload=dict(programId='lost',programVersion=1,catalogRev=c.rev,rulesRev=c.rules,
                     steps=[step('c','commit_edit',batch=change)],
                     **{'return':dict(revision={'$ref':'c#/revision'},padding='x'*(256*1024))})
        rpc=dict(jsonrpc='2.0',id=970,method='tools/call',params=dict(name='manduo_run',arguments=payload))
        line=json.dumps(rpc)+'\n'
        sent=line if dispatched else line[:160]
        (c.root/'wire.txt').write_text(sent,encoding='utf8')
        c.p.stdin.write(sent)
        c.p.stdin.flush()
        with sqlite3.connect(database.as_uri()+'?mode=ro',uri=True) as con:
            if dispatched:
                deadline=time.monotonic()+10
                while time.monotonic()<deadline:
                    row=con.execute("SELECT state FROM program_control WHERE id='lost'").fetchone()
                    if row==('settled',):
                        break
                    time.sleep(.01)
                else:
                    raise TimeoutError('service did not settle')
            actual=con.execute("SELECT count(*) FROM revision WHERE request_id='split-once'").fetchone()[0]
            assert actual==int(dispatched)
        assert c.p.poll() is None
        c.p.terminate()
        c.p.wait(timeout=10)
        c.p.stdin.close()
        c.p.stdout.close()
        c.p=None
        assert c.reopen()==1+int(dispatched)
        assert c.rev==payload['catalogRev']
        reply=c.invoke('run',**payload)
        if dispatched:
            assert reply['error']['code']=='RESULT_EXPIRED'
        else:
            assert reply['state']=='succeeded' and reply['output']['revision']==2
        assert c.reopen()==2 and len(tracks(c.dump(),'V1'))==2
        with sqlite3.connect(database.as_uri()+'?mode=ro',uri=True) as con:
            assert con.execute("SELECT count(*) FROM revision WHERE request_id='split-once'").fetchone()==(1,)
        print('PASS',c.root.name,'exactly one split after reconnect')
    finally:
        c.close()
        c.log.close()
        c.service.close()
