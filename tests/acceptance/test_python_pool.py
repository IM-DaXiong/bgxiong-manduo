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
    env.pop("MANDUO_PYTHON_PREWARM", None)
    with Client(exe, path, env=env) as client:
        default = client.script("default", PRE+"return_result(0)")
        assert client.call("read", default, "succeeded")["output"] == 0
        assert not workers(client.p.pid)
        print("PASS prewarming disabled by default", flush=True)
    env["MANDUO_PYTHON_PREWARM"] = "1"
    with Client(exe, path, env=env) as client:
        parent = client.p.pid
        client.native("connection_status")
        assert not workers(parent)
        first = client.script("first", PRE+"return_result(1)")
        assert client.call("read", first, "succeeded")["output"] == 1
        a = standby(parent)
        client.call("check", client.script("check", PRE+"return_result(2)"), "checked")
        b = standby(parent)
        assert a != b
        client.call("read", first, "succeeded")
        assert workers(parent) == {b}, "replay must not consume the spare"
        print("PASS discovery, native, active, single-use, check, replay", flush=True)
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
