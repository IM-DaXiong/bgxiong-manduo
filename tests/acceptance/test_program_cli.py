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
bad_profile = cli('api', 'find', '--profile', 'invalid', status=2)
assert bad_profile['code'] == 'invalid_profile' and 'lite' in bad_profile['message'] and 'full' in bad_profile['message']
assert cli('api', '--help')['ok'] is True and cli('api', 'find', '--help')['ok'] is True
assert cli('api', 'nope', '--help', status=2)['code'] == 'unknown_entry'
help_dash = subprocess.run([str(EXE), 'api', '-h'], capture_output=True, text=True, encoding='utf8', timeout=30, env=ENV, cwd=EXE.parent)
assert help_dash.returncode == 0 and json.loads(help_dash.stdout)['ok'] is True

def catalog_ids(entry, extra):
    ids, cursor = set(), None
    while True:
        args = dict(extra)
        if cursor:
            args['cursor'] = cursor
        page = cli('api', entry, '--args', json.dumps(args))
        ids.update(row['operationId'] for row in page['operations'])
        cursor = page.get('nextCursor')
        if not cursor:
            return ids

ops = cli('api', 'find')['operations']
assert {row['operationId'] for row in ops} == catalog_ids('describe', {'view': 'schema'})
paged, cursor = [], None
while True:
    args = dict(limit=7)
    if cursor:
        args['cursor'] = cursor
    page = cli('api', 'find', '--args', json.dumps(args))
    paged.extend(row['operationId'] for row in page['operations'])
    cursor = page.get('nextCursor')
    if not cursor:
        break
assert paged == [row['operationId'] for row in ops] and len(paged) == len(set(paged))
host_rev = cli('api', 'describe', '--args', '{"view":"version"}')['catalogRev']
reads = cli('api', 'find', '--args', '{"effect":"read"}')['operations']
assert reads and all(row['effect'] == 'read' for row in reads)
assert {row['operationId'] for row in reads} == {row['operationId'] for row in ops if row['effect'] == 'read'}
python_rows, cursor = [], None
while True:
    args = dict(view='python', limit=20)
    if cursor:
        args['cursor'] = cursor
    page = cli('api', 'describe', '--args', json.dumps(args))
    python_rows.extend(page['operations'])
    cursor = page.get('nextCursor')
    if not cursor:
        break
hosts = cli('api', 'find', '--args', '{"target":"host"}')['operations']
assert {row['operationId'] for row in hosts} == {row['operationId'] for row in python_rows if 'host' in row['requiresTarget']}
examples = []
cursor = None
while True:
    args = dict(view='schema')
    if cursor:
        args['cursor'] = cursor
    page = cli('api', 'describe', '--args', json.dumps(args))
    examples.extend(row for row in page['operations'] if 'example' in row)
    cursor = page.get('nextCursor')
    if not cursor:
        break
assert {row['operationId'] for row in examples} == {
    'manduo_dump_sequence', 'manduo_transcribe_source', 'manduo_read_source_audio', 'manduo_read_source_frames'}
for row in examples:
    checked = cli('api', 'check', '--file', '-', payload=dict(
        programVersion=1, catalogRev=host_rev, programId='ex-'+row['operationId'],
        steps=[row['example']], **{'return': {'$ref': row['example']['id']+'#'}}))
    assert checked['state'] == 'checked', (row['operationId'], checked)
