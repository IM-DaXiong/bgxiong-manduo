"""Win32 acceptance for T20/T21/T36. Requires pywin32, Pillow, and an interactive
session with the real runtime registry. Uses isolated Win32 desktops and temporary
projects. Exercises the real system clipboard and restores previous plain text.
Run from the Manduo root with <runtime> <evidence-dir> --clipboard.
"""

import ctypes
import json
import os
import shutil
import subprocess as sp
import sys
import tempfile
import time
import traceback
import urllib.error
import urllib.request
import uuid
from pathlib import Path

import pywintypes as pyw
import win32api as wa
import win32clipboard as cb
import win32con as wc
import win32event as we
import win32gui as wg
import win32process as wp
import win32service as ws
import win32ui as wu
from PIL import Image


def snapshot(hwnd, out):
    left, top, right, bottom = wg.GetWindowRect(hwnd)
    w, ht = right - left, bottom - top
    dc = wg.GetWindowDC(hwnd)
    src = wu.CreateDCFromHandle(dc)
    dst = src.CreateCompatibleDC()
    bmp = wu.CreateBitmap()
    bmp.CreateCompatibleBitmap(src, w, ht)
    dst.SelectObject(bmp)
    assert ctypes.windll.user32.PrintWindow(
        ctypes.c_void_p(int(hwnd)), ctypes.c_void_p(dst.GetSafeHdc()), 2
    )
    im = Image.frombuffer("RGB", (w, ht), bmp.GetBitmapBits(True), "raw", "BGRX", 0, 1)
    im.save(out)
    dst.DeleteDC()
    src.DeleteDC()
    wg.ReleaseDC(hwnd, dc)
    wg.DeleteObject(bmp.GetHandle())
    return im


def sandbox():
    desktop_id = "ManduoUI" + uuid.uuid4().hex
    desktop = ws.CreateDesktop(desktop_id, 0, wc.GENERIC_ALL, None)
    startup = wp.STARTUPINFO()
    startup.lpDesktop = "winsta0\\" + desktop_id
    return desktop, startup


def windows(desktop, pid=None):
    try:
        return [
            h
            for h in desktop.EnumDesktopWindows()
            if wg.IsWindowVisible(h)
            and (pid is None or wp.GetWindowThreadProcessId(h)[1] == pid)
        ]
    except pyw.error:
        return []


