"""CP31 deterministic pair tests. No model or product account is used.

Run the compact 13 and 15 examples against independent MCP binaries:
  python tests/acceptance/test_program_pairs.py OLD_DIR NEW_DIR S00_DIR NEW_OUT 13,15 cold,warm 1 3 --compact

Each directory must be fresh for a given case and iteration. Inspect steps.jsonl
in NEW_OUT/*-new for the exact programs and replies. Omit --compact for the
original calling pattern. The frozen --compose comparison remains unchanged.
"""
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time

from program_pairs import Pair, batch, clip, step, tracks, ref


def case11(c):
    if os.name == 'nt':
        running = subprocess.check_output(['tasklist','/FI','IMAGENAME eq manduo-app.exe','/FO','CSV','/NH'])
        assert b'manduo-app.exe' not in running.lower(), 'editor already running'
    folder = c.root/'footage'
    shutil.copytree(next(c.source.glob('moreM/case11/import-live-*/跨页')),folder)
    def hashes():
        return {f.name:hashlib.sha256(f.read_bytes()).hexdigest() for f in folder.iterdir()}
    before = hashes()
    assert len(before)==69
    with (c.root/'editor.log').open('wb') as log:
        app = subprocess.Popen([c.binary/'manduo-app.exe','--record-live-test'],cwd=c.binary,
                               env=c.env,stdout=log,stderr=subprocess.STDOUT)
        def current():
            assert app.poll() is None, app.returncode
            return next((w for w in c.call('list_workspaces')['workspaces'] if w['pid']==app.pid), None)
        def wait(predicate):
            deadline=time.monotonic()+75
            while time.monotonic()<deadline:
                row=current()
                if row and predicate(row):
                    return row
                time.sleep(.3)
            raise TimeoutError(str(row)[:400])
        try:
            c.begin(11)
            original=wait(lambda _:True)
            target=dict(workspaceId=original['workspaceId'])
            assert c.call('connection_status',None)['serverId']=='bgxiong-manduo'
            assert not current()['preparing']
            first=c.call('begin_editing',**target)
            assert current()['preparing']
            c.call('begin_editing',False,**target,importId='wrong',cancel=True)
            assert current()['preparing']
            c.call('begin_editing',**target,importId=first['importId'],cancel=True)
            assert not current()['preparing']
            lease=c.call('begin_editing',**target)
            assert lease['importId']!=first['importId']
            args=dict(**target,importId=lease['importId'])
            result=c.call('import_directory',**args,directory=str(folder))
            assert result['importId']==lease['importId'] and result['workspaceId']==target['workspaceId']
            summary=result['importSummary']
            assert summary['registered']==68 and summary['skipped']==1 and summary['discovered']==69
            assert c.call('import_status',**args)['importSummary']==summary
            replay=c.call('import_directory',**args,directory=str(folder))
            assert replay['path']==result['path'] and replay['projectId']==result['projectId']
            loaded=wait(lambda w:w['poolCompleted']==68)
            assert loaded['workspaceId']==target['workspaceId'] and not loaded['preparing']
            assert hashes()==before
            c.end()
        finally:
            c.close()
            if app.poll() is None:
                app.terminate()
            app.wait(timeout=10)


def composed_edit(key,request):
    return [step(key+'p','preview_edit',batch=request),
            step(key+'s','project_status'),
            step(key+'c','commit_edit',previewRef={'$ref':key+'p#/previewRef'})]


def checked_program(c,steps,expected,outputs):
    # Project only information used for assertions. Check the preview and
    # intermediate project revisions for every edit, including in one request.
    revisions={key:[{'$ref':key+suffix+'#/revision'} for suffix in 'psc'] for key in expected}
    answer=c.program(steps,dict(revisions=revisions,**outputs))
    for key,n in expected.items():
        assert answer['revisions'][key]==[n,n,n+1]
    return answer


