"""Acceptance-side clients. Only the five program entries are ever dispatched."""
from __future__ import annotations
import json
import subprocess
import threading
import uuid

ENTRIES = ['manduo_'+k for k in ('find','describe','check','read','run')]


def instruction(number, op, args):
    return {'id':number,'op':op,'args':args}


def literal(value):
    if isinstance(value,dict):
        if any(k.startswith('$') for k in value):
            return {'$literal':value}
        return {k:literal(v) for k,v in value.items()}
    if isinstance(value,list):
        return [literal(v) for v in value]
    return value


def program(version,op,args):
    assert op.startswith('manduo_') and op not in ENTRIES, op
    return dict(programVersion=1,programId=uuid.uuid4().hex,
                catalogRev=version['catalogRev'],rulesRev=version['rulesRev'],
                steps=[dict(id='s',op=op,args=literal(args))],**{'return':{'$ref':'s#'}})


def content(reply):
    assert 'error' not in reply, reply
    return reply.get('result',reply)['content']


def body(reply):
    return json.loads(content(reply)[0]['text'])


def output(sc):
    if sc['state'] in ('succeeded','pending'):
        return sc['output']
    assert sc['state'] in ('failed','unknown','cancelled'), sc
    err=sc['error']
    if 'native' in err:
        return err['native']
    return dict(ok=False,code=err['code'],error=err)


def native(reply):
    return output(body(reply))


def dispatch(send,op,args):
    version=body(send('tools/call',dict(name='manduo_describe',arguments={'view':'version'})))
    return send('tools/call',dict(name='manduo_run',arguments=program(version,op,args)))


def operations(send):
    listing=send('tools/list',{})
    assert [t['name'] for t in listing.get('result',listing)['tools']]==ENTRIES
    params={'view':'schema'}
    rows=[]
    while True:
        page=body(send('tools/call',dict(name='manduo_describe',arguments=params)))
        rows.extend(page['operations'])
        if not page.get('nextCursor'):
            return rows
        params['cursor']=page['nextCursor']


def dialog(exe,messages,*,cwd=None,env=None,timeout=60,options=()):
    """Resolve the next session revision after each actual server acknowledgement."""
    proc=subprocess.Popen([str(exe),*options],stdin=-1,stdout=-1,text=True,encoding='utf8',cwd=cwd,env=env)
    timer=threading.Timer(timeout,proc.kill)
    timer.start()
    replies=[]
    version=None
    try:
        for msg in messages:
            if 'op' in msg:
                msg=dict(id=msg['id'],method='tools/call',params=dict(name='manduo_run',
                         arguments=program(version,msg['op'],msg['args'])))
            proc.stdin.write(json.dumps(dict(jsonrpc='2.0',**msg))+'\n')
            proc.stdin.flush()
            if 'id' not in msg:
                continue
            response=json.loads(proc.stdout.readline())
            assert response['id']==msg['id']
            meta=response.get('result',{}).get('_meta')
            if meta:
                assert meta['programVersion']==1
                version=dict(catalogRev=meta['nextCatalogRev'],rulesRev=meta['rulesRev'])
            replies.append(response)
    finally:
        timer.cancel()
        proc.stdin.close()
        assert proc.wait(timeout=10)==0
    return replies



def cli_argv(cli,project,*,env=None,timeout=30):
    command=[str(cli),'api','describe','--project',str(project)]
    proc=subprocess.run([*command,'--args','{"view":"version"}'],capture_output=True,
                         env=env,timeout=timeout,check=True)
    command[2]='run'
    return [*command,'--file','-'],json.loads(proc.stdout)


def cli_program(cli,project,steps,output,*,env=None):
    command,version=cli_argv(cli,project,env=env)
    request=dict(programVersion=1,programId=uuid.uuid4().hex,
                 catalogRev=version['catalogRev'],rulesRev=version['rulesRev'],
                 steps=steps,**{'return':output})
    return command,json.dumps(request).encode()


def cli_many(cli,project,steps,projection,*,env=None,timeout=120,ok=True,media=None):
    command,data=cli_program(cli,project,steps,projection,env=env)
    r=subprocess.run(command,input=data,capture_output=True,env=env,timeout=timeout)
    assert ok is None or (r.returncode==0)==ok, (r.returncode,r.stdout[:600],r.stderr[:300])
    envelope=json.loads(r.stdout)
    if media is not None:
        media.extend(envelope.get("content",[]))
    return output(envelope)


def cli(cli,op,project,data,*,env=None,ok=True,timeout=120):
    step=instruction('s',op,literal(data))
    return cli_many(cli,project,[step],{'$ref':'s#'},env=env,ok=ok,timeout=timeout)


def sequence(items):
    steps=[instruction('s'+str(k),item['name'],item['arguments']) for k,item in enumerate(items)]
    return steps,[{'$ref':step['id']+'#'} for step in steps]