def dialog(runtime, root, theme, out):
    root.mkdir()
    proj = root / "工程 接入"
    registry = root / "BGXiong/runtime-registry.json"
    registry.parent.mkdir()
    shutil.copyfile(
        Path(os.getenv("LOCALAPPDATA")) / "BGXiong/runtime-registry.json", registry
    )
    skin = root / "skin.json"
    if theme == "light":
        import re

        ui = Path("../bgxiong-ai-story/ui/src")
        mapping = (
            (ui / "theme/ThemeProvider.tsx")
            .read_text(encoding="utf-8")
            .split("const manduoThemeTokens = {")[1]
            .split("};")[0]
        )
        css = (
            (ui / "index.css")
            .read_text(encoding="utf-8")
            .split('[data-theme="light"] {')[1]
            .split("}")[0]
        )
        values = dict(re.findall(r"--([\w-]+):\s*([^;]+);", css))

        def col(key):
            v = values.get(key, "var(--surface)")
            if v.startswith("var("):
                return col(v[6:-1])
            if v.startswith("rgba"):
                r, g, b, a = map(float, v[5:-1].split(","))
                return "#%02x%02x%02x%02x" % (round(a * 255), int(r), int(g), int(b))
            return v

        tokens = {k: col(v) for k, v in re.findall(r'(\w+): "([\w-]+)"', mapping)}
        assert len(tokens) > 25
        skin.write_text(
            json.dumps(
                dict(schemaVersion=1, skinId="bgxiong-light", revision=2, tokens=tokens)
            )
        )
    env = dict(
        os.environ,
        MANDUO_TEST_ROOT=str(root),
        LOCALAPPDATA=str(root),
        APPDATA=str(root),
        MANDUO_SKIN_CACHE=str(skin),
        SDL_AUDIODRIVER="dummy",
        QT_QUICK_BACKEND="software",
        QT_QPA_PLATFORM="windows",
        QT_SCALE_FACTOR="1",
        QT_ENABLE_HIGHDPI_SCALING="0",
        QT_FONT_DPI="96",
    )
    for k in (
        "MANDUO_HOST_SKIN",
        "MANDUO_SKILLS_DIR",
        "MANDUO_ANY2TEXT",
        "BGXIONG_CREATOR_CLI",
        "BGXIONG_CREATOR_DATA_ROOT",
        "BGXIONG_RUNTIME_REGISTRY",
    ):
        env.pop(k, None)
    doc = dict(
        jsonrpc="2.0",
        id=1,
        method="tools/call",
        params=dict(
            name="manduo_create_project",
            arguments=dict(path=str(proj), name="Agent QA", projectId="agent-ui"),
        ),
    )
    mcp = runtime / "manduo-mcp.exe"
    mk = sp.run(
        [mcp],
        input=(
            json.dumps(dict(id=0, jsonrpc="2.0", method="initialize", params={}))
            + "\n"
            + json.dumps(dict(jsonrpc="2.0", method="notifications/initialized"))
            + "\n"
            + json.dumps(doc)
            + "\n"
        ).encode(),
        capture_output=True,
        env={**env, "QT_QPA_PLATFORM": "offscreen"},
        timeout=30,
    )
    assert proj.exists(), mk.stdout[:300]

    desktop, startup = sandbox()
    app = runtime / "manduo-app.exe"
    proc, _, pid, _ = wp.CreateProcess(
        str(app),
        sp.list2cmdline([str(app), "--open", str(proj)]),
        None,
        None,
        False,
        wc.CREATE_NO_WINDOW | wc.CREATE_UNICODE_ENVIRONMENT,
        env,
        str(runtime),
        startup,
    )

    def click(x, y):
        for m in (wc.WM_MOUSEMOVE, wc.WM_LBUTTONDOWN, wc.WM_LBUTTONUP):
            wg.PostMessage(
                hwnd, m, 1 if m == wc.WM_LBUTTONDOWN else 0, wa.MAKELONG(x, y)
            )
            time.sleep(0.04)
        time.sleep(0.35)

    hwnd = None
    try:
        for _ in range(250):
            if wp.GetExitCodeProcess(proc) != 259:
                break
            hwnd = next(
                (
                    h
                    for h in windows(desktop, pid)
                    if wg.GetWindowRect(h)[2] - wg.GetWindowRect(h)[0] > 800
                ),
                None,
            )
            if hwnd:
                break
            time.sleep(0.1)
        assert hwnd, (
            wp.GetExitCodeProcess(proc),
            [wg.GetWindowRect(h) for h in windows(desktop, pid)],
        )
        time.sleep(1.2)
        wg.ShowWindow(hwnd, wc.SW_RESTORE)
        wg.MoveWindow(hwnd, 0, 0, 1280, 800, True)
        time.sleep(0.8)
        print("win", wg.GetWindowRect(hwnd))
        interact(hwnd, desktop, pid, root, theme, env, mcp, proj, out, click)
    finally:
        if hwnd:
            wg.PostMessage(hwnd, wc.WM_CLOSE, 0, 0)
        if we.WaitForSingleObject(proc, 6000) != 0:
            wa.TerminateProcess(proc, 1)
        desktop.CloseDesktop()