def case12(c,compose=False):
    c.begin(12)
    staged=c.new and compose
    imported=c.create(defer_import=staged)
    cursor = 0
    ops=[]
    for i in range(100):
        src = (i*37+11)%100
        length = 2+src%3
        # The fixture has 375 source frames. All selected ranges stay inside it.
        ops.append(clip('seg-'+str(src),cursor,cursor+length,src*3))
        cursor+=length
    if staged:
        checked_program(c,[imported,*composed_edit('order',batch('order',0,*ops))],{'order':0},{})
    else:
        c.apply('order',0,*ops)
    assert c.reopen()==1
    seq=c.dump()
    videos,audio=tracks(seq,'V1'),tracks(seq,'A1')
    assert len(videos)==len(audio)==100
    for v,a,o in zip(videos,audio,ops):
        assert v['clipId']==o['clipId'] and v['linkGroupId']==a['linkGroupId']
        for key in ['timeline','sourceStart','sourceEnd','assetVersionId']:
            assert v[key]==a[key]==o[key]
        assert v['sourceEnd']['pts']<=375
    c.end()
    c.begin(14)
    if c.new:
        selected={'$filter':[{'$ref':'d#/sequence/videoTracks/0/clips'},
                  {'$lt':[{'$sub':[{'$item':'/timeline/end'},{'$item':'/timeline/begin'}]},3]}]}
    if staged:
        transform={k:{'$item':'/transform/'+k} for k in videos[0]['transform']}
        transform['brightness']=.1
        request=batch('short',1)
        request['operations']={'$map':[{'$ref':'short#'},
                               dict(op='setTransform',clipId={'$item':'/clipId'},transform=transform)]}
        steps=[step('d','dump_sequence',sequenceId='seq-1'),dict(id='short',let=selected),
               *composed_edit('adjust',request),step('after','dump_sequence',sequenceId='seq-1')]
        result=checked_program(c,steps,dict(adjust=1),dict(
            ids={'$map':[{'$ref':'short#'},{'$item':'/clipId'}]},after={'$ref':'after#/sequence'}))
        assert len(result['ids'])==34
        assert result['ids']==[v['clipId'] for v in videos if v['timeline']['end']-v['timeline']['begin']<3]
        after=result['after']
    else:
        if c.new:
            short=c.program([step('d','dump_sequence',sequenceId='seq-1')],selected)
        else:
            short=[v for v in tracks(c.dump(),'V1') if v['timeline']['end']-v['timeline']['begin']<3]
        assert len(short)==34
        c.apply('short',1,*[dict(op='setTransform',clipId=v['clipId'],transform=dict(v['transform'],brightness=.1)) for v in short])
        after=c.dump()
    assert tracks(after,'A1')==audio
    assert len(tracks(after,'V1'))==100
    for v,a in zip(videos,tracks(after,'V1')):
        if v['timeline']['end']-v['timeline']['begin']<3:
            v['transform']['brightness']=.1
        assert v==a
    c.end()


def case13(c):
    c.begin(13)
    c.create(24)
    c.call('commit_edit',batch=batch('mcp-ins',0,clip('clip-m',0,96,0,24)))
    ret=c.apply('mcp-split',1,dict(op='splitClip',clipId='clip-m',atTimelineFrame=48,rightClipId='clip-m-b'))
    def bounds():
        return [(v['timeline']['begin'],v['timeline']['end']) for v in tracks(c.dump(),'V1')]
    pair=[(0,48),(48,96)]
    assert bounds()==pair
    undo=c.call('undo',undoToken=ret['undoToken'],requestId='undo')
    assert undo['revision']==3 and bounds()==[(0,96)]
    redo=c.call('redo',undoToken=undo['undoToken'],requestId='redo')
    assert redo['revision']==4 and bounds()==pair
    assert c.reopen()==4 and bounds()==pair
    c.end()


def case13_compact(c):
    """Forward native undo tokens inside one program and return only clip bounds."""
    c.begin(13)
    imported = c.create(24, defer_import=True)
    insert = batch('mcp-ins', 0, clip('clip-m', 0, 96, 0, 24))
    split = batch('mcp-split', 1, dict(op='splitClip', clipId='clip-m',
                                      atTimelineFrame=48, rightClipId='clip-m-b'))

    def dump(key):
        return step(key, 'dump_sequence', sequenceId='seq-1')

    def bounds(key):
        track = {'$ref': key + '#/sequence/videoTracks/0/clips'}
        return {'$map': [track, {'$item': '/timeline'}]}

    steps = [
        imported, step('insert', 'commit_edit', batch=insert),
        *composed_edit('split', split), dump('edited'),
        step('undo', 'undo', undoToken={'$ref': 'splitc#/undoToken'}, requestId='undo'),
        dump('before'),
        step('redo', 'redo', undoToken={'$ref': 'undo#/undoToken'}, requestId='redo'),
        dump('after'),
    ]
    result = checked_program(c, steps, dict(split=1), {
        'undoRevision': {'$ref': 'undo#/revision'},
        'redoRevision': {'$ref': 'redo#/revision'},
        'edited': bounds('edited'), 'before': bounds('before'), 'after': bounds('after'),
    })
    pair = [dict(begin=0, end=48), dict(begin=48, end=96)]
    assert result['edited'] == pair
    assert result['undoRevision'] == 3 and result['before'] == [dict(begin=0, end=96)]
    assert result['redoRevision'] == 4 and result['after'] == pair
    assert c.reopen() == 4 and c.program([dump('saved')], bounds('saved')) == pair
    assert c.count == 4 and c.ops == 13
    c.end()


