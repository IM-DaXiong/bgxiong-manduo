"""CP31. Exercise the real stdio server. Seed a private v9 project using S00 only."""
from pathlib import Path
import json
import os
import subprocess
import sys
from uuid import uuid4

EXE=Path(sys.argv[1]).resolve()
ROOT=Path(sys.argv[2]).resolve()
ROOT.mkdir(parents=True,exist_ok=True)
ENV=dict(os.environ,LOCALAPPDATA=str(ROOT),APPDATA=str(ROOT),BGXIONG_RUNTIME_REGISTRY=str(ROOT/'registry.json'))
LOG=(ROOT/'requests.jsonl').open('a',encoding='utf8')
contracts=Path(__file__).resolve().parents[2]/'contracts/program'

class Client:
    def __init__(self,exe=EXE,profile='full',dirs=()):
        self.n=0
        opts=['--profile',profile]
        for path in dirs:
            opts.extend(['--allow-dir',str(path)])
        self.p=subprocess.Popen([str(exe),*opts],stdin=-1,stdout=-1,text=True,encoding='utf8',env=ENV)
        initial=self.rpc('initialize',protocolVersion='2025-06-18',capabilities={})
        assert initial['result']['serverInfo']['name']=='bgxiong-manduo'
        self.p.stdin.write('{"jsonrpc":"2.0","method":"notifications/initialized"}\n')

    def rpc(self,method,**params):
        self.n+=1
        msg=dict(jsonrpc="2.0",method=method,id=self.n,params=params)
        return self.raw(json.dumps(msg))

    def raw(self,request):
        self.p.stdin.write(request+'\n')
        self.p.stdin.flush()
        line=self.p.stdout.readline()
        assert line, self.p.poll()
        reply=json.loads(line)
        LOG.write(request+'\n'+line)
        LOG.flush()
        return reply

    def invoke(self,operation,**arguments):
        reply=self.rpc('tools/call',name='manduo_'+operation,arguments=arguments)
        if 'error' in reply:
            return dict(protocolError=reply['error'])
        return json.loads(reply['result']['content'][0]['text'])

    def refresh(self):
        version=self.invoke('describe',view='version')
        self.rev,self.rules=version['catalogRev'],version['rulesRev']

    def program(self,programId,steps,output=None,entry='run'):
        if output is None:
            output={'$ref':steps[-1]['id']+'#'}
        return self.invoke(entry,programVersion=1,catalogRev=self.rev,rulesRev=self.rules,programId=programId,steps=steps,**{'return':output})

    def __enter__(self):
        return self

    def __exit__(self,*_):
        self.p.stdin.close()
        assert self.p.wait(timeout=10)==0

def host_index():
    import sqlite3
    from concurrent.futures import ThreadPoolExecutor
    create=step("s","create_project",path=str(ROOT/"host-index"),projectId="host-index",name="Host index")
    with Client() as first, Client() as second, ThreadPoolExecutor(max_workers=2) as pool:
        first.refresh()
        second.refresh()
        assert first.rev==second.rev
        results=list(pool.map(lambda c:c.program("host-cas",[create]),[first,second]))
        assert sum(r["state"]=="succeeded" for r in results)==1,results
        rejected=next(r for r in results if r["state"]!="succeeded")
        assert rejected["error"]["code"] in ("PROGRAM_UNKNOWN","RESULT_EXPIRED"),results
        # Existing host connection may be used again, with a different key.
        for n,client in enumerate((first,second)):
            client.refresh()
            loaded=client.program("another-"+str(n),[step("s","open_project",path=str(ROOT/"host-index"))])
            assert expect_success(loaded)["revision"]==0
    with Client() as c:
        c.refresh()
        assert c.program("host-cas",[create])["error"]["code"]=="RESULT_EXPIRED"
        changed=dict(create,args=dict(create["args"],name="changed"))
        assert c.program("host-cas",[changed])["error"]["code"]=="PROGRAM_CONFLICT"
    with sqlite3.connect((ROOT/"manduo-program.sqlite").as_uri()+"?mode=ro",uri=True) as db:
        assert db.execute("PRAGMA integrity_check").fetchone()==("ok",)
        assert db.execute("PRAGMA journal_mode").fetchone()==("wal",)
        assert db.execute("SELECT state,step FROM program_control WHERE id='host-cas'").fetchall()==[("settled","s")]
        assert db.execute("SELECT count(*) FROM program_effect WHERE id='host-cas'").fetchone()==(1,)
        assert db.execute("SELECT state,step FROM program_effect WHERE id='host-cas'").fetchone()==("succeeded","s")
    print("PASS host CAS, connection reuse, process reopen and payload conflict")