def interact(hwnd, desktop, pid, root, theme, env, mcp, proj, out, click):
    def snap(tag):
        return snapshot(hwnd, out / (tag + ".png"))

    cb.OpenClipboard()
    try:
        prev = (
            cb.GetClipboardData(wc.CF_UNICODETEXT)
            if cb.IsClipboardFormatAvailable(wc.CF_UNICODETEXT)
            else None
        )
    finally:
        cb.CloseClipboard()
    last = None

    def grab(x, y):
        nonlocal last
        before = cb.GetClipboardSequenceNumber()
        click(x, y)
        for _ in range(30):
            if cb.GetClipboardSequenceNumber() != before:
                break
            time.sleep(0.1)
        assert cb.GetClipboardSequenceNumber() != before, (x, y, "no clipboard change")
        last = cb.GetClipboardSequenceNumber()
        cb.OpenClipboard()
        try:
            return cb.GetClipboardData(wc.CF_UNICODETEXT)
        finally:
            cb.CloseClipboard()

    def config():
        raw = grab(845, 645)
        return json.loads(raw)["mcpServers"]["bgxiong-manduo"]

    def request(i, method, params):
        return dict(id=i, jsonrpc="2.0", method=method, params=params)

    def tool(i, name, **args):
        return request(i, "tools/call", dict(name="manduo_" + name, arguments=args))

    def unpack(r):
        return json.loads(r["result"]["content"][0]["text"])

    mat = root / "资料 样片"
    mat.mkdir()
    (mat / "说明.txt").write_text("接入测试", encoding="utf-8")

    def test():
        click(1111, 24)

        click(866, 255)
        for _ in range(40):
            d = next(
                (h for h in windows(desktop, pid) if wg.GetClassName(h) == "#32770"),
                None,
            )
            if d:
                break
            time.sleep(0.1)
        assert d
        time.sleep(1.6)

        def enum(h, _):
            if wg.GetClassName(h) == "Edit" and wg.GetDlgCtrlID(h) == 1152:
                wg.SendMessage(h, wc.WM_SETTEXT, 0, str(mat))

        wg.EnumChildWindows(d, enum, None)
        wg.PostMessage(wg.GetDlgItem(d, 1), wc.BM_CLICK, 0, 0)
        for _ in range(100):
            if not wg.IsWindow(d):
                break
            time.sleep(0.1)
        assert not wg.IsWindow(d), "picker still open"
        time.sleep(0.7)

        reqs = [
            request(
                1,
                "initialize",
                dict(
                    protocolVersion="2025-06-18",
                    capabilities={},
                    clientInfo=dict(name="agent-ui", version="1"),
                ),
            ),
            request(2, "tools/list", {}),
            tool(3, "triage_folder", folderPath=str(mat)),
            tool(4, "triage_folder", folderPath=str(root)),
        ]
        for x, profile in [(810, "standard"), (884, "full"), (747, "lite")]:
            click(x, 203)
            c = config()
            assert Path(c["command"]) == mcp
            assert c["args"] == [
                "--profile",
                profile,
                "--allow-dir",
                str(proj),
                "--allow-dir",
                str(mat),
            ], c["args"]
            p = sp.run(
                [c["command"], *c["args"]],
                input=("\n".join(map(json.dumps, reqs)) + "\n").encode(),
                capture_output=True,
                timeout=20,
                env={**env, "QT_QPA_PLATFORM": "offscreen"},
            )
            replies = [json.loads(line) for line in p.stdout.splitlines()]
            assert unpack(replies[2]).get("ok"), unpack(replies[2]).get("code")
            assert unpack(replies[3]).get("code") == "directory_not_authorized"
            print(
                theme,
                profile,
                len(replies[1]["result"]["tools"]),
                "stdio allowed/denied ok",
            )
        snap(theme + "-stdio")
        handoff = grab(416, 645)
        assert "bgxiong-manduo" in handoff and "lite" in handoff
        cmd = grab(708, 645)
        assert "--http --port 0" in cmd and str(mat) in cmd and str(proj) in cmd
        click(838, 434)
        time.sleep(0.9)

        c = config()
        assert c["url"].startswith("http://127.0.0.1:") and c["headers"][
            "Authorization"
        ].startswith("Bearer ")
        assert "•" not in c["headers"]["Authorization"]

        def rpc(req, headers):
            r = urllib.request.Request(
                c["url"],
                json.dumps(req).encode(),
                {"Content-Type": "application/json", **headers},
            )
            with urllib.request.urlopen(r, timeout=5) as response:
                return json.load(response)

        try:
            rpc(reqs[0], {})
        except urllib.error.HTTPError as e:
            assert e.code == 401
        else:
            raise AssertionError("unauthorized HTTP allowed")
        replies = [rpc(req, c["headers"]) for req in reqs]
        assert unpack(replies[2]).get("ok")
        assert unpack(replies[3]).get("code") == "directory_not_authorized"
        print(
            theme, "HTTP", len(replies[1]["result"]["tools"]), "401/allowed/denied ok"
        )
        snap(theme + "-http")
        handoff = grab(412, 645)
        assert "HTTP" in handoff and "令牌" in handoff
        click(891, 158)
        click(1111, 24)
        assert config() == c
        click(857, 433)
        time.sleep(0.7)
        try:
            rpc(reqs[0], c["headers"])
        except urllib.error.URLError:
            pass
        else:
            raise AssertionError("HTTP still serving")
        print(theme, "stop OK")
        mat.rename(root / "removed")
        click(810, 203)
        snap(theme + "-error")
        click(872, 380)
        restored = json.loads(grab(842, 631))["mcpServers"]["bgxiong-manduo"]
        assert restored["args"] == ["--profile", "standard", "--allow-dir", str(proj)]
        print(theme, "invalid path removed, copy restored")

    try:
        test()
    finally:
        if last and cb.GetClipboardSequenceNumber() == last:
            cb.OpenClipboard()
            try:
                cb.EmptyClipboard()
                if prev is not None:
                    cb.SetClipboardText(prev, wc.CF_UNICODETEXT)
            finally:
                cb.CloseClipboard()