connection = program('check-host', [step('s', 'connection_status')], 's#')
status = cli('api', 'read', '--project', '-', '--file', '-', payload=connection)['output']
assert status['serverId'] == 'bgxiong-manduo' and status['transport'] == 'cli' and status['binding']['kind'] == 'host'
missing = program('need-project', [step('s', 'project_status')], 's#')
failed = cli('api', 'read', '--file', '-', payload=missing, status=3)
assert failed['error']['code'] == 'PROJECT_REQUIRED' and failed['error']['message']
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
summary = cli('api', 'read', *opts, '--file', '-', payload=program('summary', [step('s', 'dump_sequence', sequenceId='seq-1', summaryOnly=True)], 's#/sequence', *opts))['output']
clip = summary['videoTracks'][0]['clips'][0]
assert 'start' not in clip and 'end' not in clip and clip['timeline']['end'] == clip['timeline']['begin'] + 48
ranged = cli('api', 'read', *opts, '--file', '-', payload=program('range', [step('s', 'dump_sequence', sequenceId='seq-1', range={'beginFrame': 40, 'endFrame': 56})], 's#/sequence', *opts))['output']
assert ranged['range'] == {'beginFrame': 40, 'endFrame': 56}
assert [c['visible'] for c in ranged['videoTracks'][0]['clips']] == [{'begin': 40, 'end': 48}, {'begin': 48, 'end': 56}]
assert all(len(c['sourceSeconds']) == 2 and c['sourceSeconds'][1] >= c['sourceSeconds'][0] for c in ranged['videoTracks'][0]['clips'])
tracked = cli('api', 'read', *opts, '--file', '-', payload=program('range-v1', [step('s', 'dump_sequence', sequenceId='seq-1', range={'beginFrame': 40, 'endFrame': 56}, trackIds=['V1'])], 's#/sequence', *opts))['output']
assert [t['trackId'] for t in tracked['videoTracks']] == ['V1'] and tracked['audioTracks'] == []
bound = cli('api', 'describe', *opts, '--args', '{"view":"version"}')
assert bound['catalogRev'] != host_rev
stale = dict(programVersion=1, catalogRev=host_rev, programId='stale', steps=[step('s', 'project_status')], **{'return': {'$ref': 's#'}})
expired = cli('api', 'read', *opts, '--file', '-', payload=stale, status=2)
assert expired['code'] == 'STALE_CATALOG' and expired['catalogRev'] == bound['catalogRev'] and expired['message']
fresh = dict(stale, catalogRev=bound['catalogRev'], programId='fresh')
assert cli('api', 'read', *opts, '--file', '-', payload=fresh)['output']['revision'] == 2
bad_range = cli('api', 'read', *opts, '--file', '-', payload=program('bad-range', [step('s', 'dump_sequence', sequenceId='seq-1', range={'beginFrame': 10, 'endFrame': 10})], 's#', *opts), status=3)
assert bad_range['error']['nativeCode'] == 'invalid_range'
assert cli('api', 'run', *opts, '--file', '-', payload=split, status=3)['error']['code'] == 'RESULT_EXPIRED'
assert cli('commit', PROJECT, '-', payload=rows[1]['batch'])['revision'] == 2
assert cli('open', PROJECT)['revision'] == 2
assert ranges(cli('dump-sequence', PROJECT)['sequence']) == [(0, 48), (48, 96)]
print('PASS CLI check without opening project, read rejection, preview → commit → 48+48, restart and replay')
rev = cli('status', PROJECT)['revision']
adjacent = cli('api', 'read', *opts, '--file', '-', payload=program('adj', [step('s', 'dump_sequence', sequenceId='seq-1', range={'beginFrame': 0, 'endFrame': 48})], 's#/sequence', *opts))['output']
assert [c['clipId'] for c in adjacent['videoTracks'][0]['clips']] == ['clip-m']
empty = cli('api', 'read', *opts, '--file', '-', payload=program('empty', [step('s', 'dump_sequence', sequenceId='seq-1', range={'beginFrame': 96, 'endFrame': 100})], 's#/sequence', *opts))['output']
assert empty['videoTracks'][0]['clips'] == [] and empty['captions'] == [] and empty['markers'] == [] and empty['notes'] == []
marks = cli('commit', PROJECT, '-', payload=dict(projectId='mcp-p1', sequenceId='seq-1', expectedRevision=rev, requestId='range-marks',
    operations=[dict(op='setMarker', frame=50, name='hit', id='m-50'),
                dict(op='setCaptions', cues=[dict(begin=48, end=54, text='range cue', binding='timeline', id='cue-range')])]))
