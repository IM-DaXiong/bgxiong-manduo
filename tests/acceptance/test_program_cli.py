"""Run against a development build and private, empty test directory."""
from pathlib import Path
import json
import os
import subprocess
import sys

EXE, ROOT, BASE = (Path(a).resolve() for a in sys.argv[1:4])
ROOT.mkdir(parents=True, exist_ok=False)
PROJECT = ROOT/'工程'
ENV = dict(os.environ, LOCALAPPDATA=str(ROOT), APPDATA=str(ROOT),
           BGXIONG_RUNTIME_REGISTRY=str(ROOT/'registry.json'))
LOG = (ROOT/'commands.jsonl').open('w', encoding='utf8')


def cli(*args, payload=None, status=0):
    argv = [str(EXE), *map(str, args)]
    stdin = json.dumps(payload) if payload is not None else ''
    result = subprocess.run(argv, input=stdin, capture_output=True, text=True,
                            encoding='utf8', timeout=30, env=ENV, cwd=EXE.parent)
    LOG.write(json.dumps([argv, stdin, result.stdout, result.stderr, result.returncode])+'\n')
    LOG.flush()
    assert result.returncode == status, (args, result.returncode, result.stdout[:900], result.stderr[:400])
    return json.loads(result.stdout)


def step(step_id, op, **args):
    return dict(id=step_id, op='manduo_'+op, args=args)


def program(pid, steps, output, *options):
    version = cli('api', 'describe', '--args', '{"view":"version"}', *options)
    return dict(programVersion=1, catalogRev=version['catalogRev'], programId=pid, steps=steps,
                **{'return': {'$ref': output}})


def ranges(seq):
    return [(c['timeline']['begin'], c['timeline']['end'])
            for t in seq['videoTracks'] for c in t['clips']]


for name in ['tools', 'call', 'batch']:
    assert cli(name, '-', status=1)['code'] == 'unknown_command'
assert cli('api', 'find', '--args', '{}', '--file', '-', status=2)['code'] == 'conflicting_inputs'
assert cli('api', 'find', '--args', '{"query":"a","query":"b"}', status=2)['ok'] is False
assert cli('api', 'find', '--profile', 'invalid', status=2)['ok'] is False
ops = cli('api', 'find')['operations']
assert len(ops) in (46, 88)
connection = program('check-host', [step('s', 'connection_status')], 's#')
assert cli('api', 'read', '--project', '-', '--file', '-', payload=connection)['output']['serverId'] == 'bgxiong-manduo'
print('PASS CLI', len(ops), 'operations, old commands rejected, duplicate keys and flags rejected, host read')
opts = ['--project', PROJECT]
rows = [json.loads(row)[0]['params']['arguments'] for row in
        (BASE/'case13/steps.jsonl').read_text(encoding='utf8').splitlines()[3:5]]
split = program('edit', [
    step('p', 'preview_edit', batch=rows[1]['batch']),
    step('c', 'commit_edit', previewRef={'$ref': 'p#/previewRef'}),
    step('d', 'dump_sequence', sequenceId='seq-1')
], 'd#/sequence', *opts)
request = ROOT/'split.json'
request.write_text(json.dumps(split), encoding='utf8')
assert cli('api', 'check', *opts, '--file', request)['state'] == 'checked'
assert not PROJECT.exists()
cli('create', PROJECT, 'mcp-p1', '测试', 24, 1, 640, 360)
cli('import-asset', PROJECT, 'av-1', 'clip', BASE/'clip.mp4')
assert cli('commit', PROJECT, '-', payload=rows[0]['batch'])['revision'] == 1
assert ranges(cli('dump-sequence', PROJECT)['sequence']) == [(0, 96)]
assert cli('api', 'read', *opts, '--file', request, status=3)['state'] == 'failed'
assert cli('status', PROJECT)['revision'] == 1
done = cli('api', 'run', *opts, '--file', request)
assert done['state'] == 'succeeded' and ranges(done['output']) == [(0, 48), (48, 96)]
assert cli('api', 'run', *opts, '--file', '-', payload=split, status=3)['error']['code'] == 'RESULT_EXPIRED'
assert cli('commit', PROJECT, '-', payload=rows[1]['batch'])['revision'] == 2
assert cli('open', PROJECT)['revision'] == 2
assert ranges(cli('dump-sequence', PROJECT)['sequence']) == [(0, 48), (48, 96)]
print('PASS CLI check without opening project, read rejection, preview → commit → 48+48, restart and replay')
if len(ops) == 88:
    path = ROOT/'short.mp4'
    export = program('export', [step('e', 'export_job', sequenceId='seq-1', outputPath=str(path),
                                     codec='h264', **{'async': True})], 'e#', *opts)
    err = cli('api', 'run', *opts, '--file', '-', payload=export, status=3)
    assert err['error']['code'] == 'ASYNC_OWNER_REQUIRED' and not path.exists()
    err = cli('export-job', PROJECT, '-', payload=export['steps'][0]['args'], status=3)
    assert err['code'] == 'ASYNC_OWNER_REQUIRED' and not path.exists()
    print('PASS CLI and dedicated shortcut reject async export before dispatch')
