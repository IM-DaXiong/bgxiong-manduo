"""Test transport for a real authorized program session. No legacy business calls."""
from pathlib import Path
import json
import os
import subprocess
import threading
from uuid import uuid4

from test_external_agent_creative_e2e import post_rpc

class Agent:
    def __init__(self,exe,root,footage,profile='lite'):
        root.mkdir(parents=True,exist_ok=True)
        self.log=(root/'program-http.jsonl').open('a',encoding='utf8')
        self.lock=threading.Lock()
        self.proc=subprocess.Popen([exe,'--parent-stdio','--http','--port','0','--profile',profile,
            '--allow-dir',footage,'--allow-dir',root],stdin=-1,stdout=-1,encoding='utf8',cwd=exe.parent,
            env=dict(os.environ,APPDATA=str(root),LOCALAPPDATA=str(root),BGXIONG_RUNTIME_REGISTRY=str(root/'registry.json')))
        banner=json.loads(self.proc.stdout.readline())
        self.url,self.token=banner['endpoint'],banner['bearerToken']
        post_rpc(self.url,self.token,'initialize',dict(protocolVersion='2025-06-18',capabilities={}),1)
        listing=post_rpc(self.url,self.token,'tools/list',{},2)['result']
        assert [op['name'] for op in listing['tools']]==['manduo_'+k for k in ('find','describe','check','read','run')]
        self.refresh()

    def refresh(self):
        current=self.entry('describe',{'view':'version'})
        self.rev,self.rules=current['catalogRev'],current['rulesRev']
        self.ids={item['operationId'] for item in self.entry('find',{})['operations']}

    def entry(self,key,payload):
        params=dict(name='manduo_'+key,arguments=payload)
        r=post_rpc(self.url,self.token,'tools/call',params,str(uuid4()))
        with self.lock:
            print(json.dumps([params,r],ensure_ascii=False),file=self.log,flush=True)
        assert 'result' in r,str(r)[:300]
        return json.loads(r['result']['content'][0]['text'])

    def execute(self,key,steps):
        return self.entry(key,dict(programVersion=1,programId=str(uuid4()),catalogRev=self.rev,rulesRev=self.rules,
            steps=steps,**{'return':{'$ref':steps[-1]['id']+'#'}}))

    def __call__(self,op,/,read=False,expect=True,**args):
        name='manduo_'+op
        assert name in self.ids
        result=self.execute('read' if read else 'run',[dict(id='s',op=name,args=args)])
        if not expect:
            assert result['state']=='failed',result
            return result['error']['native']
        assert result['state'] in ('succeeded','pending'),str(result)[:600]
        if op in {'create_project','open_project','run_start','run_finish','import_directory'}:
            self.refresh()
        return result['output']

    def close(self):
        self.proc.stdin.close()
        try:
            assert self.proc.wait(timeout=15)==0
        finally:
            self.log.close()