def case15(c, compact=False):
    c.begin(15)
    staged = c.new and compact
    imported = c.create(defer_import=staged)
    clips = [clip('wide', 0, 100, 8), clip('second', 100, 200, 125)]

    def dump():
        return step('d', 'dump_sequence', sequenceId='seq-1')

    def apply_snapshot(key, revision, items, prefix=()):
        if not staged:
            c.apply(key, revision, *items)
            return c.dump()
        edit = composed_edit(key, batch(key, revision, *items))
        result = checked_program(c, [*prefix, *edit, dump()], {key: revision},
                                 {'sequence': {'$ref': 'd#/sequence'}})
        return result['sequence']

    before = apply_snapshot('init', 0, clips, [imported] if staged else [])
    lock = dict(op='setTrackLock', trackId='A1', locked=True)
    replace = clip('overlay', 25, 75, 243)
    replace['op'] = 'overwriteClip'

    # Keep the expected refusal separate so execution cannot fall through to
    # the replacement until the unchanged sequence and revision are verified.
    failure = c.call('commit_edit', False, batch=batch('refuse', 1, lock, replace))
    assert failure['error']['code'] == 'source_audio_track_unavailable' and failure['error']['index'] == 1
    if staged:
        state = c.program([dump(), step('s', 'project_status')],
                          {'sequence': {'$ref': 'd#/sequence'}, 'revision': {'$ref': 's#/revision'}})
        assert state['sequence'] == before and state['revision'] == 1
    else:
        assert c.dump() == before and c.call('project_status')['revision'] == 1
    after = apply_snapshot('replace', 1, [replace])
    def rows(track):
        return [(v['timeline'],v['sourceStart'],v['sourceEnd'],v['linkGroupId']) for v in tracks(after,track)]
    assert rows('A1')==rows('V1') and len(rows('V1'))==4
    assert [v['sourceStart']['pts'] for v in tracks(after,'V1')]==[8,243,83,125]
    assert c.reopen()==2 and c.dump()==after
    if staged:
        assert c.count == 7 and c.ops == 15
    c.end()