def vectors():
    with Client() as c:
        c.refresh()
        cases=json.loads((contracts/'vectors.json').read_text(encoding='utf8'))['cases']
        failures=[]
        for case in cases:
            program=dict(case['program'],catalogRev=c.rev)
            status=c.invoke('check',**program)
            if (status.get('state')=='checked')!=case['valid']:
                failures.append([case['id'],status])
            elif case['valid']:
                got=c.invoke('read',**program)
                if 'error' in case:
                    if got.get('error',{}).get('code')!=case['error']:
                        failures.append([case['id'],got])
                elif got.get('state')!='succeeded' or got['output']!=case['output']:
                    failures.append([case['id'],got])
        assert not failures, failures
        print('PASS',len(cases),'shared program vectors')


def step(id,op,**args):
    return dict(id=id,op='manduo_'+op,args=args)

def expect_success(got):
    assert got.get('state')=='succeeded',got
    return got['output']

def seed():
    # Four requests from the frozen S00 test_mcp_edits fixture, including real media.
    rows=[json.loads(s)[0]['params'] for s in (BASE/'case13/steps.jsonl').read_text(encoding='utf8').splitlines()[1:4]]
    assert not (ROOT/'project').exists()
    rows[0]['arguments']['path']=str(ROOT/'project')
    with Client(BASE/'min/manduo-mcp.exe') as c:
        for row in rows:
            got=c.invoke(row['name'].removeprefix('manduo_'),**row['arguments'])
            assert got['ok'], got
    assert got['revision']==1
    print('PASS S00 private seed',rows[-1]['arguments']['batch']['requestId'])

def legacy_envelopes():
    old=json.loads((BASE/'full.jsonl').read_text(encoding='utf8').splitlines()[1])['result']['tools']
    assert len({row['name'] for row in old})==88
    for profile in ('full','lite','standard'):
        with Client(profile=profile) as c:
            c.refresh()
            for tool in old:
                for entry in ('find','describe','check','read','run'):
                    result=c.invoke(entry,name=tool['name'],arguments={})
                    assert result['protocolError']['code']==-32602,(entry,result)
            assert c.invoke('describe',view='version')['catalogRev']==c.rev
            print('PASS',profile,'88 legacy envelopes rejected by each of the five entries')