def handoff(runtime, root):
    """Runs in a separate Win32 desktop. MCP starts headless, the editor must be visible."""
    mcp = runtime / "manduo-mcp.exe"
    root = Path(os.environ["MANDUO_TEST_ROOT"])
    os.environ.update(LOCALAPPDATA=str(root), APPDATA=str(root))
    proj = root / "交接 新工程"
    p = sp.Popen(
        [mcp, "--allow-dir", root], stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.DEVNULL
    )

    def rpc(method, params):
        p.stdin.write(
            (
                json.dumps(dict(jsonrpc="2.0", id=1, method=method, params=params))
                + "\n"
            ).encode()
        )
        p.stdin.flush()
        reply = json.loads(p.stdout.readline())
        return reply["result"]

    def tool(tool, **args):
        reply = json.loads(
            rpc("tools/call", dict(name="manduo_" + tool, arguments=args))["content"][
                0
            ]["text"]
        )
        print(
            tool,
            reply.get("sequenceId"),
            reply.get("pid"),
            reply.get("code"),
            flush=True,
        )
        return reply

    rpc("initialize", {})
    assert not tool("list_workspaces")["workspaces"], "other test windows active"
    assert tool("create_project", path=str(proj), name="Handoff", projectId="handoff")[
        "ok"
    ]
    assert (
        tool("open_in_editor", launchIfClosed=False)["code"] == "no_running_workspace"
    )
    seq = tool(
        "sequence",
        action="new",
        expectedRevision=0,
        requestId="qa-new",
        name="QA Alternate",
        sequenceId="seq-1",
        width=720,
        height=1280,
        fpsNum=30,
        fpsDen=1,
    )["sequenceId"]
    r = tool("open_in_editor", sequenceId=seq)
    assert r["ok"] and r["launched"] and r["sequenceId"] == seq
    time.sleep(1)
    row = tool("list_workspaces")["workspaces"][0]
    assert (
        row["sequenceId"] == seq
        and row["projectId"] == "handoff"
        and row["revision"] == 1
    )
    a = tool("open_in_editor", sequenceId="seq-1", launchIfClosed=False)
    assert (
        a["ok"]
        and not a["launched"]
        and a["workspaceId"] == r["workspaceId"]
        and a["sequenceId"] == "seq-1"
    )
    assert not tool("open_in_editor", sequenceId="wrong")["ok"]
    b = tool("open_in_editor", sequenceId=seq, launchIfClosed=False)
    assert b["sequenceId"] == seq and b["pid"] == r["pid"]
    print("PASS", flush=True)

    p.stdin.close()
    p.wait(timeout=8)


