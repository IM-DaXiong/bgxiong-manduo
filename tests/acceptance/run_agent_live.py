"""Run the focused AL27 suite against one staged Manduo package. No user project is opened."""
import argparse
from pathlib import Path
import subprocess
import sys

if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("package",type=Path)
    parser.add_argument("out",type=Path)
    parser.add_argument("--desktop",action="store_true")
    parser.add_argument("--stress",action="store_true")
    parser.add_argument("--only",nargs="+")
    args=parser.parse_args()
    pkg=args.package.resolve()
    out=args.out.resolve()
    out.mkdir(exist_ok=True,parents=True)
    app,mcp=pkg/"manduo-app.exe",pkg/"manduo-mcp.exe"
    suite={
        "agent_live_steps":[pkg,out,*(["--desktop"] if args.desktop else [])],
        "live_binding":[app,mcp,out],
        "live_reconnect":[app,mcp,out],
        "agent_workspace":[app,mcp,out],
        "agent_loading":[app,mcp,out],
        "agent_timeline_loading":[app,mcp,out],
        "prepare_trailer":[app,mcp,out],
        "live_import":[app,mcp,out,68],
        "agent_live_events":[app,mcp,out],
        "live_atomic":[app,mcp,out],
        "live_takeover":[app,mcp,out],
        "edit_revert":[pkg/"manduo-cli.exe"],
        "roughcut_run":[mcp],
        "roughcut_live":[mcp],
        "roughcut_stop":[mcp],
        "agent_source_audio":[mcp,out],
        "live_latency":[pkg,out],
    }
    if args.stress:
        suite["live_import_500"]=[app,mcp,out,500]
    for case in args.only or suite:
        params=suite[case]
        test=Path(__file__).with_name("test_"+case.removesuffix("_500")+".py")
        subprocess.run([sys.executable,test,*map(str,params)],check=True,timeout=480)
