"""PY31 end-to-end stdio and CLI tests using only fresh test projects."""
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
from uuid import uuid4

CONTRACTS = Path(__file__).resolve().parents[2] / "contracts/program"
HOST = {"kind": "host"}
TARGET = {"kind": "project", "id": "PY31"}
PRE = "from bgxiong import ops, return_result, batch, checkpoint, review\ndef main(i):\n    "
STATUS = PRE + "return_result([sum(range(10)),ops.manduo_connection_status()['serverId']])"
PAUSE = PRE + "checkpoint({'n': i['n']})\ndef resume(c, i):\n    return_result(c['n']+1)"
WRITE = PRE + """a=ops.manduo_sequence(action='rename', sequenceId='seq-1', expectedRevision=0,
        requestId='py-rename', name='PY31 clean', effect_id='rename')
    return_result(a)"""


def test_env(root):
    return dict(os.environ, BGXIONG_RUNTIME_REGISTRY=str(root/"registry.json"),
                BGXIONG_DISABLE_RUNTIME_REGISTRY="1")


class Client:
    def __init__(self, exe, root, profile="full", env=None, http=False):
        opts = ["--profile", profile, "--allow-dir", str(root)]
        if http:
            opts += ["--http", "--parent-stdio", "--port", "0"]
        self.p = subprocess.Popen([exe, *opts], stdin=-1, stdout=-1, text=True, encoding="utf8",
                                  env=env or test_env(root))
        self.version = {}
        if not http:
            self.init()

    def init(self):
        self.initial = self.rpc("initialize", protocolVersion="2025-06-18", capabilities={"manduoPython": 1})
        tools = self.rpc("tools/list")["tools"]
        assert len(tools) == 5 and "scriptVersion" in json.dumps(tools)
        self.refresh()

    def rpc(self, method, **params):
        self.p.stdin.write(json.dumps(dict(jsonrpc="2.0", method=method, params=params, id=uuid4().hex))+"\n")
        self.p.stdin.flush()
        line = self.p.stdout.readline()
        assert line, self.p.poll()
        result = json.loads(line)
        assert "error" not in result, result
        return result["result"]

    def call(self, entry, args, state=None):
        self.last = self.rpc("tools/call", name="manduo_"+entry, arguments=args)
        body = json.loads(self.last["content"][0]["text"])
        if "scriptVersion" in args:
            assert body == self.last["structuredContent"]
        assert not state or body.get("state") == state, str(body)[:2500]
        return body

    def refresh(self):
        self.version = self.call("describe", {"view": "version"})

    def script(self, key, source, target=HOST, **extras):
        return dict(scriptVersion=1, action="execute", programId=key, language="python", target=target, source=source,
                    catalogRev=self.version["catalogRev"], rulesRev=self.version["rulesRev"],
                    apiRev=self.version["python"]["apiRev"], **extras)

    def native(self, op, **args):
        return self.call("run", dict(programVersion=1, programId=uuid4().hex, catalogRev=self.version["catalogRev"],
                                     rulesRev=self.version["rulesRev"], steps=[dict(id="s", op="manduo_"+op, args=args)],
                                     **{"return": {"$ref": "s#"}}), "succeeded")["output"]

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.p.stdin.close()
        self.p.wait(timeout=12)
        self.p.stdout.close()


def ctrl(row, action, **kwargs):
    return dict(scriptVersion=1, action=action, programId=row["programId"], runRef=row["runRef"], **kwargs)