def profiles():
    old=json.loads((BASE/'full.jsonl').read_text(encoding='utf8').splitlines()[1])['result']['tools']
    assert len(old)==88
    for profile in ('full','lite','standard'):
        with Client(profile=profile) as c:
            c.refresh()
            tools=c.rpc('tools/list')['result']['tools']
            assert [t['name'] for t in tools]==['manduo_'+s for s in ('find','describe','check','read','run')]
            ids={r['operationId'] for r in c.invoke('find')['operations']}
            desc=c.invoke('describe',view='schema',ids=sorted(ids))
            by_id={r['operationId']:r['inputSchema'] for r in desc['operations']}
            assert set(by_id)==ids
            src=('' if c.program('caps',[step('v','capabilities')],entry='read')['output']['compile']['media'] else 'min-')
            rows=(BASE/(src+profile+'.jsonl')).read_bytes().splitlines()
            truth=json.loads(json.loads(rows[2])['result']['contents'][0]['text'])['tools']
            assert {t['name'] for t in truth}==ids
            for old_op in truth:
                key=old_op['name']
                prior=old_op['inputSchema']
                if key not in ('manduo_preview_edit','manduo_commit_edit'):
                    assert by_id[key]==prior,key
                    continue
                expanded=json.loads(json.dumps(prior))
                # The old envelope ignored misspellings. Both program operations
                # reject fields outside their declared payload before dispatch.
                assert prior['additionalProperties'] is True
                expanded['additionalProperties']=False
                prop=expanded['properties']
                schema=json.loads((contracts.parent/'roughcut/v1/edit-batch.schema.json').read_bytes())
                assert schema['required']==prop['batch']['required']
                assert prop['batch']['properties']['operations']['minItems']==1
                schema['properties']['operations']['minItems']=1
                prop['batch']=schema
                ticket='planRef' if key=='manduo_preview_edit' else 'previewRef'
                expanded['oneOf']=[{'required':['batch']},{'required':[ticket]}]
                assert by_id[key]==expanded,key
            page=c.invoke('find',limit=9)
            first=page['nextCursor']
            seen=[]
            while True:
                seen.extend(x['operationId'] for x in page['operations'])
                if 'nextCursor' not in page:break
                page=c.invoke('find',limit=9,cursor=page['nextCursor'])
            assert seen==sorted(ids)
            assert 'protocolError' in c.invoke('find',limit=9,query='export',cursor=first)
            for hidden in {op['name'] for op in old}-ids:
                denied=c.program('forbidden',[step('s',hidden.removeprefix('manduo_'))])
                assert denied['error']['code']=='OPERATION_UNAVAILABLE',denied
            resource=c.rpc('resources/read',uri='manduo://docs/tools.json')['result']
            assert json.loads(resource['contents'][0]['text'])==desc
            for tool in old:
                reply=c.rpc('tools/call',name=tool['name'],arguments={})
                assert reply['error']['code']==-32602,reply
            if profile=='lite':
                assert 'manduo_dump_sequence' not in ids
                assert 'protocolError' in c.invoke('describe',view='schema',ids=['manduo_dump_sequence'])
                blocked=c.program('hidden',[step('d','dump_sequence')],entry='read')
                assert blocked['error']['code']=='OPERATION_UNAVAILABLE',blocked
            dup=c.raw('{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"manduo_run","arguments":{"a":0,"\\u0061":1}}}')
            assert dup['error']['code']==-32700,dup
            print('PASS profile',profile,len(ids),'visible, rejected',len(old),'legacy requests, duplicate key refused')
    for args in (['--profile','invalid'],['--profile'],['--profile','']):
        assert subprocess.run([EXE,*args],capture_output=True,env=ENV).returncode==2

def opening(c,pid):
    c.refresh()
    before=c.rev
    opened=expect_success(c.program(pid,[step('o','open_project',path=str(ROOT/'project'))]))
    c.refresh()
    assert c.rev!=before
    assert opened['projectId']=='mcp-p1',opened
    return opened['revision']

def readback(c,rev):
    result=expect_success(c.program('read',[step('s','project_status'),step('d','dump_sequence',sequenceId='seq-1')],
                                 {'status':{'$ref':'s#'},'seq':{'$ref':'d#/sequence'}},entry='read'))
    assert result['status']['revision']==rev,result['status']
    clips=[clip for track in result['seq']['videoTracks'] for clip in track['clips']]
    ranges=[(v['timeline']['begin'],v['timeline']['end']) for v in clips]
    assert ranges==([(0,96)] if rev==1 else [(0,48),(48,96)]),ranges
    print('PASS sequence',rev,ranges)
    return result

def batch():
    return dict(projectId='mcp-p1',sequenceId='seq-1',requestId='mcp-split',expectedRevision=1,
                operations=[dict(op='splitClip',clipId='clip-m',atTimelineFrame=48,rightClipId='clip-m-b')])

