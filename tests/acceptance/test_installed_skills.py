"""Installed official editing profiles must win over offline copies only when enabled and intact."""
from hashlib import sha256
from pathlib import Path
import json
import os
import subprocess
import sys
import tempfile


def test_registry(cli, directory):
    name = "highlight-cinematic"
    store = directory / "agent_skills"
    registry = directory / "runtime-registry.json"
    registry.write_text(json.dumps({"schema":"bgxiong-runtime-registry/v1",
                                    "creatorCli":{"exe":str(cli),"dataRoot":str(directory)}}))
    env = {k:v for k,v in os.environ.items() if not k.startswith(("BGXIONG_", "MANDUO_"))}
    env["BGXIONG_RUNTIME_REGISTRY"] = str(registry)
    files = {"SKILL.md": f"---\nname: {name}\ndescription: test\n---\nBody".encode(),
             "profile.json": json.dumps(dict(schema="editing-skill/v1",id=name,version="8.0.0",
                                              displayName="Test")).encode()}
    digest = sha256(("bgx-agent-skill-digest-v1\n" + "".join(
        f"{sha256(files[f]).hexdigest()}  {f}\n" for f in sorted(files))).encode()).hexdigest()
    package = store / "packages" / digest
    package.mkdir(parents=True)
    for f, data in files.items():
        (package/f).write_bytes(data)
    row = dict(stable_id="builtin:"+name, name=name, package_digest="sha256:"+digest, format_status="valid",
               declared_hosts=["manduo-roughcut"], enabled=True)
    index = dict(schema_version=2, entries=[row])

    def listed():
        (store / "index.json").write_text(json.dumps(index))
        raw = subprocess.check_output([str(cli),"call","manduo_list_skills","-","-"], input=b"{}", env=env)
        return {r["id"]:r["version"] for r in json.loads(raw)["skills"]}

    assert listed()[name] == "8.0.0"
    row["enabled"] = False
    assert name not in listed()
    row["enabled"] = True
    row["host_override"] = []
    assert name not in listed()
    del row["host_override"]
    (package / "SKILL.md").write_bytes(b"tampered")
    assert listed().get(name) != "8.0.0"
    (package / "SKILL.md").write_bytes(files["SKILL.md"])
    row["package_digest"] = "sha256:../" + digest
    assert listed().get(name) != "8.0.0"
    index.update(entries=[], builtin_suppressions={"builtin:"+name:{}})
    assert name not in listed()
    print("PASS active, disabled, host restriction, digest mismatch, path traversal, removed")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        test_registry(Path(sys.argv[1]).resolve(), Path(tmp).resolve())
