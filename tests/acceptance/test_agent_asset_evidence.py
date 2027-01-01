"""Offline client checks. Optional arguments are archived V05 turn JSON files."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from uuid import uuid4

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from agent_asset_evidence import grouped, project


def verify_cli():
    key = uuid4().hex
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


def verify_turn(path):
    turn = json.loads(Path(path).read_bytes())
    seen = set()
    for batch in turn["modelReceipts"]:
        for command, actual in batch.items():
            key = "span" if command in ("spanNative", "spanPython") else command
            if key not in ("assets", "detail", "span", "overview", "tracks", "trial"):
                continue
            if actual == "dependency not satisfied":
                continue  # The successful receipt for this action is still required below.
            raw = turn["assetReceipt"] if key == "assets" else turn["result"][key]
            assert encode(project(key, raw)) == encode(actual), (path, key)
            seen.add(key)
    assert seen == {"assets", "detail", "span", "overview", "tracks", "trial"}, (path, seen)


if __name__ == "__main__":
    verify_cli()
    for name in sys.argv[1:]:
        verify_turn(name)
    print("PASS CLI, invalid payload rejection and", len(sys.argv)-1, "archived client turns")
