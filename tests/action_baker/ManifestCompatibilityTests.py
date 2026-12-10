"""Independent digest vectors and CLI compatibility checks for ActionBaker."""

from copy import deepcopy
import importlib.util
import json
from decimal import Decimal
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


tool_path, reference_path = map(Path, sys.argv[1:])
spec = importlib.util.spec_from_file_location("action_manifest", tool_path)
manifest = importlib.util.module_from_spec(spec)
spec.loader.exec_module(manifest)


class ManifestTests(unittest.TestCase):
    def setUp(self):
        self.baseline = manifest.verify(manifest.load(Path(__file__).parent / "baseline/counter-v1.json"))

    def test_digest_and_number_vectors(self):
        empty = manifest.finalized(manifest.manifest_payload({"actions": []}))
        self.assertEqual(empty[manifest.HASH], "c788a0d15a5bee721831ec5c0a83e24eee94ec64c3d7f96a69f6e6956230f164")
        self.assertEqual(self.baseline[manifest.HASH], "fe61bf927328ef8cbc3e6ca3025af942910de39d63cb3a4f8f2dfb2a5ef117e1")
        values = [Decimal("-0.0"), Decimal("1.00"), -9223372036854775808, 18446744073709551615,
                  Decimal("1e-7"), Decimal("1.7976931348623157e+308"), "café"]
        expected = '[0,1,-9223372036854775808,18446744073709551615,1e-7,1.7976931348623157e308,"café"]\n'
        self.assertEqual(manifest.canonical_bytes(values), expected.encode())
        self.assertEqual(manifest.canonical_bytes({"z": 1, "a": 2}), b'{"a":2,"z":1}\n')

    def test_dynamic_availability_and_order(self):
        actions = deepcopy(self.baseline["actions"])
        actions.reverse()
        actions[0]["availability"] = False
        self.assertEqual(manifest.finalized(manifest.manifest_payload({"actions": actions})), self.baseline)

    def test_compatibility_cli(self):
        with tempfile.TemporaryDirectory(dir=Path.cwd()) as scratch:
            old = Path(scratch) / "base.json"
            new = Path(scratch) / "candidate.json"
            old.write_bytes(manifest.canonical_bytes(self.baseline))

            def compare(candidate):
                new.write_bytes(manifest.canonical_bytes(candidate))
                return subprocess.run([sys.executable, str(tool_path), "diff", str(old), str(new)],
                                      capture_output=True, text=True, check=False)

            def changed(actions):
                return manifest.finalized(manifest.manifest_payload({"actions": actions}))

            actions = deepcopy(self.baseline["actions"])
            actions[0]["description"] = "Updated description"
            actions[0]["schema_revision"] += 1
            actions.append({**actions[-1], "id": "counter.extra"})
            accepted = compare(changed(actions))
            self.assertEqual(accepted.returncode, 0, accepted.stderr)
            self.assertIn("additive: counter.extra", accepted.stdout)
            self.assertIn("editorial: counter.decrement", accepted.stdout)
            self.assertIn("metadata: counter.decrement", accepted.stdout)

            actions = deepcopy(self.baseline["actions"])
            actions[0]["arguments"][0]["range"]["maximum"] = 1
            actions[1]["result"] = {"kind": "bool"}
            del actions[2]["semantic"]
            actions[3]["risk"] = "read"
            rejected = compare(changed(actions))
            self.assertEqual(rejected.returncode, 1, rejected.stderr)
            for field in ("arguments", "result", "semantic", "risk"):
                self.assertIn(f": {field}", rejected.stdout)
            self.assertIn("action removed", compare(changed(actions[1:])).stdout)

            actions = deepcopy(self.baseline["actions"])
            actions[0]["arguments"][0]["range"]["minimum"] = True
            self.assertEqual(compare(changed(actions)).returncode, 1)

            corrupted = {**self.baseline, manifest.HASH: "0" * 64}
            self.assertEqual(compare(corrupted).returncode, 2)
            self.assertEqual(compare({**self.baseline, "schema_version": 2}).returncode, 2)
            new.write_text('{"schema_version":1,"schema_version":1}', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "duplicate JSON key"):
                manifest.load(new)
            with self.assertRaisesRegex(ValueError, "duplicate action ID"):
                changed(actions + [actions[0]])

    def test_finalize_failure_preserves_previous_manifest(self):
        with tempfile.TemporaryDirectory(dir=Path.cwd()) as scratch:
            payload = Path(scratch) / "payload.json"
            final = Path(scratch) / "manifest.json"
            reference = Path(scratch) / "unavailable"
            reference.mkdir()
            actions = deepcopy(self.baseline["actions"])
            final.write_bytes(b"previous\n")
            command = [sys.executable, str(tool_path), "finalize", str(payload), str(final), str(reference)]
            payload.write_bytes(manifest.canonical_bytes({"actions": actions}))
            self.assertEqual(subprocess.run(command, capture_output=True, check=False).returncode, 2)
            self.assertEqual(final.read_bytes(), b"previous\n")
            actions[0]["result"]["kind"] = 7
            payload.write_bytes(manifest.canonical_bytes({"actions": actions}))
            refused = subprocess.run(command, capture_output=True, check=False)
            self.assertEqual(refused.returncode, 2)
            self.assertIn(b"invalid manifest type kind", refused.stderr)

    def test_generated_reference(self):
        guide = reference_path.read_text(encoding="utf-8")
        self.assertIn("## `fixture.select_many`", guide)
        self.assertIn("list of path", guide)
        self.assertIn("18446744073709551615", guide)
        self.assertIn("café selection", guide)
        self.assertNotIn("\r", reference_path.read_bytes().decode())


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
