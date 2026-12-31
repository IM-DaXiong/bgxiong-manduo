"""Exercise instance and sequence binding with real pipes, copied IDs and a lost editor."""
import os
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path

from test_agent_workspace import wait_for
from test_reference_breakdown import McpClient


def main(app, mcp, out):
    out.mkdir(exist_ok=True,parents=True)
    root=Path(tempfile.mkdtemp(prefix="binding-",dir=out)).resolve()
    print("evidence",root,flush=True)
    os.environ.update(QT_QPA_PLATFORM="offscreen",QT_QUICK_BACKEND="software",MANDUO_TEST_ROOT=str(root))
    client=McpClient(str(mcp))
    other=McpClient(str(mcp))
    editors=[]
    project=root/"primary"
    copy=root/"duplicate"
    call=client.operation

    def launch(path):
        conf=root/str(len(editors))
        conf.mkdir()
        p=subprocess.Popen([str(app),"--open",str(path)],cwd=app.parent,env=dict(os.environ,MANDUO_TEST_ROOT=str(conf)),
                           stdout=subprocess.DEVNULL,stderr=(conf/"editor.log").open("wb"))
        editors.append(p)
        return wait_for(lambda: next((r for r in call("manduo_list_workspaces",{})["workspaces"]
                                      if r["pid"]==p.pid and r["projectId"]=="same"),None))

    try:
        assert call("manduo_create_project",dict(projectId="same",path=str(project),name="duplicate"))["ok"]
        with sqlite3.connect(project/"project.manduo") as db:
            db.execute("INSERT INTO sequence SELECT 'seq-2','two',frame_rate_num,frame_rate_den,width,height,"
                       "audio_sample_rate,audio_channels,color_space FROM sequence WHERE sequence_id='seq-1'")
        assert call("manduo_save_as",dict(path=str(copy)))["ok"]
        assert call("manduo_open_project",dict(path=str(project)))["ok"]
        one=launch(project)
        duplicate=launch(copy)
        peer=launch(project)
        assert len({r["workspaceId"] for r in (one,duplicate,peer)})==3
        args=dict(skillId="qa",skillVersion="1",skillDigest="sha256:qa",sequenceId="seq-2")
        rejected=call("manduo_run_start",dict(args,workspaceId=duplicate["workspaceId"]))
        assert not rejected["ok"],rejected
        started=call("manduo_run_start",dict(args,workspaceId=one["workspaceId"]))
        assert started["ok"],started
        rid=started["run"]["runId"]
        assert call("manduo_edit_history",{})["ok"]
        inspected=call("manduo_multicam",dict(action="inspect",runId=rid))
        assert inspected["ok"] and inspected["sequenceId"]=="seq-2",inspected
        status=call("manduo_run_status",dict(runId=rid))
        assert [s["windowId"] for s in status["subscriptions"]]==[one["workspaceId"]],status
        windows={w["pid"]:w for w in call("manduo_list_workspaces",{})["workspaces"]}
        assert windows[one["pid"]]["sequenceId"]=="seq-2"
        assert windows[peer["pid"]]["sequenceId"]=="seq-1"
        assert windows[duplicate["pid"]]["revision"]==0
        assert not call("manduo_import_directory",dict(workspaceId=one["workspaceId"],directory=str(root)))["ok"]
        batch=dict(projectId="same",sequenceId="seq-2",requestId="only-once",expectedRevision=0,
                   operations=[dict(op="setCaptions",cues=[dict(begin=0,end=20,text="test")])])
        other.operation("manduo_open_project",dict(path=str(project)))
        assert not other.operation("manduo_commit_edit",dict(batch=batch))["ok"]
        batch["runId"]=rid
        pre=call("manduo_preview_edit",dict(batch=batch))
        assert pre["ok"],pre
        editors[0].terminate()
        editors[0].wait(timeout=10)
        failed=call("manduo_commit_edit",dict(previewRef=pre["previewRef"]))
        assert not failed["ok"] and failed["code"].startswith("workspace_"),failed
        assert call("manduo_project_status",{})["revision"]==0
        assert not other.operation("manduo_run_status",dict(runId=rid,bind=True))["ok"]
        assert call("manduo_run_stop",dict(runId=rid))["ok"]
        assert call("manduo_open_project",dict(path=str(copy)))["revision"]==0
        print("PASS same-ID different path, dual editor, non-first sequence, close, rebind refusal, no writes")
    finally:
        for p in editors:
            if p.poll() is None:
                p.terminate()
                p.wait(timeout=10)
        client.close()
        other.close()


if __name__=="__main__":
    main(*(Path(x).resolve() for x in sys.argv[1:]))
