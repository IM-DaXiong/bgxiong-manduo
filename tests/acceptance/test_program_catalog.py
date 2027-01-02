"""Verify a live catalog invalidates stale permissions, operations and rule material."""
import program_client as pc
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

EXE, SOURCE, ROOT = (Path(p).resolve() for p in sys.argv[1:4])
ROOT.mkdir(exist_ok=False,parents=True)
skill='event-recap-fast'
style=ROOT/'skills'/skill
shutil.copytree(SOURCE/skill,style)
env=dict(os.environ,MANDUO_SKILLS_DIR=str(style.parent),BGXIONG_DISABLE_RUNTIME_REGISTRY='1',
         LOCALAPPDATA=str(ROOT),APPDATA=str(ROOT),BGXIONG_RUNTIME_REGISTRY=str(ROOT/'registry.json'))
log=(ROOT/'requests.jsonl').open('w',encoding='utf8')


def rpc(method,**params):
    request=dict(jsonrpc='2.0',id=1,method=method,params=params)
    proc.stdin.write(json.dumps(request)+'\n')
    proc.stdin.flush()
    reply=json.loads(proc.stdout.readline())
    log.write(json.dumps([request,reply])+'\n')
    log.flush()
    return reply


def call(entry,**params):
    row=rpc('tools/call',name='manduo_'+entry,arguments=params)['result']
    assert len(row['content'])==1
    return json.loads(row['content'][0]['text']),row['_meta']


seen=[]
for profile,allowed in [('full',False),('standard',False),('lite',False),('full',True)]:
    argv=[EXE,'--profile',profile]
    if allowed:
        argv+=['--allow-dir',ROOT]
    proc=subprocess.Popen(argv,cwd=EXE.parent,env=env,text=True,encoding='utf8',stdin=-1,stdout=-1)
    try:
        initial=rpc('initialize',protocolVersion='2025-06-18',capabilities={})['result']['_meta']
        proc.stdin.write('{"jsonrpc":"2.0","method":"notifications/initialized"}\n')
        page,meta=call('find',limit=2)
        assert meta==initial and meta['nextCatalogRev']==page['catalogRev']
        seen.append(page['catalogRev'])
        if not allowed:
            continue
        path=style/'SKILL.md'
        stat=path.stat()
        contents=path.read_bytes()
        changed=contents.replace(b'clips-v1',b'clips-v2',1)
        assert changed!=contents and len(contents)==len(changed)
        path.write_bytes(changed)
        os.utime(path,ns=(stat.st_atime_ns,stat.st_mtime_ns))
        new,now=call('describe',view='version')
        assert new['catalogRev']!=page['catalogRev'] and now['rulesRev']!=initial['rulesRev']
        assert 'error' in rpc('tools/call',name='manduo_find',arguments=dict(limit=2,cursor=page['nextCursor']))
        path.write_bytes(contents)
        restored,after=call('describe',view='version')
        assert after==initial
        profile=style/"profile.json"
        raw=profile.read_bytes()
        changed=raw.replace(b'"defaultFps": 30',b'"defaultFps": 29',1)
        assert changed!=raw and len(changed)==len(raw)
        stat=profile.stat()
        profile.write_bytes(changed)
        os.utime(profile,ns=(stat.st_atime_ns,stat.st_mtime_ns))
        updated,_=call("describe",view="version")
        assert updated["rulesRev"]!=initial["rulesRev"]
        profile.write_bytes(raw)
        assert call("describe",view="version")[1]==initial
        request=dict(programId='read',programVersion=1,catalogRev=restored['catalogRev'],
                     steps=[dict(id='s',op='manduo_get_skill',args=dict(skillId=skill))],**{'return':{'$ref':'s#'}})
        result,_=call('read',**request)
        assert result['output']['skillMarkdown'].encode()==contents
        # Metadata lookup and full reads must both see the entire file,
        # including changes beyond the first read buffer.
        long_text=contents+b"\n"+b"x"*32768
        path.write_bytes(long_text)
        extended,changed_meta=call("describe",view="version")
        assert changed_meta["rulesRev"]!=initial["rulesRev"]
        full,_=call("read",**dict(request,catalogRev=extended["catalogRev"]))
        assert full["output"]["skillMarkdown"].encode()==long_text
        stat=path.stat()
        path.write_bytes(long_text[:-1]+b"z")
        os.utime(path,ns=(stat.st_atime_ns,stat.st_mtime_ns))
        assert call("describe",view="version")[1]["rulesRev"]!=changed_meta["rulesRev"]
        path.write_bytes(contents)
        assert call("describe",view="version")[1]==initial
        # Presets are separate mutable inputs, even on a raw profile cache hit.
        preset=style/"presets"/"pacing-15s.json"
        preset.parent.mkdir(exist_ok=True)
        saved=preset.read_bytes() if preset.exists() else None
        preset.write_bytes(b'{"probe":1}')
        _,preset_meta=call("describe",view="version")
        assert preset_meta["rulesRev"]!=initial["rulesRev"]
        stat=preset.stat()
        preset.write_bytes(b'{"probe":2}')
        os.utime(preset,ns=(stat.st_atime_ns,stat.st_mtime_ns))
        assert call("describe",view="version")[1]["rulesRev"]!=preset_meta["rulesRev"]
        if saved is not None:
            preset.write_bytes(saved)
        else:
            preset.unlink()
        assert call("describe",view="version")[1]==initial
        # Wrapping all args in $literal must not disable any admission check.
        request["steps"][0]["args"]={"$literal":dict(skillId=skill)}
        again,_=call("read",**request)
        assert again["output"]==result["output"]
        # A dependency-free expression may still need evaluation. Computed
        # fields must be checked against the same native schema after eval.
        def style_step(duration):
            return dict(id="s",op="manduo_get_skill",args=dict(skillId=skill,targetDurationSec=duration))
        plain,_=call("read",**dict(request,steps=[style_step(60)]))
        for expr in ({"$literal":60},{"$add":[15,45]}):
            computed,_=call("read",**dict(request,steps=[style_step(expr)]))
            assert computed["state"]=="succeeded" and computed["output"]==plain["output"]
        dynamic=dict(request,steps=[dict(id="duration",let=False),style_step({"$ref":"duration#"})])
        assert call("check",**dynamic)[0]["state"]=="checked"
        invalid,_=call("read",**dynamic)
        assert invalid["state"]=="failed" and invalid["error"]["code"]=="INVALID_ARGUMENTS"
        assert invalid["error"]["stepId"]=="s" and invalid["error"]["argumentPath"]=="/targetDurationSec"
        print("PASS native argument reuse, nested literals and computed schema rejection")
        def literal_check(op,args):
            row=pc.instruction("s","manduo_"+op,{"$literal":args})
            return call("check",**dict(request,steps=[row]))[0]
        assert literal_check("project_status",{})["state"]=="checked"
        assert literal_check("project_status",{"extra":1})["error"]["code"]=="INVALID_ARGUMENTS"
        assert literal_check("triage_folder",{"folderPath":str(ROOT.parent)})["error"]["code"]=="DIRECTORY_NOT_AUTHORIZED"
        args={"view":"board","paths":[str(ROOT/"fake.mp4")],"skillId":skill}
        assert literal_check("read_source_frames",args)["error"]["code"]=="RULES_REV_REQUIRED"
        print('PASS literal args validate schema, permissions and required rules')
        print('PASS installed rule bytes changed with unchanged version, time and length, cursor invalidated')
    finally:
        proc.stdin.close()
        assert proc.wait(timeout=8)==0