def chain():
    with Client(dirs=(ROOT,)) as c:
        assert opening(c,'open')==1
        initial=readback(c,1)
        edits=batch()
        preview=step('p','preview_edit',batch=edits)
        commit=step('c','commit_edit',previewRef={'$ref':'p#/previewRef'})
        inspect=c.program('one',[preview,commit],entry='check')
        assert inspect['state']=='checked',inspect
        assert inspect['steps'][1]['dependencies']==['p']
        assert c.program('ro',[dict(preview,when=False)],entry='read')['error']['code']=='READ_ONLY'
        bad=c.program('bad',[step('a','commit_edit',batch=edits),step('b','commit_edit',batch=dict(edits,operations=[dict(op='splitClip')]))])
        assert bad['error']['code']=='INVALID_ARGUMENTS' and bad['error']['argumentPath']=='/batch/operations/0',bad
        for op in ('preview_edit','commit_edit'):
            for entry in ('check','run'):
                empty=dict(id='b',op='manduo_'+op,args={'$literal':{'batch':dict(edits,operations=[])}})
                failure=c.program('empty-'+entry+'-'+op,[step('a','commit_edit',batch=edits),empty],entry=entry)
                assert failure['steps'][0]['state']=='notStarted' and failure['error']['stepId']=='b',failure
                assert failure['error']['code']=='INVALID_ARGUMENTS' and failure['error']['argumentPath']=='/batch/operations',failure
        assert c.program('bad-ref',[step('a','commit_edit',batch=edits),dict(id='x',let={'$ref':'z#'})])['error']['code']=='EXPR_REFERENCE'
        assert readback(c,1)==initial
        ticket=expect_success(c.program('preview',[preview]))['previewRef']
        assert readback(c,1)==initial
        print('PASS check, invalid tail, read-only and preview preserve timeline')
        got=c.program('one',[preview,commit,step('d','dump_sequence')],
                      {'commit':{'$ref':'c#'},'second':{'$ref':'d#/sequence/videoTracks/0/clips/1/timeline'}})
        result=expect_success(got)
        assert result['commit']['revision']==2 and result['second']=={'begin':48,'end':96}
        assert c.program('one',[preview])['error']['code']=='PROGRAM_CONFLICT'
        expected=readback(c,2)
        (ROOT/'ticket.txt').write_text(ticket)
    with Client(dirs=(ROOT,)) as c:
        assert opening(c,'reopen')==2
        assert readback(c,2)==expected
        refused=c.program('old-ref',[step('c','commit_edit',previewRef=ticket)])
        assert refused['error']['nativeCode']=='preview_ref_invalid_or_expired',refused
        print('PASS reopen and expired preview ticket')

def native():
    with Client(dirs=(ROOT,)) as c:
        assert opening(c,'native-open')==2
        edits=batch()
        replay=c.program('repeat-native',[step('c','commit_edit',batch=edits)])
        assert expect_success(replay)['revision']==2
        same=c.program('repeat-native',[step('c','commit_edit',batch=edits)])
        assert same['error']['code']=='RESULT_EXPIRED',same
        stale=dict(edits,requestId='another')
        conflict=dict(edits,operations=[dict(edits['operations'][0],atTimelineFrame=49)])
        for label,b,code in [('stale',stale,'revision_conflict'),('conflict',conflict,'request_payload_conflict')]:
            out=c.program(label,[step('c','commit_edit',batch=b)])
            assert out['error']['nativeCode']==code,out
        assert expect_success(c.program('receipt',[step('q','edit_receipt',requestId='mcp-split')],entry='read'))['ok']
        readback(c,2)
        print('PASS native batch replay, program tombstone, different payload conflict and revision CAS')

def limits():
    with Client(dirs=(ROOT,)) as c:
        c.refresh()
        denied=c.program('outside',[step('o','open_project',path=str(BASE/'case13/project'))])
        assert denied['error']['code']=='DIRECTORY_NOT_AUTHORIZED',denied
        denied=c.program('nested',[step('a','run')])
        assert denied['error']['code']=='OPERATION_UNAVAILABLE'
        bad_batch=batch()
        bad_batch['operations'][0]['unsafeExtra']=1
        denied=c.program('extra',[step('c','commit_edit',batch=bad_batch)],entry='check')
        assert denied['error']['code']=='INVALID_ARGUMENTS',denied
        checks=[
            ({'$sub':[{'$add':[9007199254740991,1]},1]},'EXPR_INTEGER'),
            ({'$eq':[2.5,2.5]},'EXPR_INTEGER'),
            ({'$lt':[True,False]},'EXPR_TYPE'),
            ({'$assert':{'$add':[1,2]}},'EXPR_TYPE'),
            ({'$sortBy':[[],True]},'EXPR_TYPE'),
            ({'$eq':[None,0]},'EXPR_TYPE'),
            ({'$and':[False,{'$lt':['2',3]}]},'EXPR_TYPE'),
            ({'$filter':[[],{'$map':[[],True]}]},'EXPR_TYPE'),
            ({'$add':[18446744073709551615,1]},'EXPR_INTEGER'),
        ]
        for expr,code in checks:
            response=c.program('invalid-literal',[dict(id='x',let=expr)],entry='check')
            assert response['error']['code']==code,(expr,response)
        for value in (9007199254740992,18446744073709551615,-9223372036854775808):
            got=c.program('large',[dict(id='x',let=value)],entry='read')
            assert expect_success(got)==value,got
        for value in (18446744073709551616,-9223372036854775809):
            got=c.program('overflow',[dict(id='x',let=value)],entry='read')
            assert got['protocolError']['code']==-32700,got
        source=[1]*50001
        x={'$map':[source,{'$item':''}]}
        denied=c.program('budget',[dict(id='x',let=x),dict(id='y',let=x)],entry='read')
        assert denied['error']['code']=='EXPR_BUDGET' and denied['error']['stepId']=='y',denied
        # A direct whole-value return is charged at storage, reference and
        # projection. Include JSON quotes at the exact 8 MiB boundary.
        for n in [2796200,2796201]:
            payload="a"*n
            reply=c.program("direct-budget",[dict(id="x",let=payload)],entry="read")
            if n==2796200:
                assert expect_success(reply)==payload
            else:
                assert reply["error"]["code"]=="EXPR_BUDGET"
        denied=c.program('bytes',[dict(id='x',let={'$sortBy':[[1]*512,'a'*16384]})],entry='read')
        assert denied['error']['code']=='EXPR_BUDGET',denied
        print('PASS static types, scope, nested op, split schema, exact integers, collection and sort key budgets')

