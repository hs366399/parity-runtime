"""Finalize, compare, and document trusted ActionBaker manifest files."""

import argparse
from decimal import Decimal, InvalidOperation
import hashlib
import html
import json
import os
from pathlib import Path
import re
import sys
import tempfile


SCHEMA_VERSION = 1
HASH = "content_sha256"
ACTION_ID = re.compile(r"[a-z][a-z0-9]*(?:_[a-z0-9]+)*(?:\.[a-z][a-z0-9]*(?:_[a-z0-9]+)*)+")
CONTRACT_FIELDS = ("arguments", "result", "semantic", "risk")
REQUIRED_ACTION = {"id", "schema_revision", "description", "risk", "arguments", "result"}


def unique_object(pairs):
    value = {}
    for key, item in pairs:
        if key in value:
            raise ValueError("duplicate JSON key")
        value[key] = item
    return value


def reject_constant(_):
    raise ValueError("nonfinite JSON number")


def load(path):
    return json.loads(path.read_text(encoding="utf-8"), parse_float=Decimal,
                      parse_constant=reject_constant, object_pairs_hook=unique_object)


def decimal_text(value):
    if not value.is_finite():
        raise ValueError("nonfinite JSON number")
    if value.is_zero():
        return "0"
    sign, digits, exponent = value.as_tuple()
    significant = "".join(map(str, digits)).rstrip("0")
    adjusted = len(digits) + exponent - 1
    point = adjusted + 1
    if -6 <= adjusted < 21:
        if point <= 0:
            text = "0." + "0" * -point + significant
        elif point < len(significant):
            text = significant[:point] + "." + significant[point:]
        else:
            text = significant.ljust(point, "0")
    else:
        mantissa = significant[0] + ("." + significant[1:] if len(significant) > 1 else "")
        text = f"{mantissa}e{adjusted}"
    return ("-" if sign else "") + text


def canonical_text(value):
    if isinstance(value, dict):
        return "{" + ",".join(canonical_text(key) + ":" + canonical_text(value[key])
                              for key in sorted(value)) + "}"
    if isinstance(value, list):
        return "[" + ",".join(map(canonical_text, value)) + "]"
    if type(value) in (int, Decimal):
        return decimal_text(Decimal(value))
    return json.dumps(value, ensure_ascii=False, allow_nan=False, separators=(",", ":"))


def canonical_bytes(value):
    return (canonical_text(value) + "\n").encode("utf-8")


def manifest_payload(value):
    if not isinstance(value, dict) or not isinstance(value.get("actions"), list):
        raise ValueError("manifest must contain an actions array")
    actions = {}
    for supplied in value["actions"]:
        if not isinstance(supplied, dict):
            raise ValueError("invalid action descriptor")
        # Live availability is not part of the static contract or its digest.
        action = {k: v for k, v in supplied.items() if k != "availability"}
        if (not REQUIRED_ACTION <= action.keys() or action.keys() - REQUIRED_ACTION - {"semantic"}
                or not isinstance(action["id"], str)
                or len(action["id"]) > 64 or not ACTION_ID.fullmatch(action["id"])
                or type(action["schema_revision"]) is not int
                or not 1 <= action["schema_revision"] <= 0xffffffff
                or not isinstance(action["description"], str)
                or action["risk"] not in ("read", "mutate_reversible", "mutate_destructive", "external_effect")
                or not isinstance(action["arguments"], list)
                or not isinstance(action["result"], dict)
                or ("semantic" in action and not isinstance(action["semantic"], dict))):
            raise ValueError("invalid action descriptor")
        if action["id"] in actions:
            raise ValueError("duplicate action ID")
        actions[action["id"]] = action
    return {"schema_version": SCHEMA_VERSION, "actions": [actions[key] for key in sorted(actions)]}


def finalized(payload):
    return {**payload, HASH: hashlib.sha256(canonical_bytes(payload)).hexdigest()}


def verify(value):
    if (not isinstance(value, dict) or value.keys() != {"schema_version", "actions", HASH}
            or type(value["schema_version"]) is not int or value["schema_version"] != SCHEMA_VERSION):
        raise ValueError("unsupported or missing manifest schema version")
    expected = finalized(manifest_payload(value))
    if value[HASH] != expected[HASH]:
        raise ValueError("manifest content digest mismatch")
    return expected


