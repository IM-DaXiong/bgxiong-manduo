"""Label asset IDs for an external agent without disclosing unrelated metadata.

python scripts/agent_asset_evidence.py assets page.json
Input is the operation output of manduo_list_assets (or its successful program
envelope). Pass the complete page before the client reduces it to an ID map.
The other actions accept the compact client records described in project().
"""
import argparse
import json
import sys
from pathlib import Path


def asset_ref(identifier, online):
    if not isinstance(identifier, str) or not identifier or type(online) is not bool:
        raise ValueError("Expected a non-empty assetVersionId and a boolean online flag")
    return {"assetVersionId": identifier, "online": online}


def asset_page(page):
    if not isinstance(page, dict) or page.get("ok") is False or not isinstance(page.get("items"), list):
        raise ValueError("Expected a successful asset page with items")
    fields = ("total", "offlineCount", "nextCursor", "pageOfflineAssetVersionIds")
    result = {name: page[name] for name in fields if name in page}
    total, count = result["total"], result["offlineCount"]
    if type(total) is not int or type(count) is not int or not 0 <= count <= total:
        raise ValueError("Invalid asset counts")
    cursor = result["nextCursor"]
    if cursor is not None and not isinstance(cursor, str):
        raise ValueError("Invalid asset cursor")
    items, offline = [], []
    for item in page["items"]:
        ref = asset_ref(item["assetVersionId"], item["online"])
        if item["status"] != ("online" if ref["online"] else "offline"):
            raise ValueError("Conflicting online and status fields")
        if not ref["online"]:
            offline.append(ref["assetVersionId"])
        items.append({"assetVersionId": ref["assetVersionId"], "status": item["status"], "online": ref["online"]})
    if len(items) > total or len(offline) > count or len(items) - len(offline) > total - count:
        raise ValueError("Page exceeds the filtered inventory")
    if "pageOfflineAssetVersionIds" in result and result["pageOfflineAssetVersionIds"] != offline:
        raise ValueError("Page IDs disagree with asset availability")
    return dict(result, items=items)


def project(action, value):
    """Project an asset page, a detail ID→bool map, a four-part span read,
    or timeline bounds (track, clip, asset, begin, end) from the client.
    Keep other facts from the compact timeline record unchanged.
    """
    if action == "assets":
        return asset_page(value)
    if action == "detail":
        return [asset_ref(key, online) for key, online in value.items()]
    if action == "span":
        revision, sequence_revision, tracks, refs = value
        return dict(projectRevision=revision, sequenceRevision=sequence_revision, trackIds=tracks,
                    assets=[asset_ref(key, online) for key, online in refs])
    field = {"overview": "clips", "tracks": "video", "trial": "reopened"}[action]
    return {**value, field: [dict(trackId=t, clipId=c, assetVersionId=a, begin=b, end=d)
                             for t, c, a, b, d in value[field]]}


def named_answer_schema(commands, fact_fields):
    """Create a JSON Schema for either an action request or a verified answer.

    Supply operation names and field types, never expected values. The client
    must verify the returned facts against actual receipts before accepting.
    """
    names = list(commands)
    if not names or not fact_fields:
        raise ValueError("Provide actions and named fields")
    types = {key: {"type": kind} for key, kind in fact_fields.items()}

    def branch(actions, facts, answer):
        return dict(type="object", properties=dict(actions=actions, facts=facts, answer=answer),
                    required=["actions", "facts", "answer"], additionalProperties=False)

    return {"oneOf": [
        branch({"type": "array", "items": {"enum": names}, "minItems": 1},
               {"type": "null"}, {"const": ""}),
        branch({"const": []}, {"type": "object", "properties": types,
                              "required": list(types), "additionalProperties": False},
               {"type": "string", "minLength": 1}),
    ]}


def grouped(action, value):
    """Expose the same named ID groups on both sides of the page API upgrade.

    Group only observed rows. Never infer missing IDs from global counts.
    The underlying projection checks a server-provided group before using it.
    """
    result = project(action, value)
    if action == "assets":
        items = result.pop("items")
        result["pageOfflineAssetVersionIds"] = [item["assetVersionId"] for item in items if not item["online"]]
        result["items"] = items
    elif action == "span":
        result["assetVersionIds"] = [item["assetVersionId"] for item in result["assets"]]
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("assets", "detail", "span", "overview", "tracks", "trial"))
    parser.add_argument("source", type=Path, nargs="?", help="Input JSON file (default: stdin)")
    parser.add_argument("--group-ids", action="store_true", help="Label observed offline and span IDs on old and new servers")
    options = parser.parse_args()
    try:
        incoming = json.loads(options.source.read_bytes() if options.source else sys.stdin.buffer.read())
        if options.action == "assets" and isinstance(incoming, dict) and "state" in incoming:
            if incoming["state"] != "succeeded":
                raise ValueError("No successful program output")
            incoming = incoming["output"]
        projected = (grouped if options.group_ids else project)(options.action, incoming)
    except (AttributeError, KeyError, OSError, TypeError, ValueError) as error:
        parser.error(str(error))
    sys.stdout.buffer.write(json.dumps(projected, ensure_ascii=False, separators=(",", ":")).encode() + b"\n")
