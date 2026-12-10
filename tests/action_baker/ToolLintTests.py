"""Positive and negative fixtures for the versioned ActionBaker tool lint."""

from decimal import Decimal
from pathlib import Path
import sys
import unittest


tool_directory, manifest_path, documentation_path = map(Path, sys.argv[1:])
sys.path.insert(0, str(tool_directory))
import action_manifest
import tool_definition_lint


class ToolLintTests(unittest.TestCase):
    def setUp(self):
        self.manifest = action_manifest.verify(action_manifest.load(manifest_path))
        self.documentation = action_manifest.load(documentation_path)
        self.entry = self.documentation["actions"]["counter.increment"]
        self.parameter = self.entry["parameters"]["amount"]

    def check(self, error=None):
        if error is None:
            tool_definition_lint.lint(self.manifest, self.documentation)
        else:
            with self.assertRaisesRegex(ValueError, error):
                tool_definition_lint.lint(self.manifest, self.documentation)

    def test_generated_manifest_and_documentation_match(self):
        self.check()

    def test_stale_schema_revision(self):
        self.entry["schema_revision"] = 2
        self.check("documentation revision")

    def test_missing_action(self):
        del self.documentation["actions"]["counter.reset"]
        self.check("action IDs")

    def test_unknown_parameter(self):
        self.entry["parameters"]["widget"] = self.entry["parameters"].pop("amount")
        self.check("parameter names")

    def test_gui_vocabulary(self):
        self.parameter["description"] = "Number read from the toolBar."
        self.check("GUI-only term")

    def test_side_effects(self):
        self.entry["side_effects"] = "none"
        self.check("risk class")

    def test_exact_numeric_range(self):
        self.parameter["range"]["maximum"] -= 1
        self.check("range does not match")

    def test_numeric_example(self):
        self.parameter["example"] = True
        self.check("example does not fit")

    def test_example_outside_range(self):
        self.parameter["example"] = 0
        self.check("example does not fit")

    def test_native_float_examples(self):
        self.assertTrue(tool_definition_lint.example_matches(Decimal("1.0"), {"kind": "float32"}))
        self.assertFalse(tool_definition_lint.example_matches(1, {"kind": "float32"}))
        self.assertFalse(tool_definition_lint.example_matches(Decimal("1e100"), {"kind": "float32"}))
        self.assertFalse(tool_definition_lint.example_matches(Decimal("1e1000"), {"kind": "float64"}))

    def test_native_path_and_utf8_examples(self):
        self.assertFalse(tool_definition_lint.example_matches("path\0text", {"kind": "path"}))
        self.assertFalse(tool_definition_lint.example_matches("\ud800", {"kind": "utf8_string"}))
        self.assertTrue(tool_definition_lint.example_matches("café.txt", {"kind": "path"}))

    def test_enum_choices(self):
        action = next(row for row in self.manifest["actions"] if row["id"] == "counter.increment")
        action["arguments"] = [{"name": "amount", "type": {
            "kind": "enum", "id": "fixture.size", "symbols": ["small", "large"]
        }}]
        self.manifest = action_manifest.verify(
            action_manifest.finalized(action_manifest.manifest_payload(self.manifest))
        )
        self.parameter.pop("range")
        self.parameter.update(kind="enum", choices=["small", "large"], example="small")
        self.check()
        self.parameter["choices"] = ["small"]
        self.check("choices do not match")


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