def inspect_journal():
    import sqlite3
    project=ROOT/'project'
    backup,=project.glob('pre-v10-*.manduo')
    def read(path):
        return sqlite3.connect(path.as_uri()+'?mode=ro',uri=True)
    with read(backup) as old,read(project/'project.manduo') as db:
        assert old.execute('SELECT schema_version FROM project').fetchone()==(9,)
        assert db.execute('SELECT schema_version FROM project').fetchone()==(10,)
        assert db.execute('SELECT version FROM schema_version').fetchone()==(10,)
        assert db.execute('PRAGMA integrity_check').fetchone()==('ok',)
        assert db.execute('PRAGMA foreign_key_check').fetchall()==[]
        assert db.execute('SELECT * FROM asset_version').fetchall()==old.execute('SELECT * FROM asset_version').fetchall()
        assert db.execute('SELECT state FROM program_control WHERE id=?',('one',)).fetchone()==('settled',)
        assert db.execute('SELECT step,state FROM program_effect WHERE id=? ORDER BY rowid',('one',)).fetchall()==[('p','succeeded'),('c','succeeded')]
        assert db.execute("SELECT count(*) FROM program_control WHERE id IN ('bad','bad-ref','ro','read')").fetchone()==(0,)
        assert db.execute("SELECT count(*) FROM revision WHERE request_id='mcp-split'").fetchone()==(1,)
        print('PASS verified v9 backup, v10 indexes, asset history, check zero effects and one native split')

def mixed():
    with Client() as c:
        c.refresh()
        for op, args in [('sequence',dict(action='new')),('run_status',dict(runId='test',bind=True)),
                         ('plan_decisions',dict(decisionsDoc={},requestId='p')),
                         ('music_budget',dict(action='set_budget')),('package',dict(path='x'))]:
            got=c.program('ro',[dict(step('bad',op,**args),when=False)],entry='read')
            assert got['error']['code']=='READ_ONLY',got
        for op,args in [('sequence',dict(action='list')),('run_status',dict(runId='test')),
                        ('music_budget',dict(action='status')),('package',dict(checkOnly=True,path='x'))]:
            got=c.program('mixed',[step('s',op,**args)],entry='check')
            assert got['steps'][0]['effect']=='read',got
        denied=c.program('action',[dict(id='prior',let='new'),step('s','sequence',action={'$ref':'prior#'})],entry='read')
        assert denied['error']['code']=='DYNAMIC_SCOPE',denied
        denied=c.program('bad-action',[step('s','speech',action='commit')],entry='check')
        assert denied['error']['code']=='INVALID_ARGUMENTS',denied
        print('PASS mixed actions and conditional schemas')

