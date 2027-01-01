"""Loopback, permissions, isolation, inactive runtimes and encrypted receipts."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import time
import urllib.error
import urllib.request
from uuid import uuid4

from test_python_program import Client, HOST, PRE, STATUS, ctrl, test_env


class Http(Client):
    def __init__(self, exe, root):
        super().__init__(exe, root, http=True)
        self.banner = json.loads(self.p.stdout.readline())
        assert self.banner["endpoint"].startswith("http://127.0.0.1:")
        self.session = None
        self.init()

    def rpc(self, method, **params):
        headers = {"Content-Type":"application/json", "Authorization":"Bearer "+self.banner["bearerToken"]}
        if self.session:
            headers["Mcp-Session-Id"] = self.session
        req = urllib.request.Request(self.banner["endpoint"],
                    json.dumps(dict(jsonrpc="2.0", id=uuid4().hex, method=method, params=params)).encode(),
                    headers)
        with urllib.request.urlopen(req, timeout=18) as resp:
            if method == "initialize":
                self.session = resp.headers["Mcp-Session-Id"]
                assert self.session
            result = json.loads(resp.read())
        assert "error" not in result, result.get("error")
        return result["result"]


def absent(exe, root):
    env = dict(test_env(root), BGXIONG_CREATOR_DATA_ROOT=str(root))
    with Client(exe, root, env=env) as c:
        assert c.version["python"]["runtimeState"] == "missing", c.version["python"]
        assert c.call("describe", {"view":"python","limit":2})["operations"]
        for mode in ("check", "read", "run"):
            r = c.call(mode, c.script("offline", STATUS), "failed")
            assert r["error"]["code"] == "RUNTIME_REQUIRED", r
        assert not (root/"Manduo/runtimes").exists()
        assert not (root/"manduo-python-v1.sqlite").exists()
    install = exe.parent/"creator-python/manduo-python-install.exe"
    proc = subprocess.run([install], stdout=-1, stderr=-1, timeout=5,
                          env=dict(env, LOCALAPPDATA=str(root)))
    assert proc.returncode and b"confirmation required" in proc.stderr
    assert not (root/"BGXiong/Manduo").exists()
    print("PASS no install on discovery or missing runtime, installer requires confirmation")


def http(exe, root):
    with Http(exe, root) as c:
        script_session = c.session
        script_tools = c.rpc("tools/list")["tools"]
        c.session = None
        c.rpc("initialize",protocolVersion="2025-06-18",capabilities={})
        old_session = c.session
        assert script_session != old_session
        old_tools = c.rpc("tools/list")["tools"]
        assert "scriptVersion" not in json.dumps(old_tools) and len(old_tools) == 5
        c.session = script_session
        assert c.rpc("tools/list")["tools"] == script_tools
        c.session = None
        assert c.rpc("tools/list")["tools"] == old_tools
        c.init()
        assert c.session not in (old_session, script_session)
        c.session = old_session
        assert c.rpc("tools/list")["tools"] == old_tools
        c.session = script_session
        print("PASS independent HTTP Python and JSON tool negotiation in both orders")
        try:
            urllib.request.urlopen(c.banner["endpoint"], b"{}", timeout=3)
        except urllib.error.HTTPError as e:
            assert e.code == 401
        else:
            raise AssertionError("Missing bearer must reject")
        row = c.call("read", c.script("http-1", STATUS), "succeeded")
        assert row["output"] == [45,"bgxiong-manduo"]
        with Client(exe, root) as other:
            other.call("read", ctrl(row,"status"), "failed")
        task = c.script("active", PRE+"x=0\n    while True:\n        x+=1")
        digest = hashlib.sha256(json.dumps(task, sort_keys=True, separators=(",",":")).encode()).hexdigest()
        with ThreadPoolExecutor(1) as pool:
            future = pool.submit(c.rpc, "tools/call", name="manduo_read", arguments=task)
            time.sleep(0.18)
            status = c.call("read", dict(programId="active", scriptVersion=1, action="status",
                                        target=HOST, requestDigest=digest), "succeeded")
            assert status["output"]["runState"] == "running", status
            cancel = c.call("run", ctrl(status,"cancel"), "pending")
            assert cancel["runRef"] == status["runRef"]
            ended = future.result(timeout=9)["structuredContent"]
            assert ended["state"] == "cancelled", ended
    with Http(exe, root) as rotated:
        rotated.call("read", ctrl(row,"status"), "failed")
    print("PASS HTTP bearer, principal separation, status and cancel during active Python")


def stdio_cancel(exe, root):
    with Client(exe,root) as c:
        p = c.script("stdio-live", PRE+"x=0\n    while True:\n        x+=1")
        def send(index,entry,args):
            payload = dict(jsonrpc="2.0", id=index, method="tools/call",
                           params=dict(name="manduo_"+entry,arguments=args))
            c.p.stdin.write(json.dumps(payload)+"\n")
            c.p.stdin.flush()
        send(1,"read",p)
        digest = hashlib.sha256(json.dumps(p, sort_keys=True, separators=(",",":")).encode()).hexdigest()
        send(2,"read",dict(scriptVersion=1,programId="stdio-live",action="status",target=HOST,requestDigest=digest))
        status = json.loads(c.p.stdout.readline())
        assert status["id"]==2 and status["result"]["structuredContent"]["output"]["runState"]=="running",status
        send(3,"run",ctrl(status["result"]["structuredContent"],"cancel"))
        ack = json.loads(c.p.stdout.readline())
        assert ack["id"]==3 and ack["result"]["structuredContent"]["state"]=="pending",ack
        ended = json.loads(c.p.stdout.readline())
        assert ended["id"]==1 and ended["result"]["structuredContent"]["state"]=="cancelled",ended
        assert c.rpc("ping")=={}
    print("PASS stdio in-flight status and cancellation, subsequent request")


def race(exe, root):
    with Client(exe, root) as a, Client(exe, root) as b, ThreadPoolExecutor(2) as pool:
        p = a.script("simultaneous", PRE+"return_result('private-9d93b2')")
        actual = list(pool.map(lambda c: c.call("read", p), [a,b]))
        assert {x["state"] for x in actual} <= {"pending","succeeded"}, actual
        assert any(x["state"]=="succeeded" for x in actual)
        assert actual[0]["runRef"] == actual[1]["runRef"]
        store = root/"manduo-python-v1.sqlite"
        with sqlite3.connect(store) as db:
            n, payload = db.execute("select count(*),data from runs where id='simultaneous'").fetchone()
            assert n==1 and b"private-9d93b2" not in payload
            db.execute("update runs set until=0 where id='simultaneous'")
            db.commit()
        assert a.call("read", p, "failed")["error"]["code"] == "RESULT_EXPIRED"
        assert b.call("read", dict(p, source=STATUS), "failed")["error"]["code"] == "SCRIPT_CONFLICT"
    print("PASS duplicate admission, encrypted payload, expiry and immutable conflict tombstone")


if __name__ == "__main__":
    exe, root = map(lambda p: Path(p).resolve(), sys.argv[1:3])
    root.mkdir(parents=True, exist_ok=False)
    absent(exe, root)
    http(exe, root)
    stdio_cancel(exe, root)
    race(exe, root)
