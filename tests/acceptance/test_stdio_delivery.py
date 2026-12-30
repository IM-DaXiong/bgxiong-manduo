import json, sys, time, os, subprocess
from pathlib import Path

from test_style_delivery import style_case
class Stdio:
    def __init__(self,exe,root,folder):
        self.root=root
        root.mkdir(parents=True)
        self.proc=subprocess.Popen([exe,"--profile","lite","--allow-dir",root,"--allow-dir",folder],cwd=exe.parent,env={k:v for k,v in os.environ.items() if not k.startswith(("MANDUO_","BGXIONG_"))},stdout=subprocess.PIPE,stdin=subprocess.PIPE,encoding="utf-8")
        self.i=0
        self.rpc("initialize",dict(protocolVersion="2025-06-18",capabilities={},clientInfo=dict(name="stdio-test",version="1")))
        self.proc.stdin.write('{"jsonrpc":"2.0","method":"notifications/initialized"}\n')
        self.tools={t["name"] for t in self.rpc("tools/list",{})["tools"]}
        assert len(self.tools)==24
    def rpc(self,m,a):
        self.i+=1
        self.proc.stdin.write(json.dumps(dict(jsonrpc="2.0",id=self.i,method=m,params=a))+"\n")
        self.proc.stdin.flush()
        r=json.loads(self.proc.stdout.readline())
        assert "result" in r,r
        return r["result"]
    def __call__(self,name,/,**args):
        start=time.monotonic()
        assert "manduo_"+name in self.tools
        r=json.loads(self.rpc("tools/call",dict(name="manduo_"+name,arguments=args))["content"][0]["text"])
        print(name,round(time.monotonic()-start,3),flush=True)
        with (self.root/"calls.jsonl").open("a",encoding="utf-8") as f: print(json.dumps(dict(call=name,args=args,result=r,seconds=round(time.monotonic()-start,3))),file=f)
        assert r.get("ok",True),str(r)[:400]
        return r

if __name__ == "__main__":
    exe,root,folder=(Path(v).resolve() for v in sys.argv[1:4])
    c=Stdio(exe,root,folder)
    try: style_case(c,folder,"",30,full_hd=True)
    finally:
        c.proc.stdin.close()
        c.proc.wait()
