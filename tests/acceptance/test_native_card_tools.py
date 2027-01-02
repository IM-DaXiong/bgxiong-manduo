"""Run with manduo-cli and a local video at least 2 s long (no writes to caller projects)."""
import sys
import tempfile
from pathlib import Path
from uuid import uuid4

import program_client as pc


def run(cli, video, root):
    project = root / "cards"
    seq_id = "seq-1"
    def invoke(op, expect=True, **args):
        return pc.cli(cli, "manduo_" + op, "-" if op == "create_project" else project, args, ok=expect)
    def dump():
        return invoke("dump_sequence")["sequence"]
    def stamp(f):
        return dict(pts=f, timeBase=dict(num=1, den=25))
    def batch(rev, commands):
        return dict(projectId="demo", sequenceId=seq_id, expectedRevision=rev,
                    requestId=uuid4().hex, operations=commands)
    invoke("create_project", path=str(project), projectId="demo", fpsNum=25, fpsDen=1,
           width=1280, height=720)
    invoke("import_asset", mediaPath=str(video), assetVersionId="shot", alias="shot")
    def insert(key, start, source, tid):
        return dict(op="insertClip", trackId=tid, clipId=key, assetVersionId="shot",
                    timeline=dict(begin=start,end=start+10), sourceStart=stamp(source),
                    sourceEnd=stamp(source+10), pictureOnly=(tid=="V1"))
    initial = [insert("a",0,0,"A1"),insert("b",10,15,"A1"),insert("c",23,0,"A1"),
               insert("old",0,0,"V1")]
    initial += [dict(op="setClipColor",clipId=k,labelColor="orange") for k in ["a","b"]]
    initial += [dict(op="setClipColor",clipId="old",labelColor="red"),
                dict(op="setMarker",frame=4,name="review")]
    invoke("commit_edit", batch=batch(0,initial))
    selected = invoke("find_marked_clips",labelColor="orange")
    assert [c["clipId"] for c in selected["clips"]]==["a","b"] and selected["markers"][0]["frame"]==4
    assert invoke("find_marked_clips",trackId="V1")["clips"][0]["labelColor"]=="red"
    result = invoke("map_timeline",trackId="A1",assetVersionId="shot",
                    points=[0,0.4,dict(id="word",seconds="15/25"),1])
    assert [p["frames"] for p in result["points"]]==[[0,23],[],[10],[]],result
    assert result["gaps"]==[[20,23]] and result["groupCount"]==2
    assert "groups" not in invoke("map_timeline",trackId="A1",includeGroups=False)
    invoke("map_timeline",False,trackId="A1",points=[0])
    before=dump()
    item = dict(clipId="card",trackId="V1",assetVersionId="shot",begin=0,end=10)
    spec = dict(projectId="demo",sequenceId=seq_id,expectedRevision=1,requestId=uuid4().hex,
                begin=0,end=10,removeClipIds=["old"],cards=[item])
    for invalid in [dict(expectedRevision=2), dict(cards=[dict(item,begin=1)]),
                    dict(removeClipIds=["a"]), dict(removeClipIds=[]),
                    dict(cards=[dict(item,assetVersionId="missing")])]:
        invoke("plan_card_replacement",False,**{**spec,**invalid})
    assert dump()==before
    plan=invoke("plan_card_replacement",**spec)
    invoke("verify_card_replacement",False,sequenceId=seq_id,guard=plan["guard"])
    steps=[pc.instruction("p","manduo_plan_card_replacement",dict(spec,includeBatch=False)),
           pc.instruction("v","manduo_preview_edit",dict(planRef={"$ref":"p#/planRef"})),
           pc.instruction("c","manduo_commit_edit",dict(previewRef={"$ref":"v#/previewRef"}))]
    commit=pc.cli_many(cli,project,steps,{"$ref":"c#"})
    checked=invoke("verify_card_replacement",sequenceId=seq_id,guard=plan["guard"])
    assert checked["verified"] and checked["saved"] and checked["cardCount"]==1
    invoke("verify_card_replacement",False,sequenceId=seq_id,guard=dict(plan["guard"],sequenceDigest="changed"))
    assert dump()["audioTracks"]==before["audioTracks"]
    invoke("undo",undoToken=commit["undoToken"],requestId=uuid4().hex)
    restored=dump()
    assert restored["videoTracks"]==before["videoTracks"] and restored["audioTracks"]==before["audioTracks"]
    print("PASS native mapping, color lookup, rejection, preview, commit, verification and undo")


if __name__=="__main__":
    with tempfile.TemporaryDirectory() as tmp:
        run(Path(sys.argv[1]).resolve(),Path(sys.argv[2]).resolve(),Path(tmp))