assert len(set(seen))==4
print('PASS distinct Full / Standard / Lite and directory scopes')
proc=subprocess.Popen([EXE,'--profile','full'],cwd=EXE.parent,env=env,text=True,encoding='utf8',stdin=-1,stdout=-1)
try:
    host=rpc('initialize',protocolVersion='2025-06-18',capabilities={})['result']['_meta']
    proc.stdin.write('{"jsonrpc":"2.0","method":"notifications/initialized"}\n')
    stale=rpc('tools/call',name='manduo_read',arguments=dict(programVersion=1,programId='stale',catalogRev='old',
              steps=[dict(id='s',op='manduo_connection_status',args={})],**{'return':{'$ref':'s#'}}))
    assert stale['error']['code']==-32602 and stale['error']['message']=='STALE_CATALOG'
    assert stale['error']['data']['catalogRev']==host['nextCatalogRev'] and stale['error']['data']['message']
    fresh,_=call('read',programVersion=1,programId='fresh',catalogRev=stale['error']['data']['catalogRev'],
                 steps=[dict(id='s',op='manduo_connection_status',args={})],**{'return':{'$ref':'s#'}})
    assert fresh['state']=='succeeded' and fresh['output']['transport']=='stdio' and fresh['output']['binding']=={'kind':'host'}
    print('PASS stale catalog returns the current revision and the retry succeeds')
finally:
    proc.stdin.close()
    assert proc.wait(timeout=8)==0