def check_host(exe, root):
    with Client(exe, root) as c:
        assert c.version["python"]["ready"], c.version
        ops = c.call("describe", dict(view="python", symbols=["ops.manduo_connection_status"]))["operations"]
        assert len(ops) == 1 and ops[0]["effect"] == "read", ops
        assert ops[0]["requiresTarget"] == ["host", "project"]
        opened = c.call("describe", dict(view="python", symbols=["ops.manduo_open_project"]))["operations"][0]
        assert opened["requiresTarget"] == ["host"]
        rows, cursor = [], None
        while True:
            args = dict(view="python", limit=20)
            if cursor:
                args["cursor"] = cursor
            page = c.call("describe", args)
            rows.extend(page["operations"])
            cursor = page.get("nextCursor")
            if not cursor:
                break
        assert len({row["operationId"] for row in rows}) == len(rows) and rows
        schemas, cursor = {}, None
        while True:
            args = dict(view="schema", limit=20)
            if cursor:
                args["cursor"] = cursor
            page = c.call("describe", args)
            for row in page["operations"]:
                schemas[row["operationId"]] = row["inputSchema"]
            cursor = page.get("nextCursor")
            if not cursor:
                break

        def sample(schema):
            if not isinstance(schema, dict) or not schema:
                return {}
            if "const" in schema:
                return schema["const"]
            if "enum" in schema:
                return schema["enum"][0]
            if "default" in schema:
                return schema["default"]
            for key in ("oneOf", "anyOf"):
                if key in schema:
                    chosen = schema[key][0]
                    merged = {k: v for k, v in schema.items() if k not in ("oneOf", "anyOf")}
                    if isinstance(chosen, dict):
                        if "required" in chosen:
                            merged["required"] = list(dict.fromkeys(list(merged.get("required", [])) + list(chosen["required"])))
                        if "properties" in chosen:
                            merged.setdefault("properties", {}).update(chosen["properties"])
                        if "type" in chosen and "type" not in merged:
                            merged["type"] = chosen["type"]
                    return sample(merged)
            kind = schema.get("type")
            if isinstance(kind, list):
                kind = next((item for item in kind if item != "null"), kind[0])
            if kind == "object" or "properties" in schema:
                props = schema.get("properties", {})
                return {name: sample(props.get(name, {})) for name in schema.get("required", [])}
            if kind == "array":
                count = max(int(schema.get("minItems", 0)), 0)
                return [sample(schema.get("items", {})) for _ in range(count)]
            if kind == "integer":
                return int(schema.get("minimum", 1 if schema.get("exclusiveMinimum") is not None else 0))
            if kind == "number":
                return float(schema.get("minimum", 1))
            if kind == "boolean":
                return False
            if kind == "string":
                return "x"
            return {}

        missing_ws = c.call("read", c.script("bad-ws", STATUS, {"kind": "workspace", "id": "missing"}), "failed")["error"]
        assert missing_ws["code"] == "TARGET_MISMATCH" and missing_ws["message"]
        json_missing = c.call("read", dict(programVersion=1, catalogRev=c.version["catalogRev"],
                                           rulesRev=c.version["rulesRev"], programId="need-json",
                                           steps=[dict(id="s", op="manduo_project_status", args={})],
                                           **{"return": {"$ref": "s#"}}), "failed")["error"]
        assert json_missing["code"] == "PROJECT_REQUIRED" and json_missing["message"]
        py_missing = c.call("read", c.script("need-py", PRE+"return_result(ops.manduo_project_status())",
                                            {"kind": "project", "id": "PY31"}), "failed")["error"]
        assert py_missing["code"] == "PROJECT_REQUIRED" and py_missing["message"]
        sample_check = c.script("py-check-host", STATUS)
        c.call("check", sample_check, "checked")
        assert not (root/"manduo-python-v1.sqlite").exists()
        for op in rows:
            kinds = op["requiresTarget"]
            assert kinds and set(kinds) <= {"host", "project", "workspace"}
            args = sample(schemas[op["operationId"]])
            source = PRE + "return_result(batch([{'id':'s','op':%r,'args':%r}]))" % (op["operationId"], args)
            if "host" not in kinds:
                failed = c.call("read", c.script("host-"+op["operationId"], source, HOST), "failed")["error"]
                assert failed["code"] == "TARGET_REQUIRED" and failed["message"], (op["operationId"], failed)
            else:
                body = c.call("read", c.script("ok-"+op["operationId"], source, HOST))
                assert body.get("error", {}).get("code") != "TARGET_REQUIRED", (op["operationId"], body)
        sample = c.script("py-status", STATUS)
        c.call("check", sample, "checked")
        for v in json.loads((CONTRACTS/"python-vectors.json").read_text()):
            p = v["input"]
            if "catalogRev" in p:
                p.update(catalogRev=sample["catalogRev"], rulesRev=sample["rulesRev"])
            body = c.call(v["entry"].replace("creator_", ""), p)
            accepted = body["state"] == "succeeded" or body.get("error", {}).get("code") == "RESULT_EXPIRED"
            assert accepted == v["ok"], (v, body)
        row = c.call("read", sample, "succeeded")
        assert row["output"] == [45, "bgxiong-manduo"]
        assert c.version["python"]["workflowRev"] == c.call("describe",{"view":"workflows"})["workflowRev"]
        c.call("check", c.script("bad-window", STATUS, {"kind":"workspace","id":"PY31-missing"}), "failed")
        assert row["requestDigest"] == hashlib.sha256(json.dumps(sample, sort_keys=True,
                separators=(",", ":")).encode()).hexdigest()
        assert row == c.call("read", sample, "succeeded")
        assert c.call("read", dict(sample, source=STATUS+"\n"), "failed")["error"]["code"] == "SCRIPT_CONFLICT"
        assert c.call("read", ctrl(row, "status"), "succeeded")["output"]["result"] == row
        stale = c.call("read", dict(sample, catalogRev="old"), "failed")["error"]
        assert stale["code"] == "STALE_CATALOG" and stale["message"] and stale["nextAction"] == "describe"
        c.call("check", dict(sample, source="this is invalid /"), "failed")
        c.call("read", c.script("no-file", PRE+"return_result(open('secret'))"), "failed")
        seq = PRE + """r=batch([{'id':'s'+str(n),'op':'manduo_connection_status','args':{}} for n in range(3)])
    return_result(len(r))"""
        b = c.call("read", c.script("batch", seq), "succeeded")
        assert b["output"] == 3 and len(b["steps"]) == 3
        paused = c.call("read", c.script("pause", PAUSE, inputs={"n": 41}), "paused")
        resume = ctrl(paused, "resume", expectedRevision=paused["revision"], continuation=paused["continuation"])
        assert c.call("run", resume, "succeeded")["output"] == 42
        c.call("run", resume, "failed")
        pause2 = c.call("read", c.script("pause2", PAUSE, inputs={"n": 41}), "paused")
        c.call("run", ctrl(pause2, "cancel"), "succeeded")
        assert c.call("read", ctrl(pause2, "status"))["output"]["runState"] == "cancelled"
        page = c.call("read", c.script("paged", PRE+"return_result('剪辑'*24000)"), "succeeded")
        chunks = [page["output"]["data"]]
        while "nextCursor" in page:
            page = c.call("read", ctrl(page, "page", cursor=page["nextCursor"]), "succeeded")
            chunks.append(page["output"]["data"])
        assert len(chunks) > 2 and json.loads("".join(chunks))["output"] == "剪辑"*24000
        wf = ctrl(row, "workflow.save", name="Audit", expectedSourceDigest=row["sourceDigest"],
                  inputSchema={"type":"object"})
        wf["programId"] = "save1"
        assert c.call("run", wf, "paused")["output"]["requiresConfirmation"]
        assert c.call("describe", {"view":"workflows"})["workflows"] == []
    isolated = root/"iso-python"
    py_dir = isolated/"runtimes"/"python"/"3.12.13-20260310"
    py_dir.mkdir(parents=True)
    (isolated/"runtimes"/"active.json").write_text('{"python":"3.12.13-20260310"}', encoding="utf8")
    src_py = Path(os.environ["BGXIONG_CREATOR_DATA_ROOT"])/"runtimes"/"python"/"3.12.13-20260310"/"python.exe"
    (py_dir/"python.exe").write_bytes(src_py.read_bytes())
    iso_env = test_env(root)
    iso_env["BGXIONG_CREATOR_DATA_ROOT"] = str(isolated)
    iso_env["MANDUO_PYTHON_PREWARM"] = "0"
    with Client(exe, root, env=iso_env) as broken:
        iso = broken.call("read", broken.script("iso-fail", STATUS), "failed")["error"]
        assert iso["code"] == "ISOLATION_UNAVAILABLE" and "stage=" in iso["message"] and "exit=" in iso["message"]
        assert iso["message"]
    with Client(exe, root) as c:
        assert c.call("read", sample) == row
    with Client(exe, root, profile="lite") as c:
        c.call("read", ctrl(row, "status"), "failed")
    print("PASS public API, vectors, replay, conflict, status, scope, check, batch, checkpoint, cancellation, page, workflow guard")


