"""Real MCP regression. Supply the unmodified EP42 source and existing test_reference_breakdown fixtures."""
import hashlib
import json
import sys
from pathlib import Path

from test_reference_breakdown import McpClient

HARD = [77, 105, 168, 217, 259, 347, 451, 488, 578]
ZOOM = [(388, 387, 390), (454, 453, 456), (459, 458, 461), (464, 463, 466), (469, 468, 471)]


def collect(exe, sample, fixtures, out):
    assert hashlib.sha256(sample.read_bytes()).hexdigest() == "82654596476e99269dc1230628b1c2a2694e99373b33f251304a64ed55bfafa9"
    out.mkdir(parents=True, exist_ok=False)
    c = McpClient(str(exe))
    try:
        project = out / "project"
        assert c.operation("manduo_create_project", {"path": str(project), "projectId": "zoom"})["ok"]
        results = {}
        sources = {"ep42": sample, **{k: fixtures / f"{k}_24.mp4"
                                      for k in ("rgb_same_luma", "flash", "dissolve")}}
        for key, path in sources.items():
            assert c.operation("manduo_import_asset", {"assetVersionId": key, "mediaPath": str(path), "alias": key})["ok"]
            result = c.operation("manduo_detect_cuts", {"assetVersionId": key, "threshold": 0.35})
            assert result["ok"] and result["revisionUnchanged"], result
            results[key] = result
        started = c.operation("manduo_shot_analysis_start", {"requestId": "zoom", "items": [
            {"assetVersionId": "ep42", "itemId": "ep42", "includeAudio": False, "includeEvents": False}]})
        assert started["ok"], started
        for view in ("shots", "candidates"):
            page = c.operation("manduo_shot_analysis_read", {"analysisRef": started["analysisRef"],
                                                        "revision": 1, "view": view, "limit": 100})
            assert page["ok"] and len(page["items"]) == page["total"], page
            results[view] = page["items"]
        (out / "analysis.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
        return results
    finally:
        c.close()


def verify(r):
    def cuts(name):
        return [(x["sourceFrame"], x["type"]) for x in r[name]["candidates"]]

    assert cuts("ep42") == [(n, "hard") for n in HARD], cuts("ep42")
    assert [(s["inFrame"], s["outFrame"]) for s in r["shots"]] == list(zip([0] + HARD, HARD + [662]))
    assert [(s["frame"], s["transitionStartFrame"], s["transitionEndFrame"])
            for s in r["candidates"] if s["type"] == "dissolve"] == ZOOM, r["candidates"]
    assert cuts("rgb_same_luma") == [(24, "hard"), (48, "hard")]
    assert not cuts("flash")
    assert [(x["sourceFrame"], x["type"]) for x in r["flash"]["lowConfidenceCandidates"]] == [(24, "flash_candidate")]
    assert cuts("dissolve") == [(30, "dissolve")]
    d = r["dissolve"]["candidates"][0]
    assert (d["transitionStartFrame"], d["transitionEndFrame"]) == (25, 36)


if __name__ == "__main__":
    verify(collect(*(Path(p).resolve() for p in sys.argv[1:])))
    print("PASS EP42: 9 hard cuts, 10 shots, 5 zoom candidates. Same luma, flash and dissolve unchanged.")