def compatibility(baseline, candidate):
    before = {action["id"]: action for action in baseline["actions"]}
    after = {action["id"]: action for action in candidate["actions"]}
    changes = []
    for action_id in sorted(before.keys() | after.keys()):
        if action_id not in before:
            changes.append(("additive", action_id, "action added"))
            continue
        if action_id not in after:
            changes.append(("breaking", action_id, "action removed"))
            continue
        old, new = before[action_id], after[action_id]
        for key in CONTRACT_FIELDS:
            if canonical_text(old.get(key)) != canonical_text(new.get(key)):
                changes.append(("breaking", action_id, key))
        if old["schema_revision"] != new["schema_revision"]:
            change = "breaking" if new["schema_revision"] < old["schema_revision"] else "metadata"
            changes.append((change, action_id, "schema revision"))
        if old["description"] != new["description"]:
            changes.append(("editorial", action_id, "description"))
    return changes


def prose(value):
    if not isinstance(value, str):
        raise ValueError("expected manifest text")
    text = html.escape(" ".join(value.split()), quote=False)
    return re.sub(r"([\\`*_{}\[\]()|~#+!-])", r"\\\1", text)


def type_text(spec):
    if not isinstance(spec, dict) or not isinstance(spec.get("kind"), str):
        raise ValueError("invalid manifest type kind")
    kind = spec["kind"]
    if kind == "list":
        return "list of " + type_text(spec["items"])
    if kind == "optional":
        return "optional " + type_text(spec["value"])
    if kind == "enum":
        return f'{spec["id"]} ({", ".join(spec["symbols"])})'
    if kind == "record":
        fields = ", ".join(f'{field["name"]} ({type_text(field["type"])})' for field in spec["fields"])
        return f'{spec["id"]} record' + (f" with {fields}" if fields else "")
    return kind


def reference(manifest):
    lines = ["# Action reference", "", f'Manifest schema {SCHEMA_VERSION}', "",
             f'Content SHA-256 `{manifest[HASH]}`']
    for action in manifest["actions"]:
        lines.extend(("", f'## `{action["id"]}`', "", prose(action["description"]), "",
                      f'- Risk class `{action["risk"]}`',
                      f'- Schema revision {action["schema_revision"]}',
                      f'- Result {prose(type_text(action["result"]))}'))
        if "semantic" in action:
            semantic = action["semantic"]
            lines.append(f'- Semantic {prose(semantic["kind"])}')
            if semantic.get("file_extensions"):
                lines.append('- File extensions ' + prose(", ".join(semantic["file_extensions"])))
        for parameter in action["arguments"]:
            label = f'- Parameter {prose(parameter["name"])} ({prose(type_text(parameter["type"]))})'
            if "range" in parameter:
                bounds = parameter["range"]
                label += f' from {canonical_text(bounds["minimum"])} to {canonical_text(bounds["maximum"])} inclusive'
            lines.append(label)
    return ("\n".join(lines) + "\n").encode("utf-8")


def write_atomic(path, data):
    staging = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as stream:
            staging = Path(stream.name)
            stream.write(data)
        os.replace(staging, path)
    finally:
        if staging is not None:
            staging.unlink(missing_ok=True)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    finalize = commands.add_parser("finalize")
    finalize.add_argument("payload", type=Path)
    finalize.add_argument("manifest", type=Path)
    finalize.add_argument("reference", type=Path)
    diff = commands.add_parser("diff")
    diff.add_argument("baseline", type=Path)
    diff.add_argument("candidate", type=Path)
    args = parser.parse_args(argv)

    try:
        if args.command == "finalize":
            source = load(args.payload)
            if not isinstance(source, dict) or source.keys() != {"actions"}:
                raise ValueError("expected native ActionBaker payload")
            manifest = finalized(manifest_payload(source))
            manifest_bytes, reference_bytes = canonical_bytes(manifest), reference(manifest)
            write_atomic(args.reference, reference_bytes)
            write_atomic(args.manifest, manifest_bytes)
            return 0
        changes = compatibility(verify(load(args.baseline)), verify(load(args.candidate)))
        for kind, action, field in changes:
            print(f"{kind}: {action}: {field}")
        if not changes:
            print("No action contract changes.")
        return int(any(kind == "breaking" for kind, _, _ in changes))
    except (OSError, ValueError, InvalidOperation, KeyError, TypeError, RecursionError) as error:
        print(f"Action manifest error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
