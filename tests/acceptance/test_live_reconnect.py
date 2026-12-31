"""Drop the sender while the editor owns the import and verify recovery from a second client."""
import program_client as pc
import json
import os
import sqlite3
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from threading import Thread

from test_agent_workspace import McpClient, make_color_concat_mp4, wait_for


def main(app,mcp,out):
    out.mkdir(exist_ok=True,parents=True)
    root=Path(tempfile.mkdtemp(prefix="reconnect-",dir=out))
    os.environ.update(MANDUO_TEST_ROOT=str(root),QT_QPA_PLATFORM="offscreen",QT_QUICK_BACKEND="software")
    folder=root/"media"
    folder.mkdir()
    make_color_concat_mp4(folder/"0.mp4",[("blue",2)],fps=25)
    for i in range(1,100):
        (folder/f"{i}.mp4").write_bytes((folder/"0.mp4").read_bytes())
    with (root/"editor.log").open("wb") as stream:
        editor=subprocess.Popen([str(app)],cwd=app.parent,stdout=stream,stderr=subprocess.STDOUT)
        client=McpClient(str(mcp))
        sender=McpClient(str(mcp))
        try:
            call=client.operation

            def current():
                return next((w for w in call("manduo_list_workspaces",{})["workspaces"] if w["pid"]==editor.pid),None)

            key=dict(workspaceId=wait_for(current)["workspaceId"],importId="recover")
            args=dict(key,directory=str(folder))
            version=pc.body(sender._rpc("tools/call",dict(name="manduo_describe",arguments={"view":"version"})))
            request=pc.program(version,"manduo_import_directory",args)
            sender.proc.stdin.write(json.dumps(dict(id=3,jsonrpc="2.0",method="tools/call",
                                         params=dict(name="manduo_run",arguments=request)))+"\n")
            sender.proc.stdin.flush()
            wait_for(lambda: current()["busy"])
            sender.proc.kill()
            sender.proc.wait(timeout=5)
            assert not call("manduo_import_directory",dict(args,importId="duplicate"))["ok"]
            wait_for(lambda: not current()["busy"])
            info=call("manduo_import_status",key)
            assert info["ok"] and info["importSummary"]["registered"]==100,info
            assert call("manduo_import_directory",args)["path"]==info["path"]
            assert len(call("manduo_list_assets",{"limit":100})["items"])==100
            with sqlite3.connect(Path(info["path"])/"project.manduo") as db:
                db.execute("BEGIN IMMEDIATE")
                results=[]
                start=dict(skillId="qa",skillVersion="1",skillDigest="sha256:qa",sequenceId=info["sequenceId"])
                thread=Thread(target=lambda: results.append(call("manduo_run_start",start)))
                thread.start()
                time.sleep(.25)
                assert thread.is_alive()
                db.rollback()
                thread.join(10)
                assert results and results[0]["ok"],results
                rid=results[0]["run"]["runId"]
                assert call("manduo_run_stop",dict(runId=rid))["ok"]
                assert db.execute("select count(*) from roughcut_run").fetchone()[0]==1
            assert current()["revision"]==0
            print("PASS dropped import sender, busy rejection, 100 recovered, one project, transient write lock, stop")
        finally:
            sender.close()
            client.close()
            editor.terminate()
            editor.wait(timeout=10)


if __name__=="__main__":
    main(*(Path(x).resolve() for x in sys.argv[1:]))