def check_project(exe, root):
    project = root/"项目 样例"
    cli = exe.with_name("manduo-cli.exe")
    def command(*args, source=None):
        r = subprocess.run([cli, *args], stdout=-1, input=source, text=True, encoding="utf8",
                           env=test_env(root), timeout=25)
        return json.loads(r.stdout)
    command("create", project, "PY31")
    src = root/"审计.py"
    src.write_text(STATUS, encoding="utf8")
    assert command("api","read","--source-file",src,"--target","host","--program-id","cli-utf8")["output"][0] == 45
    assert command("api","check","--source-file","-","--target","project:PY31","--program-id","cli-check",
                   "--project",project,source=WRITE)["state"] == "checked"
    with Client(exe, root) as c:
        host_rev = c.version["catalogRev"]
        c.native("open_project", path=str(project))
        c.refresh()
        assert c.version["catalogRev"] != host_rev
        stale = dict(programVersion=1, catalogRev=host_rev, programId="stale-bound",
                     steps=[dict(id="s", op="manduo_project_status", args={})], **{"return": {"$ref": "s#"}})
        c.p.stdin.write(json.dumps(dict(jsonrpc="2.0", id="stale", method="tools/call",
                                        params=dict(name="manduo_read", arguments=stale)))+"\n")
        c.p.stdin.flush()
        expired = json.loads(c.p.stdout.readline())
        assert expired["error"]["message"] == "STALE_CATALOG"
        assert expired["error"]["data"]["catalogRev"] == c.version["catalogRev"] and expired["error"]["data"]["message"]
        fresh = dict(stale, catalogRev=c.version["catalogRev"], programId="fresh-bound")
        assert c.call("read", fresh, "succeeded")["output"]["revision"] == 0
        wrong = c.call("run", c.script("wrong-project", WRITE, {"kind": "project", "id": "other"}), "failed")["error"]
        assert wrong["code"] == "TARGET_MISMATCH" and wrong["message"]
        rows, cursor = [], None
        while True:
            args = dict(view="python", limit=20)
            if cursor:
                args["cursor"] = cursor
            page = c.call("describe", args)
            rows.extend(page["operations"])
            cursor = page.get("nextCursor")
            if not cursor:
                break
        schemas, cursor = {}, None
        while True:
            args = dict(view="schema", limit=20)
            if cursor:
                args["cursor"] = cursor
            page = c.call("describe", args)
            for row in page["operations"]:
                schemas[row["operationId"]] = row["inputSchema"]
            cursor = page.get("nextCursor")
            if not cursor:
                break

        def sample(schema):
            if not isinstance(schema, dict) or not schema:
                return {}
            if "const" in schema:
                return schema["const"]
            if "enum" in schema:
                return schema["enum"][0]
            if "default" in schema:
                return schema["default"]
            for key in ("oneOf", "anyOf"):
                if key in schema:
                    chosen = schema[key][0]
                    merged = {k: v for k, v in schema.items() if k not in ("oneOf", "anyOf")}
                    if isinstance(chosen, dict):
                        if "required" in chosen:
                            merged["required"] = list(dict.fromkeys(list(merged.get("required", [])) + list(chosen["required"])))
                        if "properties" in chosen:
                            merged.setdefault("properties", {}).update(chosen["properties"])
                        if "type" in chosen and "type" not in merged:
                            merged["type"] = chosen["type"]
                    return sample(merged)
            kind = schema.get("type")
            if isinstance(kind, list):
                kind = next((item for item in kind if item != "null"), kind[0])
            if kind == "object" or "properties" in schema:
                props = schema.get("properties", {})
                return {name: sample(props.get(name, {})) for name in schema.get("required", [])}
            if kind == "array":
                count = max(int(schema.get("minItems", 0)), 0)
                return [sample(schema.get("items", {})) for _ in range(count)]
            if kind == "integer":
                return int(schema.get("minimum", 1 if schema.get("exclusiveMinimum") is not None else 0))
            if kind == "number":
                return float(schema.get("minimum", 1))
            if kind == "boolean":
                return False
            if kind == "string":
                return "x"
            return {}

        for op in rows:
            if "project" in op["requiresTarget"]:
                continue
            args = sample(schemas[op["operationId"]])
            source = PRE + "return_result(batch([{'id':'s','op':%r,'args':%r}]))" % (op["operationId"], args)
            failed = c.call("read", c.script("proj-"+op["operationId"], source, TARGET), "failed")["error"]
            assert failed["code"] == "TARGET_REQUIRED" and failed["message"], (op["operationId"], failed)
        c.call("check", c.script("write", WRITE, TARGET), "checked")
        c.call("read", c.script("denied", WRITE, TARGET), "failed")
        c.call("run", c.script("other", WRITE, {"kind":"project","id":"other"}), "failed")
        c.call("run", c.script("missing", WRITE.replace(", effect_id='rename'", ""), TARGET), "failed")
        paused = c.call("run", c.script("pause-before", PAUSE, TARGET, inputs={"n":1}), "paused")
        request = c.script("commit", WRITE.replace("return_result(a)", "return_result(1/0)"), TARGET)
        row = c.call("run", request, "failed")
        assert len(row["applied"]) == 1 and row["error"]["writeState"] == "committed", row
        assert c.call("run", request) == row
        resume = ctrl(paused, "resume", expectedRevision=paused["revision"], continuation=paused["continuation"])
        assert c.call("run", resume, "failed")["error"]["code"] == "STALE_CONTINUATION"
        assert c.native("project_status")["revision"] == 1
        with sqlite3.connect((project/"project.manduo").as_uri()+"?mode=ro", uri=True) as db:
            assert db.execute("select count(*) from revision where request_id='py-rename'").fetchone() == (1,)
            assert not db.execute("select name from sqlite_master where name in ('workflows','batches','checkpoints')").fetchall()
        print("PASS CLI stdin/file, target, read-only guard, write receipt, replay, project revision")
        media = root/"source.mp4"
        subprocess.run(["ffmpeg","-v","error","-f","lavfi","-i","testsrc2=size=320x180:rate=25:duration=2",
                        "-f","lavfi","-i","sine=frequency=440:sample_rate=48000:duration=2",
                        "-c:v","mpeg4","-c:a","aac","-shortest",media], check=True, timeout=20)
        c.native("import_asset", assetVersionId="testsrc", alias="input", mediaPath=str(media))
        audio = c.native("read_source_audio", assetVersionId="testsrc", durationSec=1)
        assert audio["outputPath"] == audio["artifacts"][0]["path"] and Path(audio["outputPath"]).is_file()
        spoken = c.call("read", c.script("audio-py", PRE+"return_result(ops.manduo_read_source_audio(assetVersionId='testsrc', durationSec=1))", TARGET), "succeeded")["output"]
        assert spoken["outputPath"] == spoken["artifacts"][0]["path"] and Path(spoken["outputPath"]).is_file()
        native_fail = c.call("read", c.script("audio-miss", PRE+"return_result(ops.manduo_read_source_audio(assetVersionId='missing', durationSec=1))", TARGET), "failed")["error"]
        assert native_fail["code"] == "NATIVE_ERROR" and native_fail["message"] and native_fail.get("native")
        leaked = json.dumps(native_fail["native"])
        assert "mediaPath" not in leaked and '"path"' not in leaked
        conn = c.call("read", c.script("conn", PRE+"return_result(ops.manduo_connection_status())", TARGET), "succeeded")["output"]
        assert conn["binding"]["kind"] == "project" and "path" not in conn
        source = PRE + """s=review.sheet([{'assetVersionId':'testsrc','frame':5},{'assetVersionId':'bad','frame':1}])
    return_result(s)"""
        row = c.call("read", c.script("sheet", source, TARGET), "succeeded")
        assert [v["available"] for v in row["output"]["cells"]] == [True,False], row
        assert c.last["content"][1]["mimeType"] == "image/jpeg"
        source = source.replace("return_result(s)", "return_result(review.frame(s['sheetRef'],0))")
        detail = c.call("read", c.script("detail", source, TARGET), "succeeded")
        assert detail["output"]["frame"] == 5
        assert len(c.last["content"])==3 and c.last["content"][2]["mimeType"] == "image/png"
        import base64
        original = base64.b64decode(c.last["content"][2]["data"])
        assert hashlib.sha256(original).hexdigest() == detail["output"]["sha256"]
        c.native("read_source_frames", assetVersionId="testsrc", frames=[5], returnInline=True, format="png", maxDimension=1920)
        assert original == base64.b64decode(c.last["content"][1]["data"])
        print("PASS real numbered sheet, unavailable cell, full frame")
        rev = c.native("project_status")["revision"]
        for label, event, committed in [("admit","insert on batches",False),("record","update of result on batches",True)]:
            db = sqlite3.connect(root/"manduo-python-v1.sqlite")
            db.execute(f"create trigger fault before {event} begin select raise(abort,'fault'); end")
            db.commit()
            code = WRITE.replace("expectedRevision=0",f"expectedRevision={rev}").replace("py-rename","py-"+label).replace("PY31 clean",label)
            fault = c.script("fault-"+label,code,TARGET)
            failure = c.call("run",fault,"unknown" if committed else "failed")
            db.execute("drop trigger fault")
            db.commit()
            db.close()
            assert failure==c.call("run",fault)
            if committed:
                assert failure["error"]["writeState"]=="unknown"
                rev += 1
            assert c.native("project_status")["revision"]==rev
        print("PASS refused before dispatch, unknown after native commit, retry never resubmits")


if __name__ == "__main__":
    exe, root = map(lambda path: Path(path).resolve(), sys.argv[1:3])
    root.mkdir(parents=True, exist_ok=False)
    if len(sys.argv) == 3 or "host" in sys.argv:
        check_host(exe, root)
    if len(sys.argv) == 3 or "project" in sys.argv:
        check_project(exe, root)
