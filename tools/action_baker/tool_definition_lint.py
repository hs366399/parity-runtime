"""Lint a verified ActionBaker manifest and its author-owned tool documentation."""

import argparse
from decimal import Decimal
from pathlib import Path
import re
import sys

import action_manifest


LINT_VERSION = 1
GUI_TERMS = re.compile(
    r"(?<![a-z0-9])(?:widget|layout|toolbar|tooltip|textbox|checkbox|combobox|viewport)(?![a-z0-9])",
    re.IGNORECASE | re.ASCII,
)
INTEGER_KINDS = {
    f"{sign}{bits}": (0, 2**bits - 1) if sign == "uint" else (-2**(bits - 1), 2**(bits - 1) - 1)
    for bits in (8, 16, 32, 64) for sign in ("int", "uint")
}
FLOAT_BOUNDS = {
    "float32": Decimal.from_float(float.fromhex("0x1.fffffep127")),
    "float64": Decimal.from_float(sys.float_info.max),
}


def fields(value, required, optional, location):
    if not isinstance(value, dict) or not required <= value.keys() <= required | optional:
        raise ValueError(f"{location} has missing or unexpected fields")


def text(value, location):
    if not isinstance(value, str) or not value.strip() or not value.isprintable():
        raise ValueError(f"{location} needs plain, nonempty text")
    if GUI_TERMS.search(value):
        raise ValueError(f"{location} uses a GUI-only term")


def example_matches(value, schema):
    kind = schema["kind"]
    if kind in INTEGER_KINDS:
        minimum, maximum = INTEGER_KINDS[kind]
        return type(value) is int and minimum <= value <= maximum
    if kind in FLOAT_BOUNDS:
        return type(value) is Decimal and value.is_finite() and value.copy_abs() <= FLOAT_BOUNDS[kind]
    if kind == "bool":
        return type(value) is bool
    if kind in ("utf8_string", "path"):
        if not isinstance(value, str) or (kind == "path" and "\0" in value):
            return False
        try:
            return len(value.encode("utf-8")) <= 64 * 1024
        except UnicodeEncodeError:
            return False
    if kind == "enum":
        return value in schema["symbols"]
    if kind == "optional":
        return value is None or example_matches(value, schema["value"])
    if kind == "list":
        return isinstance(value, list) and all(
            example_matches(item, schema["items"]) for item in value
        )
    if kind == "record":
        expected = {entry["name"]: entry["type"] for entry in schema["fields"]}
        return isinstance(value, dict) and value.keys() == expected.keys() and all(
            example_matches(value[name], schema_type) for name, schema_type in expected.items()
        )
    return False


def lint_parameter(argument, documented, location):
    fields(documented, {"description", "unit", "kind"}, {"range", "choices", "example"}, location)
    text(documented["description"], f"{location} description")
    text(documented["unit"], f"{location} unit")
    schema = argument["type"]
    if documented["kind"] != schema["kind"]:
        raise ValueError(f"{location} kind does not match the generated schema")
    bounds = argument.get("range")
    if ("range" in documented) != (bounds is not None) or (
        bounds is not None
        and action_manifest.canonical_text(documented["range"]) != action_manifest.canonical_text(bounds)
    ):
        raise ValueError(f"{location} range does not match the generated schema")
    symbols = schema.get("symbols") if schema["kind"] == "enum" else None
    if ("choices" in documented) != (symbols is not None) or (
        symbols is not None and documented["choices"] != symbols
    ):
        raise ValueError(f"{location} choices do not match the generated schema")
    if "example" in documented:
        example = documented["example"]
        if not example_matches(example, schema) or (
            bounds is not None and not bounds["minimum"] <= example <= bounds["maximum"]
        ):
            raise ValueError(f"{location} example does not fit the generated schema")
    elif bounds is not None or symbols is not None:
        raise ValueError(f"{location} needs an example for its range or choices")


def lint(verified_manifest, documentation):
    fields(documentation, {"lint_version", "actions"}, set(), "tool documentation")
    if type(documentation["lint_version"]) is not int or documentation["lint_version"] != LINT_VERSION:
        raise ValueError("unsupported tool documentation lint version")
    actions = {action["id"]: action for action in verified_manifest["actions"]}
    docs = documentation["actions"]
    if not isinstance(docs, dict) or docs.keys() != actions.keys():
        raise ValueError("tool documentation action IDs do not match the generated manifest")
    for action_id, action in actions.items():
        entry = docs[action_id]
        fields(entry, {"schema_revision", "preconditions", "side_effects", "parameters"}, set(), action_id)
        if type(entry["schema_revision"]) is not int or entry["schema_revision"] != action["schema_revision"]:
            raise ValueError(f"{action_id} documentation revision does not match the generated schema")
        text(action_id, f"{action_id} ID")
        text(action["description"], f"{action_id} description")
        text(entry["preconditions"], f"{action_id} preconditions")
        text(entry["side_effects"], f"{action_id} side effects")
        if (entry["side_effects"].strip().casefold() == "none") != (action["risk"] == "read"):
            raise ValueError(f"{action_id} side effect declaration does not match the risk class")
        arguments = {argument["name"]: argument for argument in action["arguments"]}
        parameters = entry["parameters"]
        if not isinstance(parameters, dict) or parameters.keys() != arguments.keys():
            raise ValueError(f"{action_id} parameter names do not match the generated schema")
        for name, argument in arguments.items():
            text(name, f"{action_id} parameter name")
            lint_parameter(argument, parameters[name], f"{action_id} parameter {name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path)
    parser.add_argument("documentation", type=Path)
    args = parser.parse_args()
    try:
        manifest = action_manifest.verify(action_manifest.load(args.manifest))
        lint(manifest, action_manifest.load(args.documentation))
    except (OSError, ValueError, KeyError, TypeError) as error:
        print(f"Tool definition lint: {error}", file=sys.stderr)
        return 1
    print(f"Tool definition lint v{LINT_VERSION} passed for {len(manifest['actions'])} tools")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