rev = marks['revision']
speed = cli('commit', PROJECT, '-', payload=dict(projectId='mcp-p1', sequenceId='seq-1', expectedRevision=rev, requestId='range-speed',
    operations=[dict(op='setSpeedCurve', clipId='clip-m', durationMode='keep',
                     speed=dict(durationMode='keep', preservePitch=False,
                                keys=[dict(source=0.0, speed=0.5, preset='linear', lastPreset='linear')]))]))
rev = speed['revision']
hold = cli('commit', PROJECT, '-', payload=dict(projectId='mcp-p1', sequenceId='seq-1', expectedRevision=rev, requestId='range-hold',
    operations=[dict(op='setSpeedCurve', clipId='clip-m-b', durationMode='keep',
                     speed=dict(durationMode='keep', preservePitch=False,
                                keys=[dict(source=48.0, speed=1.0, preset='linear'),
                                      dict(source=58.0, speed=0.0, preset='linear', holdFrames=8),
                                      dict(source=96.0, speed=1.0, preset='linear')]))]))
rev = hold['revision']
off = cli('commit', PROJECT, '-', payload=dict(projectId='mcp-p1', sequenceId='seq-1', expectedRevision=rev, requestId='range-off',
    operations=[dict(op='setClipMembership', clipId='clip-m-b', enabled=False, pictureOnly=False)]))
rev = off['revision']
import sqlite3
with sqlite3.connect(PROJECT/'project.manduo') as db:
    db.execute('CREATE TABLE IF NOT EXISTS sequence_notes (sequence_id TEXT PRIMARY KEY, notes TEXT NOT NULL)')
    db.execute('INSERT OR REPLACE INTO sequence_notes(sequence_id, notes) VALUES(?, ?)',
               ('seq-1', json.dumps([dict(id='n-range', begin=40, end=56, text='note in range')], ensure_ascii=False)))
    db.commit()
covered = cli('api', 'read', *opts, '--file', '-', payload=program('cover', [step('s', 'dump_sequence', sequenceId='seq-1', range={'beginFrame': 40, 'endFrame': 56})], 's#/sequence', *opts))['output']
clips = {c['clipId']: c for c in covered['videoTracks'][0]['clips']}
assert clips['clip-m']['hasSpeedCurve'] is True and clips['clip-m']['visible'] == {'begin': 40, 'end': 48}
assert clips['clip-m-b']['enabled'] is False and clips['clip-m-b']['hasSpeedCurve'] is True
held = cli('api', 'read', *opts, '--file', '-', payload=program('hold', [step('s', 'dump_sequence', sequenceId='seq-1', range={'beginFrame': 58, 'endFrame': 62})], 's#/sequence', *opts))['output']
assert held['videoTracks'][0]['clips'][0]['sourceSeconds'][0] == held['videoTracks'][0]['clips'][0]['sourceSeconds'][1]
assert any(c['text'] == 'range cue' for c in covered['captions'])
assert any(m['id'] == 'm-50' for m in covered['markers'])
assert any(n['id'] == 'n-range' for n in covered['notes'])
print('PASS CLI range covers adjacent, empty, speed, freeze, disabled, captions, markers and notes')
if len(ops) == 88:
    path = ROOT/'short.mp4'
    export = program('export', [step('e', 'export_job', sequenceId='seq-1', outputPath=str(path),
                                     codec='h264', **{'async': True})], 'e#', *opts)
    err = cli('api', 'run', *opts, '--file', '-', payload=export, status=3)
    assert err['error']['code'] == 'ASYNC_OWNER_REQUIRED' and not path.exists()
    err = cli('export-job', PROJECT, '-', payload=export['steps'][0]['args'], status=3)
    assert err['code'] == 'ASYNC_OWNER_REQUIRED' and not path.exists()
    print('PASS CLI and dedicated shortcut reject async export before dispatch')
