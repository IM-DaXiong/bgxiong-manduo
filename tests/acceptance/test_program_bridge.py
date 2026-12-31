"""Read-only Manduo → Creator smoke test. Reuse the running development host."""
import json
import os
from pathlib import Path
import subprocess
import sys

EXE, BGX, DATA, PROJECT, OUT = (Path(s).resolve() for s in sys.argv[1:6])
MODE = sys.argv[6]
assert MODE in ('offline','incompatible','live')
OUT.mkdir(parents=True, exist_ok=False)
ENV = dict(os.environ, BGXIONG_CREATOR_CLI=str(BGX), BGXIONG_CREATOR_DATA_ROOT=str(DATA),
           BGXIONG_CREATOR_READ_ONLY='1', BGXIONG_DISABLE_RUNTIME_REGISTRY='1',
           LOCALAPPDATA=str(OUT), APPDATA=str(OUT))


def call(cmd, action, **params):
    args = dict(action=action, **params)
    r = subprocess.run([EXE, cmd, PROJECT, '-'], cwd=EXE.parent, env=ENV, input=json.dumps(args),
                       text=True, encoding='utf8', capture_output=True, timeout=75)
    assert r.returncode in (0,2,3), (cmd, action, r.returncode)
    reply = json.loads(r.stdout)
    # Retain only identity and status fields. Never save raw model/account information.
    with (OUT/'checks.jsonl').open('a',encoding='utf8') as f:
        keys = ('ok','code','readOnly','hostConnected','actions','expectedRevision','timelineChanged')
        f.write(json.dumps([cmd, action, r.returncode, {k:reply[k] for k in keys if k in reply}])+'\n')
    return reply


caps = call('motion','capabilities')
assert caps['readOnly'] and 'motion.project.save' not in caps['actions']
assert call('motion','motion.project.save')['code'] == 'motion_read_only'
speech = call('speech','models')
if MODE == 'live':
    assert caps['hostConnected'] and 'motion.project.get' in caps['actions']
    assert speech['ok'] and 'data' in speech
    rules = call('speech','rules')
    assert rules['ok'] and rules['data']['programVersion'] == 1
    projects = call('motion','motion.project.list',projectId=caps['projectId'],
                    sequenceId=caps['sequenceId'],expectedRevision=caps['expectedRevision'])
    assert projects['ok'] and 'data' in projects
else:
    assert not caps['hostConnected'] and not caps['actions'] and not speech['ok']
    reason = 'host_unbound' if MODE == 'offline' else 'host_invalid_reply'
    assert caps['code'] == 'motion_'+reason and speech['code'] == 'speech_'+reason
print('PASS read-only Creator bridge', MODE)
