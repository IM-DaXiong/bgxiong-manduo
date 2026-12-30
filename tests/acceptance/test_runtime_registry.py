#!/usr/bin/env python3
"""Verify RuntimeRegistry auto-discovery and BGXIONG_DISABLE_RUNTIME_REGISTRY=1 isolation."""
from __future__ import annotations
import json, os, subprocess, sys, tempfile
from pathlib import Path

def main() -> int:
    cli = Path(sys.argv[1]).resolve()
    any_exe = Path(sys.argv[2]).resolve()
    with tempfile.TemporaryDirectory(prefix="manduo-reg-") as raw:
        reg = Path(raw) / "runtime-registry.json"
        reg.write_text(json.dumps({
            "schema": "bgxiong-runtime-registry/v1",
            "any2text": {"exe": str(any_exe), "version": "test"},
        }), encoding="utf-8")

        base = os.environ.copy()
        for k in ("MANDUO_ANY2TEXT", "BGXIONG_CREATOR_CLI", "BGXIONG_CREATOR_DATA_ROOT", "BGXIONG_DISABLE_RUNTIME_REGISTRY"):
            base.pop(k, None)
        base["BGXIONG_RUNTIME_REGISTRY"] = str(reg)

        # 1) Auto-discovery succeeds without MANDUO_ANY2TEXT
        p_ok = subprocess.run([str(cli), "call", "manduo_asr_models", "-", "-"], input="{}",
                              capture_output=True, text=True, encoding="utf-8", cwd=str(cli.parent), env=base)
        r_ok = json.loads(p_ok.stdout)
        assert r_ok.get("ok") is True and len(r_ok.get("models", [])) > 0, r_ok

        # 2) Disabled flag restores unbound behavior deterministically
        dis = dict(base, BGXIONG_DISABLE_RUNTIME_REGISTRY="1")
        p_no = subprocess.run([str(cli), "call", "manduo_asr_models", "-", "-"], input="{}",
                              capture_output=True, text=True, encoding="utf-8", cwd=str(cli.parent), env=dis)
        r_no = json.loads(p_no.stdout)
        assert r_no.get("ok") is False and r_no.get("code") == "asr_service_unavailable", r_no
        print(f"PASS test_runtime_registry: discovered {len(r_ok['models'])} models via registry; disabled cleanly")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
