"""Use a real Windows stdio host to check lazy creation, single-use, expiry and cleanup."""
from pathlib import Path
import subprocess
import sys
from time import monotonic, sleep

from test_python_program import Client, PRE, test_env


def workers(parent):
    query = (f"Get-CimInstance Win32_Process -Filter \"ParentProcessId={parent} "
             "AND Name='bgx-python-runner.exe'\" | Select-Object -ExpandProperty ProcessId")
    result = subprocess.check_output(["powershell.exe", "-NoProfile", "-Command", query], timeout=8)
    return {int(line) for line in result.splitlines()}


def standby(parent):
    deadline = monotonic()+5
    while monotonic() < deadline:
        ids = workers(parent)
        if ids:
            assert len(ids) == 1, ids
            return ids.pop()
    raise AssertionError("missing spare")


def run(exe, path):
    path.mkdir(parents=True)
    env = test_env(path)
    env["MANDUO_PYTHON_PREWARM"] = "0"
    with Client(exe, path, env=env) as client:
        default = client.script("default", PRE+"return_result(0)")
        assert client.call("read", default, "succeeded")["output"] == 0
        assert not workers(client.p.pid)
        print("PASS prewarming explicitly disabled", flush=True)
    env.pop("MANDUO_PYTHON_PREWARM")
    with Client(exe, path, env=env) as client:
        parent = client.p.pid
        assert "Prefer Python" in client.initial["instructions"]
        assert "Choose JSON" in client.initial["instructions"]
        tools = client.rpc("tools/list")["tools"]
        assert len(tools) == 5
        for tool in tools[2:]:
            script, native = tool["inputSchema"]["oneOf"]
            assert "scriptVersion" in script["properties"] and "programVersion" in native["properties"]
            assert "Python" in tool["description"] and "JSON" in tool["description"]
        guide = client.rpc("resources/read", uri="manduo://docs/connect")["contents"][0]["text"]
        assert "Prefer Python" in guide and "MANDUO_PYTHON_PREWARM=0" in guide
        client.native("connection_status")
        assert not workers(parent)
        first = client.script("first", PRE+"return_result(1)")
        assert client.call("read", first, "succeeded")["output"] == 1
        a = standby(parent)
        assert client.native("connection_status")["serverId"] == "bgxiong-manduo"
        assert workers(parent) == {a}, "JSON must not use a prepared interpreter"
        client.call("check", client.script("check", PRE+"return_result(2)"), "checked")
        b = standby(parent)
        assert a != b
        client.call("read", first, "succeeded")
        assert workers(parent) == {b}, "replay must not consume the spare"
        print("PASS SDK guidance, discovery, native, default single-use, check, replay", flush=True)
        # Only this lifecycle test waits deliberately. Benchmark clients never wait for a spare.
        sleep(31)
        assert not workers(parent), "spare outlived idle timeout"
        last = client.script("last", PRE+"return_result(3)")
        assert client.call("read", last, "succeeded")["output"] == 3
        standby(parent)
    assert client.p.returncode == 0 and not workers(parent)
    print("PASS idle expiry, cold recovery and shutdown")


if __name__ == "__main__":
    run(*(Path(arg).resolve() for arg in sys.argv[1:]))
