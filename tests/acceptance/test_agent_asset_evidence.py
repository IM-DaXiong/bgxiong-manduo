"""Offline client checks. Optional arguments are archived V05 turn JSON files."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from uuid import uuid4

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from agent_asset_evidence import grouped, named_answer_schema, project


def verify_cli():
    key = uuid4().hex
    action, answer = named_answer_schema(["fetch"], {"id": "string", "revision": "integer"})["oneOf"]
    assert action["properties"]["facts"] == {"type": "null"}
    assert action["properties"]["answer"] == {"const": ""}
    assert action["properties"]["actions"] == {"type": "array", "items": {"enum": ["fetch"]}, "minItems": 1}
    assert answer["properties"]["actions"] == {"const": []}
    assert answer["properties"]["facts"] == {
        "type": "object", "properties": {"id": {"type": "string"}, "revision": {"type": "integer"}},
        "required": ["id", "revision"], "additionalProperties": False,
    }
    page = dict(ok=True, total=2, offlineCount=1, nextCursor=None,
                items=[dict(assetVersionId=key, alias="alias", resolvedPath="private",
                            online=False, status="offline")],
                pageOfflineAssetVersionIds=[key])
    def send(value):
        return subprocess.run([sys.executable, "-B", ROOT / "scripts/agent_asset_evidence.py", "assets"],
                              input=json.dumps(value).encode(), capture_output=True, timeout=10)
    expected = project("assets", page)
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "清单.json"
        path.write_text(json.dumps(page), encoding="utf-8-sig")
        result = subprocess.run([sys.executable, "-B", ROOT / "scripts/agent_asset_evidence.py",
                                 "assets", path], capture_output=True, timeout=10)
        assert result.returncode == 0 and json.loads(result.stdout) == expected
    assert expected["items"] == [dict(assetVersionId=key, online=False, status="offline")]
    result = send(dict(state="succeeded", output=page))
    assert result.returncode == 0 and json.loads(result.stdout) == expected
    legacy = dict(page)
    del legacy["pageOfflineAssetVersionIds"]
    assert project("assets", legacy)["items"] == expected["items"]
    assert encode(grouped("assets", legacy)) == encode(grouped("assets", page)) == encode(expected)
    online = dict(assetVersionId=uuid4().hex, online=True, status="online")
    current = dict(legacy, nextCursor="next", items=[online])
    assert grouped("assets", current)["pageOfflineAssetVersionIds"] == []
    span = [1, 1, ["V3"], [[online["assetVersionId"], True], [key, False]]]
    assert grouped("span", span)["assetVersionIds"] == [online["assetVersionId"], key]
    for bad in (dict(state="failed", output=page), {key: False},
                dict(page, pageOfflineAssetVersionIds=[]),
                dict(page, items=[dict(page["items"][0], online=True)]),
                dict(page, offlineCount=0)):
        reply = send(bad)
        assert reply.returncode != 0 and not reply.stdout


def encode(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode()


def verify_grouped(turn, path):
    inputs = json.loads(Path(path).with_name("inputs-fixed.json").read_bytes())
    schema = inputs["schema"]
    commands = schema["oneOf"][0]["properties"]["actions"]["items"]["enum"]
    fields = dict(projectId="string", offlineAssetVersionId="string",
                  intervalAssetVersionId="string", undoRevision="integer")
    assert encode(named_answer_schema(commands, fields)) == encode(schema)
    for hop in turn["hops"][:-1]:
        request = hop["decision"]
        assert request["actions"] and all(name in commands for name in request["actions"])
        assert request["facts"] is None and request["answer"] == ""
    last = turn["hops"][-1]["decision"]
    assert last["actions"] == []
    facts = last["facts"]
    assert set(facts) == set(fields)
    result = turn["result"]
    assert set(result) == {"connection", "overview", "revision", "frames", "tracks",
                           "assets", "summary", "span", "trial", "detail"}
    assert facts["projectId"] == result["overview"]["project"]
    assert [facts["offlineAssetVersionId"]] == [
        item["assetVersionId"] for item in turn["assetReceipt"]["items"] if not item["online"]]
    assert [facts["intervalAssetVersionId"]] == [key for key, _ in result["span"][3]]
    assert type(facts["undoRevision"]) is int and facts["undoRevision"] == result["trial"]["undoRevision"]
    assert last["answer"].strip() == ",".join(str(facts[key]) for key in fields)


def verify_turn(path, projector=project):
    turn = json.loads(Path(path).read_bytes())
    if projector is grouped:
        verify_grouped(turn, path)
    seen = set()
    for batch in turn["modelReceipts"]:
        for command, actual in batch.items():
            key = "span" if command in ("spanNative", "spanPython") else command
            if key not in ("assets", "detail", "span", "overview", "tracks", "trial"):
                continue
            if actual == "dependency not satisfied":
                continue  # The successful receipt for this action is still required below.
            raw = turn["assetReceipt"] if key == "assets" else turn["result"][key]
            assert encode(projector(key, raw)) == encode(actual), (path, key)
            seen.add(key)
    assert seen == {"assets", "detail", "span", "overview", "tracks", "trial"}, (path, seen)


if __name__ == "__main__":
    verify_cli()
    use_groups = sys.argv[1:2] == ["--group-ids"]
    files = sys.argv[2:] if use_groups else sys.argv[1:]
    for name in files:
        verify_turn(name, grouped if use_groups else project)
    print("PASS CLI, invalid payload rejection and", len(files), "archived client turns")
