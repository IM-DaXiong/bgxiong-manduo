"""Old styles are listed for manual update. Only compatible packs can supply guidance."""
from pathlib import Path
import json
import os
import subprocess
import sys

EXE, OLD, NEW, OUT = [Path(s).resolve() for s in sys.argv[1:5]]
OUT.mkdir(parents=True,exist_ok=False)
styles={'event-recap-fast','highlight-cinematic','interview-soundbite','minimal-product-reel','vlog-storyteller'}
for folder,compatible in [(OLD,False),(NEW,True)]:
    env=dict(os.environ,MANDUO_SKILLS_DIR=str(folder),BGXIONG_DISABLE_RUNTIME_REGISTRY='1',
             APPDATA=str(OUT),LOCALAPPDATA=str(OUT),BGXIONG_RUNTIME_REGISTRY=str(OUT/'registry.json'))
    p=subprocess.Popen([EXE],cwd=EXE.parent,env=env,text=True,encoding='utf8',stdin=-1,stdout=-1)
    with (OUT/('updated.jsonl' if compatible else 'old.jsonl')).open('w',encoding='utf8') as log:
        def rpc(method,**params):
            req=dict(jsonrpc='2.0',id=1,method=method,params=params)
            p.stdin.write(json.dumps(req)+'\n')
            p.stdin.flush()
            response=json.loads(p.stdout.readline())
            log.write(json.dumps([req,response],ensure_ascii=False)+'\n')
            return response
        initial=rpc('initialize',protocolVersion='2025-06-18',capabilities={})['result']['_meta']
        p.stdin.write('{"jsonrpc":"2.0","method":"notifications/initialized"}\n')
        def read(op,pid,**args):
            body=dict(programVersion=1,programId=pid,catalogRev=initial['nextCatalogRev'],
                      steps=[dict(id='style',op=op,args=args)],**{'return':{'$ref':'style#'}})
            reply=rpc('tools/call',name='manduo_read',arguments=body)['result']
            assert initial==reply['_meta']
            return json.loads(reply['content'][0]['text'])
        listed=read('manduo_list_skills','inspect')['output']['skills']
        assert styles.issubset({s['id'] for s in listed if s['updateRequired']!=compatible})
        assert read('manduo_get_skill','neutral',skillId='freeform-edit')['output']['isNeutralDefault']
        for name in sorted(styles):
            result=read('manduo_get_skill',name,skillId=name,targetDurationSec=60)
            prompt=rpc('prompts/get',name=name,arguments=dict(targetDurationSec=60))
            if compatible:
                assert result['state']=='succeeded' and result['output']['skillId']==name
                assert result['output']['version']=='1.0.3' and result['output']['profile']['minProgramVersion']==1
                assert 'bgx-min-program-version' in prompt['result']['messages'][0]['content']['text']
            else:
                assert result['state']=='failed' and result['error']['nativeCode']=='skill_update_required',result
                assert '更新' in prompt['error']['message'] and 'skillMarkdown' not in str(result)
        p.stdin.close()
        assert p.wait(timeout=5)==0
        print('PASS five styles, prompt and program, neutral untouched. Compatible =',compatible)