def case18(c,compose=False):
    c.begin(18)
    staged=c.new and compose
    imported=c.create(defer_import=staged)
    start=dict(sequenceId='seq-1',skillId='story-trailer-roughcut',
               skillVersion='0.0.1',skillDigest='sha256:test')
    if staged:
        rid=c.program([imported,step('start','run_start',**start)],{'$ref':'start#/run/runId'})
    else:
        rid=c.call('run_start',**start)['run']['runId']
    clips=[clip('start',0,100,0),clip('end',100,200,100)]
    observe=dict(runId=rid,observation=dict(note='check before interruption'))
    if staged:
        steps=composed_edit('insert',batch('insert',0,*clips,runId=rid))+[step('o','run_observe',**observe)]
        checked_program(c,steps,dict(insert=0),{})
    else:
        c.apply('insert',0,*clips,runId=rid)
        c.call('run_observe',**observe)
    assert c.reopen()==1
    split=dict(op='splitClip',clipId='start',atTimelineFrame=40,rightClipId='right')
    def linked(clip_id):
        return dict(op='splitClip',clipId=clip_id,atTimelineFrame=40,rightClipId='right-audio')
    if staged:
        audio=linked({'$ref':'interim#/sequence/audioTracks/0/clips/0/clipId'})
        steps=[step('resume','run_status',runId=rid,bind=True),
               step('before','dump_sequence',sequenceId='seq-1'),
               *composed_edit('video',batch('split',1,split,runId=rid)),
               step('interim','dump_sequence',sequenceId='seq-1'),
               *composed_edit('audio',batch('split-linked-audio',2,audio,runId=rid)),
               step('after','dump_sequence',sequenceId='seq-1'),step('finish','run_finish',runId=rid)]
        out=checked_program(c,steps,dict(video=1,audio=2),dict(
            run={'$ref':'resume#/run/runId'},first={'$ref':'before#/sequence'},
            interim={'$ref':'interim#/sequence'},after={'$ref':'after#/sequence'}))
        assert out['run']==rid
        first,interim,final=out['first'],out['interim'],out['after']
    else:
        assert c.call('run_status',runId=rid,bind=True)['run']['runId']==rid
        first=c.dump()
        c.apply('split',1,split,runId=rid)
        interim=c.dump()
        c.apply('split-linked-audio',2,linked(tracks(interim,'A1')[0]['clipId']),runId=rid)
        final=c.dump()
    assert len(tracks(first,'V1'))==2
    assert len(tracks(interim,'V1'))==3 and len(tracks(interim,'A1'))==2
    for key in ['V1','A1']:
        assert [v['timeline'] for v in tracks(final,key)]==[dict(begin=0,end=40),dict(begin=40,end=100),dict(begin=100,end=200)]
    if not staged:
        c.call('run_finish',runId=rid)
    assert c.reopen()==3
    if staged:
        saved=c.program([step('d','dump_sequence',sequenceId='seq-1'),step('r','run_status',runId=rid)],
                        dict(sequence={'$ref':'d#/sequence'},status={'$ref':'r#/run/status'}))
        assert saved['sequence']==final and saved['status']=='completed'
    else:
        assert c.dump()==final and c.call('run_status',runId=rid)['run']['status']=='completed'
    c.end()



def probe(movie, frames):
    raw=subprocess.check_output(['ffprobe','-v','error','-count_frames','-show_entries',
        'stream=codec_name,codec_type,channels,sample_rate,start_time,duration,r_frame_rate,nb_read_frames',
        '-of','json',movie])
    movie.with_suffix('.probe.json').write_bytes(raw)
    streams={row['codec_type']:row for row in json.loads(raw)['streams']}
    v,a=streams['video'],streams['audio']
    assert int(v['nb_read_frames'])==frames and v['r_frame_rate']=='25/1'
    assert int(a['channels'])==2 and int(a['sample_rate'])==48000
    assert abs(float(v['duration'])-float(a['duration']))<.04
    assert abs(float(v['start_time'])-float(a['start_time']))<.04
    subprocess.run(['ffmpeg','-v','error','-xerror','-i',movie,'-f','null','-'],check=True)


def frame_hashes(path):
    return subprocess.check_output(['ffmpeg','-v','error','-i',path,'-an','-vf',
        r'select=eq(n\,0)+eq(n\,10)+eq(n\,100)+eq(n\,120)+eq(n\,199)','-fps_mode','passthrough','-f','framemd5','-'])