def media():
    import time
    with Client(dirs=(ROOT,BASE/'httpM')) as c:
        c.refresh()
        def one(op,entry='run',**args):
            reply=c.program(str(uuid4()),[step('s',op,**args)],entry=entry)
            if reply.get('state')=='pending':
                assert args.get('async') and reply['output']['jobId']
                return reply['output']
            return expect_success(reply)
        before=c.invoke('find',limit=5)['nextCursor']
        project=ROOT/'media'
        assert one('create_project',path=str(project),projectId='mcp-p1',name='test',fpsNum=25,fpsDen=1,width=640,height=360)['revision']==0
        c.refresh()
        assert 'protocolError' in c.invoke('find',limit=5,cursor=before)
        source=BASE/'httpM/video.mp4'
        one('import_assets',items=[dict(assetVersionId='src',mediaPath=str(source),alias='camera')])
        plan=one('plan_decisions',requestId='plan',decisionsDoc=dict(decisions=[dict(decisionId='t',order=0,assetVersionId='src',sourceInPts=0,sourceOutPts=8,timeBase=dict(num=1,den=1))]))
        preview=one('preview_edit',planRef=plan['planRef'])
        assert one('commit_edit',previewRef=preview['previewRef'])['revision']==1
        raw=c.rpc('tools/call',name='manduo_read',arguments=dict(programVersion=1,catalogRev=c.rev,programId='inline',
            steps=[step('picture','review_program_frames',frames=[5],returnInline=True)],**{'return':{'$ref':'picture#'}}))
        assert raw['result']['content'][1]['type']=='image' and len(raw['result']['content'][1]['data'])>100
        assert 'data' not in json.loads(raw['result']['content'][0]['text'])['output']
        assert one('job_list',entry='read')['jobs']==[]
        seq='seq-1'
        a=one('export_job',sequenceId=seq,outputPath=str(ROOT/'cancel.mp4'),codec='h264',**{'async':True})
        one('job_cancel',jobId=a['jobId'])
        assert one('job_status',jobId=a['jobId'],entry='read',view='full')['status']=='cancelled'
        assert not (ROOT/'cancel.mp4').exists()
        b=one('export_job',sequenceId=seq,outputPath=str(ROOT/'out.mp4'),codec='h264',**{'async':True})
        assert a['jobId']!=b['jobId']
        for _ in range(600):
            current=one('job_status',jobId=b['jobId'],entry='read',view='full')
            if current['done']:break
            time.sleep(.1)
        assert current['status']=='completed',current
        assert one('verify_delivery',entry='read',filePath=str(ROOT/'out.mp4'),expectedFrames=200)['frames']==200
        print('PASS 200 real frames, media attachments, read leaves no job, async cancellation and delivery')

def concurrent():
    import sqlite3
    from concurrent.futures import ThreadPoolExecutor
    from threading import Barrier
    with Client(dirs=(ROOT,)) as a, Client(dirs=(ROOT,)) as b:
        assert opening(a,'admit-a')==opening(b,'admit-b')==1
        lock=Barrier(2)
        def apply(c):
            lock.wait(timeout=5)
            return c.program('simultaneous',[step('c','commit_edit',batch=batch())])
        with ThreadPoolExecutor(max_workers=2) as pool:
            results=list(pool.map(apply,[a,b]))
        assert sum(r['state']=='succeeded' for r in results)==1,results
        other=next(r for r in results if r['state']!='succeeded')
        assert other['error']['code'] in {'RESULT_EXPIRED','PROGRAM_UNKNOWN'},other
        readback(a,2)
        after=dict(batch(),expectedRevision=2,requestId='second',
            operations=[dict(op='splitClip',clipId='clip-m',atTimelineFrame=24,rightClipId='q')])
        ticket=expect_success(a.program('preview-second',[step('p','preview_edit',batch=after)]))['previewRef']
        copied=ROOT/'copy'
        saved=expect_success(a.program('copy',[step('s','save_as',path=str(copied))]))
        assert saved['originalUnchanged']
        expect_success(a.program('open-copy',[step('s','open_project',path=str(copied))]))
        a.refresh()
        denied=a.program('ticket-from-source',[step('s','commit_edit',previewRef=ticket)])
        assert denied['error']['nativeCode']=='preview_ref_invalid_or_expired',denied
        assert expect_success(a.program('simultaneous',[step('c','commit_edit',batch=after)]))['revision']==3
        readback(b,2)
    with sqlite3.connect((ROOT/'project/project.manduo').as_uri()+'?mode=ro',uri=True) as db:
        assert db.execute("SELECT count(*) FROM revision WHERE request_id='mcp-split'").fetchone()==(1,)
        assert db.execute("SELECT count(*) FROM program_effect WHERE id='simultaneous'").fetchone()==(1,)
    print('PASS two writers one effect, copy origin unchanged, identity and ticket isolated')

if __name__=='__main__':
    BASE=Path(sys.argv[3]).resolve()
    for fn in sys.argv[4:]:
        globals()[fn]()
