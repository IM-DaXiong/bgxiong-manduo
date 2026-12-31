"""Two independent on-wire clients for the frozen original and the candidate."""
import json
import os
from pathlib import Path
import subprocess
import time
from uuid import uuid4


def step(label, operation, **args):
    return dict(id=label, op='manduo_'+operation, args=args)


def ref(label):
    return {'$ref': label+'#'}


class Pair:
    def __init__(self, binary, new, source, out, warm):
        self.binary, self.new, self.source, self.root = binary, new, source, out
        self.root.mkdir(parents=True, exist_ok=False)
        self.project = out/'project'
        self.env = dict(os.environ, MANDUO_TEST_ROOT=str(out), APPDATA=str(out), LOCALAPPDATA=str(out),
                        BGXIONG_DISABLE_RUNTIME_REGISTRY='1', BGXIONG_RUNTIME_REGISTRY=str(out/'registry.json'),
                        QT_QPA_PLATFORM='offscreen', QT_QUICK_BACKEND='software', QT_LOGGING_TO_CONSOLE='1')
        self.log = (out/'steps.jsonl').open('w', encoding='utf8')
        self.service = (out/'service.log').open('wb')
        self.p = None
        self.count = self.ops = self.req = 0
        self.warm = warm
        self.results = []
        self.timing = []

    def close(self):
        if self.p:
            self.p.stdin.close()
            assert self.p.wait(timeout=10) == 0
            self.p = None

    def start(self):
        start = time.perf_counter()
        self.p = subprocess.Popen([self.binary/'manduo-mcp.exe','--profile','full'], cwd=self.binary,
                                  env=self.env, stdin=-1, stdout=-1, stderr=self.service,
                                  text=True,encoding='utf8')
        init = self.rpc('initialize', protocolVersion='2025-06-18',capabilities={},
                        clientInfo=dict(name='paired',version='1'))
        assert init['serverInfo']['name'] == 'bgxiong-manduo'
        self.p.stdin.write('{"jsonrpc":"2.0","method":"notifications/initialized"}\n')
        directory = self.rpc('tools/list')
        assert len(directory['tools']) == (5 if self.new else 88)
        self.timing.append(('handshake', (time.perf_counter()-start)*1000))

    def begin(self, case):
        if self.p is None and self.warm:
            self.start()
            assert self.call('connection_status',None)['serverId']=='bgxiong-manduo'
        self.count = self.ops = 0
        self.timing.clear()
        self.case = case
        self.started = time.perf_counter()
        if self.p is None:
            self.start()

    def end(self):
        row = dict(case=self.case, version='candidate' if self.new else 'original',
                   warm=self.warm, ms=round((time.perf_counter()-self.started)*1000,2),
                   calls=self.count, native=self.ops,
                   handshakeMs=round(sum(ms for op,ms in self.timing if op=='handshake'),2),
                   operationMs=round(sum(ms for op,ms in self.timing if op!='handshake'),2))
        with (self.root/'timing.jsonl').open('a', encoding='utf8') as f:
            f.write(json.dumps(dict(case=self.case, events=self.timing))+'\n')
        self.results.append(row)
        print('PASS', self.root.name, row, flush=True)
        with (self.root.parent/'results.jsonl').open('a', encoding='utf8') as f:
            f.write(json.dumps(row)+'\n')

    def rpc(self, method, **params):
        self.req += 1
        q = dict(jsonrpc='2.0',id=self.req,method=method,params=params)
        self.p.stdin.write(json.dumps(q)+'\n')
        self.p.stdin.flush()
        line = self.p.stdout.readline()
        assert line, (self.p.poll(),self.root)
        reply = json.loads(line)
        self.log.write(json.dumps([q,reply],ensure_ascii=False)+'\n')
        self.log.flush()
        assert reply.get('id') == self.req and 'result' in reply, str(reply)[:500]
        if self.new and method in ('initialize','tools/call'):
            meta=reply['result']['_meta']
            assert meta['programVersion']==1
            self.rev=meta['nextCatalogRev']
            self.rules=meta['rulesRev']
        return reply['result']

    def invoke(self, name, /, **args):
        self.count += 1
        start=time.perf_counter()
        result = self.rpc('tools/call',name='manduo_'+name,arguments=args)
        label = ','.join(s.get('op','let').removeprefix('manduo_') for s in args['steps']) if self.new and 'steps' in args else name
        self.timing.append((label,(time.perf_counter()-start)*1000))
        return json.loads(result['content'][0]['text'])

    def run(self, steps, output, entry='run', program_id=None):
        self.ops += sum("op" in s for s in steps)
        return self.invoke(entry,programVersion=1,programId=program_id or uuid4().hex,catalogRev=self.rev,
                           rulesRev=self.rules,steps=steps,**{'return':output})

    def program(self, steps, output):
        reply = self.run(steps, output)
        assert reply['state']=='succeeded',str(reply)[:580]
        return reply['output']

    def call(self, op, expected=True, /, **kwargs):
        if self.new:
            got = self.run([step('s',op,**kwargs)],ref('s'))
            if got['state'] in ('succeeded','pending'):
                data = got['output']
            else:
                assert expected is not True and 'native' in got.get('error',{}),str(got)[:640]
                data = got['error']['native']
        else:
            self.ops += 1
            data = self.invoke(op,**kwargs)
        if expected is not None:
            assert data.get('ok') == expected, (op,str(data)[:480])
        return data

    def create(self, fps=25, defer_import=False):
        self.call('create_project',path=str(self.project),projectId='mcp-p1',name='CP31',
                  fpsNum=fps,fpsDen=1,width=640,height=360)
        source = self.source/('clip.mp4' if fps==24 else 'httpM/video.mp4')
        args=dict(assetVersionId='camera',alias='camera',mediaPath=str(source))
        if defer_import:
            return step('import','import_asset',**args)
        self.call('import_asset',**args)

    def reopen(self):
        self.close()
        self.start()
        return self.call('open_project',path=str(self.project))['revision']

    def dump(self):
        return self.call('dump_sequence',sequenceId='seq-1')['sequence']

    def apply(self, name, rev, *ops, **kw):
        request = batch(name,rev,*ops,**kw)
        if self.new:
            result = self.program([step('p','preview_edit',batch=request),step('s','project_status'),
                                   step('c','commit_edit',previewRef={'$ref':'p#/previewRef'})],
                                  dict(p=ref('p'),s=ref('s'),c=ref('c')))
            preview,status,commit = result['p'],result['s'],result['c']
        else:
            preview = self.call('preview_edit',batch=request)
            status = self.call('project_status')
            commit = self.call('commit_edit',previewRef=preview['previewRef'])
        assert preview['revision'] == status['revision'] == rev and commit['revision'] == rev+1
        return commit


def batch(name, rev, *ops, **kw):
    return dict(projectId='mcp-p1',sequenceId='seq-1',requestId=name,expectedRevision=rev,operations=ops,**kw)


def clip(key, begin, end, start, fps=25):
    tb = dict(num=1,den=fps)
    return dict(op='insertClip',trackId='V1',clipId=key,assetVersionId='camera',timeline=dict(begin=begin,end=end),
                sourceStart=dict(pts=start,timeBase=tb),sourceEnd=dict(pts=start+end-begin,timeBase=tb))


def tracks(seq, track):
    return [c for t in seq['videoTracks']+seq['audioTracks'] if t['trackId']==track for c in t['clips']]