def case16(c):
    c.begin(16)
    c.create()
    c.apply('two',0,clip('a',0,100,0),clip('b',100,200,125))
    speed=c.call('set_speed_curve',sequenceId='seq-1',clipId='b',template='middle',slowSpeed=.25,durationMode='ripple')
    assert speed['afterDurationFrames']>100
    curve=tracks(c.dump(),'V1')[1]['speed']['keys']
    assert len(curve)==4
    cleared=c.call('set_speed_curve',sequenceId='seq-1',clipId='b',clear=True)
    assert cleared['afterDurationFrames']==100
    rev=c.call('project_status')['revision']
    r=c.call('add_transition',outgoingClipId='a',durationFrames=12,expectedRevision=rev,requestId='dissolve')
    cues=[dict(begin=3,end=30,text='航標',language='zh',visible=True,title=False),
          dict(begin=110,end=180,text='Signal',language='en',visible=True,title=False)]
    c.apply('cues',r['revision'],dict(op='setCaptions',cues=cues))
    patch=c.call('patch_captions',expectedRevision=rev+2,requestId='patch',patches=[dict(index=0,text='雾中航标')])
    srt=c.root/'story.srt'
    assert c.call('export_captions',sequenceId='seq-1',format='srt',outputPath=str(srt))['exportedCount']==2
    assert all(t in srt.read_text(encoding='utf8') for t in
               ['00:00:00,120','00:00:01,200','00:00:04,400','00:00:07,200','雾中航标','Signal'])
    before=c.dump()
    transition=tracks(before,'V1')[0]['transform']['transition']
    assert transition['type']=='dissolve' and transition['frames']==12 and transition['incoming']=='b'
    assert [(k['language'],k['begin'],k['end']) for k in before['captions']]==[('zh',3,30),('en',110,180)]
    assert c.reopen()==patch['revision']==rev+3 and c.dump()==before
    c.end()
    c.begin(17)
    level=c.call('analyze_source_audio',assetVersionId='camera',startSec=0,durationSec=4,channel='left')
    assert level['channel']=='left'
    music=c.call('attach_music',expectedRevision=rev+3,sequenceId='seq-1',mediaPath=str(c.source/'httpM/test/bed.wav'),
                 requestId='mixed',duckDialogueTrackId='A1',duckGainDb=-12,gainDb=-4.0)
    assert music['revision']==rev+4 and music['ducking']['activeRanges']
    mixed=c.dump()
    sound=next(v['audio'] for v in tracks(mixed,'A2') if v['clipId']==music['clipId'])
    assert sound['gainDb']==-4 and sound['duck']==[dict(db=-12,frame=0),dict(db=-12,frame=200)]
    review=c.call('review_program_range',sequenceId='seq-1',beginFrame=0,endFrame=60)
    probe(Path(review['outputPath']),60)
    undo=c.call('undo',requestId='undo-mix',undoToken=music['undoToken'])
    assert c.dump()['audioTracks']==before['audioTracks']
    c.call('redo',requestId='redo-mix',undoToken=undo['undoToken'])
    assert c.dump()['audioTracks']==mixed['audioTracks']
    c.end()
    c.begin(19)
    def wait(job):
        until=time.monotonic()+90
        while time.monotonic()<until:
            status=c.call('job_status',None,jobId=job)
            if status.get('done'):
                return status
            time.sleep(.15)
        raise TimeoutError(job)
    options=dict(sequenceId='seq-1',captions=True,codec='h264',**{'async':True})
    first=c.root/'cancel.mp4'
    second=c.root/'deliver.mp4'
    job=c.call('export_job',outputPath=str(first),**options)['jobId']
    assert not c.call('job_status',jobId=job).get('done')
    c.call('job_cancel',jobId=job)
    assert wait(job)['status']=='cancelled' and not first.exists()
    other=c.call('export_job',outputPath=str(second),**options)['jobId']
    assert other!=job and wait(other)['status']=='completed' and second.is_file()
    assert c.call('job_status',None,jobId=job)['status']=='cancelled'
    c.end()
    c.begin(20)
    receipt=c.call('verify_delivery',filePath=str(second),expectedFrames=200)
    assert receipt['channels']==2 and receipt['audioDecoded'] and receipt['frames']==200
    assert all(receipt[key+'FrameDecoded'] for key in ['first','mid','last'])
    quality=c.call('quality_check',renderedMediaPath=str(second))
    assert quality['mediaIssuesCount']==quality['timelineIssuesCount']==0 and quality['receiptRef']
    c.call('review_program_frames',sequenceId='seq-1',frames=[0,100,199],maxDimension=640)
    probe(second,200)
    hashes=frame_hashes(second)
    (c.root/'frames.md5').write_bytes(hashes)
    assert hashes==frame_hashes(c.source/'moreM/mix/deliver.mp4')
    c.end()



def main():
    original, candidate, source, out = (Path(p).resolve() for p in sys.argv[1:5])
    out.mkdir(parents=True,exist_ok=True)
    for name in sys.argv[5].split(','):
        for mode in sys.argv[6].split(','):
            assert mode in ['cold','warm']
            for number in range(int(sys.argv[7]),int(sys.argv[8])+1):
                for new in [False,True]:
                    root = out/f'{name}-{mode}-{number}-{"new" if new else "old"}'
                    case=Pair(candidate if new else original,new,source,root,mode=='warm')
                    try:
                        if name=='13' and new and '--compact' in sys.argv[9:]:
                            case13_compact(case)
                        elif name=='15' and '--compact' in sys.argv[9:]:
                            case15(case,compact=True)
                        elif name in ('12','18') and '--compose' in sys.argv[9:]:
                            globals()['case'+name](case,compose=True)
                        else:
                            globals()['case'+name](case)
                    finally:
                        case.close()
                        case.log.close()
                        case.service.close()


if __name__=='__main__':
    main()
