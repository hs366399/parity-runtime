"""Deterministic coverage of example selection, build orchestration and credential scope."""

import contextlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/examples"))
import counter_process as counter
import counter_session
import run_examples as launcher


class RegistryTests(unittest.TestCase):
    def test_platforms_and_feature_mapping(self):
        rows = json.loads(launcher.REGISTRY.read_text(encoding="utf-8"))
        self.assertEqual(len({row["id"] for row in rows}), len(rows))
        for row in rows:
            with self.subTest(example=row["id"]):
                self.assertTrue(row["platforms"])
                self.assertTrue(set(row["platforms"]) <= {"windows", "linux"})
                self.assertTrue(set(row["features"]) <= launcher.FEATURES.keys())
                self.assertTrue(row["target"].startswith("parity_"))
        stdout = io.StringIO()
        with patch.object(launcher.sys, "platform", "linux"), contextlib.redirect_stdout(stdout):
            self.assertEqual(launcher.main(["--list"]), 0)
        self.assertIn("hello-world-console", stdout.getvalue())
        self.assertNotIn("mcp-counter", stdout.getvalue())

    def test_cli_and_menu_forward_each_argument(self):
        executable = Path("a build") / "counter.exe"
        stdout = io.StringIO()
        with (patch.object(launcher.sys, "platform", "win32"),
              patch.object(launcher, "build_example", return_value=executable) as build,
              patch.object(launcher.subprocess, "run") as invoke, contextlib.redirect_stdout(stdout)):
            invoke.return_value.returncode = 0
            self.assertEqual(launcher.main(["--example", "counter", "--config", "Debug",
                                            "--", "a directory/a file.txt"]), 0)
            self.assertEqual(build.call_args.args[3:],
                             ("Debug", next(x for x in json.loads(launcher.REGISTRY.read_text(
                                 encoding="utf-8")) if x["id"] == "counter")))
            invoke.assert_called_once_with(
                [executable, "a directory/a file.txt"],
                check=False)
            with patch("builtins.input", side_effect=["x", "2"]):
                row = launcher.choose([{"title": "A", "id": "a"}, {"title": "B", "id": "b"}])
            self.assertEqual(row["id"], "b")

    def test_missing_prerequisites_and_failed_build_prevent_execution(self):
        with patch.object(launcher, "installed", return_value=None):
            with self.assertRaisesRegex(launcher.LaunchError, "Install CMake"):
                launcher.discover("linux")
        with (patch.object(launcher.sys, "platform", "win32"),
              patch.object(launcher, "build_example", side_effect=launcher.LaunchError("Compiler failed")),
              patch.object(launcher.subprocess, "run") as execute):
            with self.assertRaisesRegex(launcher.LaunchError, "Compiler failed"):
                launcher.main(["--example", "counter"])
            execute.assert_not_called()

    def test_submodule_initialization_only_touches_missing_dependencies(self):
        with patch.object(launcher, "required", return_value="git"), patch.object(launcher, "run") as invoke:
            invoke.return_value = " 0123 third_party/spdlog\n-4567 third_party/nlohmann-json\n"
            launcher.initialize_submodules(Path("checkout with spaces"), ["mcp"])
        self.assertEqual(invoke.call_args_list[-1].args[0],
                         ["git", "-C", "checkout with spaces", "submodule", "update", "--init",
                          "--", "third_party/nlohmann-json"])

    def test_select_installed_visual_studio_when_newest_is_unsupported(self):
        instances = [
            {"installationPath": "C:/VS New", "installationVersion": "18.10.2"},
            {"installationPath": "C:/VS Supported", "installationVersion": "17.14.6"},
        ]
        with (patch.object(launcher, "installed", return_value="vswhere.exe"),
              patch.object(launcher, "run", return_value=json.dumps(instances))):
            chosen = launcher.windows_toolchain({"Visual Studio 17 2022", "Ninja"})
        self.assertEqual(chosen[0], "Visual Studio 17 2022")
        self.assertIn("-DCMAKE_GENERATOR_INSTANCE=C:/VS Supported", chosen[2])

    def test_existing_artifact_still_runs_incremental_build(self):
        toolchain = launcher.Toolchain("cmake", (4, 3, 0), "Ninja", "c++", ())
        example = {"target": "parity_counter", "features": []}
        with tempfile.TemporaryDirectory(prefix="parity path ", dir=Path.cwd()) as directory:
            root = Path(directory)
            build = launcher.build_directory(root, "Release", [], toolchain)
            reply = build / ".cmake/api/v1/reply"
            reply.mkdir(parents=True)
            (reply / "index-reply.json").write_text(
                json.dumps({"reply": {"codemodel-v2": {"jsonFile": "model.json"}}}), encoding="utf-8")
            (reply / "model.json").write_text(json.dumps({"configurations": [
                {"name": "Release", "targets": [{"name": "parity_counter", "jsonFile": "target.json"}]}
            ]}), encoding="utf-8")
            path = build / ("the binary.exe" if sys.platform == "win32" else "the binary")
            path.touch(mode=0o755)
            path.chmod(0o755)
            (reply / "target.json").write_text(
                json.dumps({"artifacts": [{"path": path.name}]}), encoding="utf-8")
            with (patch.object(launcher, "discover", return_value=toolchain),
                  patch.object(launcher, "initialize_submodules"),
                  patch.object(launcher, "run") as process,
                  contextlib.redirect_stdout(io.StringIO())):
                for _ in range(2):
                    self.assertEqual(launcher.build_example(root, root, "linux", "Release", example),
                                     path)
            steps = [call.args[0] for call in process.call_args_list]
            self.assertEqual(len(steps), 4)
            self.assertEqual(steps[1], ["cmake", "--build", str(build), "--config", "Release",
                                        "--target", "parity_counter"])
            self.assertEqual(steps[1], steps[3])
            self.assertIn("-DPARITY_BUILD_TESTS=OFF", steps[0])