def verify_handoff(runtime, root, out):
    root.mkdir()
    desktop, startup = sandbox()
    env = dict(
        os.environ,
        MANDUO_TEST_ROOT=str(root),
        MANDUO_SKIN_CACHE=str(root / "skin.json"),
        SDL_AUDIODRIVER="dummy",
        QT_QUICK_BACKEND="software",
        QT_QPA_PLATFORM="offscreen",
        QT_ENABLE_HIGHDPI_SCALING="0",
        QT_SCALE_FACTOR="1",
        QT_FONT_DPI="96",
    )
    proc, _, _, _ = wp.CreateProcess(
        sys.executable,
        sp.list2cmdline(
            [
                sys.executable,
                str(Path(__file__).resolve()),
                str(runtime),
                str(root),
                "--worker",
            ]
        ),
        None,
        None,
        False,
        wc.CREATE_NO_WINDOW | wc.CREATE_UNICODE_ENVIRONMENT,
        env,
        str(root),
        startup,
    )
    try:
        assert we.WaitForSingleObject(proc, 45000) == 0
        print((root / "worker.log").read_text(encoding="utf-8"))
        visible = [
            h
            for h in windows(desktop)
            if wg.GetWindowRect(h)[2] - wg.GetWindowRect(h)[0] > 800
        ]
        assert len(visible) == 1
        hwnd = visible[0]
        wg.ShowWindow(hwnd, wc.SW_RESTORE)
        wg.MoveWindow(hwnd, 0, 0, 1280, 800, True)
        time.sleep(0.7)
        snapshot(hwnd, out / "handoff.png")
        assert wp.GetExitCodeProcess(proc) == 0
    finally:
        for w in windows(desktop):
            wg.PostMessage(w, wc.WM_CLOSE, 0, 0)
        for _ in range(60):
            if not windows(desktop):
                break
            time.sleep(0.1)
        desktop.CloseDesktop()


def main():
    ctypes.windll.user32.SetProcessDPIAware()
    runtime, out = [Path(x).resolve() for x in sys.argv[1:3]]
    if sys.argv[-1] == "--worker":
        with (out / "worker.log").open("w", encoding="utf-8") as log:
            sys.stdout = sys.stderr = log
            try:
                handoff(runtime, out)
            except Exception:
                traceback.print_exc()
                sys.exit(1)
        return
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(
        prefix="agent-", dir="build", ignore_cleanup_errors=True
    ) as tmp:
        root = Path(tmp).resolve()
        if "--clipboard" in sys.argv and sys.argv[-1] in ("dark", "light"):
            dialog(runtime, root / sys.argv[-1], sys.argv[-1], out)
            return
        verify_handoff(runtime, root / "launch", out)
        if "--clipboard" in sys.argv:
            # Each Qt window runs on a distinct desktop with isolated Win32 state.
            for theme in ("dark", "light"):
                sp.run(
                    [
                        sys.executable,
                        "-X",
                        "utf8",
                        "-u",
                        __file__,
                        runtime,
                        out,
                        "--clipboard",
                        theme,
                    ],
                    check=True,
                    timeout=150,
                )


if __name__ == "__main__":
    main()