class CounterProcessTests(unittest.TestCase):
    @contextlib.contextmanager
    def simulated_host(self, code):
        create = subprocess.Popen

        def spawn(arguments, **kwargs):
            return create([sys.executable, "-B", "-c", code, arguments[1]], **kwargs)
        with patch.object(counter.subprocess, "Popen", side_effect=spawn):
            yield counter.CounterProcess("fixture")

    def test_child_uses_fresh_bearer_and_eof_stops_it(self):
        code = ("import os,sys; "
                "assert len(os.environ['PARITY_MCP_COUNTER_BEARER']) == 64; "
                "print('READY 12345',flush=True); sys.stdin.read(); print('FINAL 0 0')")
        with self.simulated_host(code) as process:
            with process as host:
                self.assertEqual(host.port, 12345)
                self.assertEqual(host.codex_environment()[counter.BEARER_VARIABLE], host.token)
                self.assertIn("127.0.0.1", host.codex_environment()["NO_PROXY"].split(","))
                output, _ = host.stop(2)
                self.assertEqual(output.strip(), "FINAL 0 0")
                self.assertEqual(host.stop(2)[0], output)
                self.assertEqual(host.child.returncode, 0)

    def test_disposable_codex_uses_child_environment_and_redacts_output(self):
        with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
            with (patch.object(counter_session.tempfile, "TemporaryDirectory") as temp,
                  patch.object(counter_session, "CounterProcess") as process,
                  patch.object(counter_session.subprocess, "run") as invoke,
                  contextlib.redirect_stdout(io.StringIO()) as stdout):
                temp.return_value.__enter__.return_value = directory
                host = process.return_value.__enter__.return_value
                host.port = 12345
                host.token = "synthetic-secret"
                host.codex_environment.return_value = {counter.BEARER_VARIABLE: host.token}
                host.child.returncode = 0
                invoke.return_value = subprocess.CompletedProcess([], 0, host.token, "")
                self.assertEqual(counter_session.launch_counter("host", "codex", False, "query"), 0)
                process.assert_called_once_with("host", "read-only")
                arguments = invoke.call_args.args[0]
                self.assertIn("--ignore-user-config", arguments)
                self.assertIn("--ephemeral", arguments)
                self.assertNotIn(host.token, " ".join(arguments))
                self.assertEqual(invoke.call_args.kwargs["env"][counter.BEARER_VARIABLE], host.token)
                host.stop.assert_called_once_with(8)
                self.assertNotIn(host.token, stdout.getvalue())
                self.assertIn("[redacted]", stdout.getvalue())

    def test_malformed_readiness_and_hung_shutdown_reap_child(self):
        with self.simulated_host("import time; print('bad',flush=True); time.sleep(30)") as process:
            with self.assertRaisesRegex(RuntimeError, "valid loopback"):
                with process:
                    self.fail("A bad readiness line reached the caller")
            self.assertIsNotNone(process.child.poll())

        code = "import sys,time; print('READY 12345',flush=True); sys.stdin.read(); time.sleep(30)"
        with self.simulated_host(code) as process:
            with self.assertRaises(subprocess.TimeoutExpired):
                with process:
                    process.stop(0.2)
            self.assertIsNotNone(process.child.poll())
            self.assertTrue(process.child.stdout.closed)


if __name__ == "__main__":
    unittest.main()
