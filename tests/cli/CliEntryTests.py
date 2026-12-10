import json
import os
from pathlib import Path
from queue import Queue
import signal
import subprocess
import sys
import tempfile
import threading
import time


def run(executable, root, args, status=0, headless=None):
    env = os.environ.copy()
    env.pop("PARITY_HEADLESS", None)
    if headless is not None:
        env["PARITY_HEADLESS"] = headless
    result = subprocess.run([executable, *args], cwd=root, env=env, capture_output=True, timeout=8)
    assert result.returncode == status, (args, result.returncode, result.stdout, result.stderr)
    assert not (root / "session.open").exists(), (args, "service was not stopped")
    return result.stdout, result.stderr


def commands(executable, root):
    flag = "--parity-output=json"
    data, diagnostics = run(executable, root, [flag, "counter", "increment", "--amount", "3"])
    assert data == b'{"schema":1,"ok":true,"value":3}\n', data
    assert b"fixture service started" in diagnostics and b"fixture service stopped" in diagnostics
    assert b"fixture normal timer ran" not in diagnostics
    data, diagnostics = run(executable, root, [flag, "fixture", "echo", "--", "café --help"])
    assert json.loads(data)["value"] == "café --help" and b"fixture action ran" in diagnostics
    data, _ = run(executable, root, [flag, "fixture", "echo", "--", "--help"])
    assert json.loads(data)["value"] == "--help"
    data, _ = run(executable, root, ["counter", "query"], headless="invalid")
    assert data.splitlines() == [b"0"], data
    data, _ = run(executable, root, [flag, "counter", "increment", "--amount", "private"], 2)
    assert json.loads(data)["error"] == {"code": "invalid_arguments", "reason": "cli_invalid_scalar"}
    data, diagnostics = run(executable, root, ["counter", "increment", "--amount", "private"], 2)
    assert not data and b"token 4" in diagnostics and b"private" not in diagnostics
    data, _ = run(executable, root, [flag, "counter", "missing"], 2)
    assert json.loads(data)["error"] == {"code": "not_found", "reason": "cli_unknown_command"}
    data, _ = run(executable, root, [flag, "counter", "reset"], 3)
    assert json.loads(data)["error"]["code"] == "permission_denied"
    data, diagnostics = run(executable, root, [flag, "fixture", "forged"], 4)
    assert json.loads(data)["error"] == {"code": "not_found"}, data
    assert b"PRIVATE" not in data + diagnostics
    for case in ("large", "encoded"):
        data, _ = run(executable, root, [flag, "fixture", case], 5)
        result = json.loads(data)
        assert result["error"]["reason"] == "outcome_unavailable" and result["action_completed"] is True


def routes(executable, root):
    data, diagnostics = run(executable, root, ["--help"])
    assert b"counter increment" in data and b"counter reset" not in data
    assert b"fixture service stopped" in diagnostics
    data, _ = run(executable, root, ["counter", "increment", "--help"])
    assert b"--amount <value>" in data and b"int64" in data
    for command in ("reset", "missing"):
        data, diagnostics = run(executable, root, ["counter", command, "--help"], 2)
        assert not data and b"cli_unknown_command" in diagnostics and command.encode() not in diagnostics
    data, diagnostics = run(executable, root, ["--headless", "--", "--help", "hello world"])
    assert data.splitlines() == [b"legacy tick", b"--help", b"hello world"], data
    assert b"fixture normal timer ran" in diagnostics
    data, _ = run(executable, root, [])
    assert data.splitlines() == [b"legacy tick"], data
    run(executable, root, ["--headless"], 1, headless="invalid")
    run(executable, root, ["--parity-output=json", "--help"], 2)
    (root / "start.failure").touch()
    try:
        data, diagnostics = run(executable, root, ["--version"], headless="invalid")
        assert b"Parity Runtime" in data and not diagnostics
        data, diagnostics = run(executable, root, ["--parity-output=json", "counter", "query"], 4)
        assert json.loads(data)["error"] == {"code": "io_error"}, data
        assert b"fixture service stopped" in diagnostics and b"PRIVATE" not in data + diagnostics
    finally:
        (root / "start.failure").unlink()


def closed_output(executable, root):
    read_end, write_end = os.pipe()
    os.close(read_end)
    try:
        result = subprocess.run([executable, "--parity-output=json", "counter", "query"],
                                cwd=root, stdout=write_end, stderr=subprocess.PIPE, timeout=8)
    finally:
        os.close(write_end)
    assert result.returncode == 5, (result.returncode, result.stderr)
    assert not (root / "session.open").exists()


def wait_after_stop(child):
    if os.name != "nt":
        child.send_signal(signal.SIGINT)
        return child.wait(timeout=8)
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "application"))
    import check_windows_console as console

    console.checked(console.free_console())
    console.checked(console.attach_console(child.pid))
    try:
        pids = (console.wintypes.DWORD * 3)()
        count = console.console_processes(pids, len(pids))
        assert count == 2 and set(pids[:count]) == {child.pid, os.getpid()}
        console.checked(console.control_handler(console.ignore_own_interrupt, True))
        console.checked(console.generate_control(console.CTRL_BREAK, 0))
        return child.wait(timeout=8)
    finally:
        console.free_console()


def console_options():
    options = {}
    if os.name == "nt":
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = subprocess.SW_HIDE
        options.update(creationflags=subprocess.CREATE_NEW_CONSOLE, startupinfo=startup)
    return options


def signals(executable, root):
    options = console_options()
    for case, ready, status in (("wait", b"action waiting for stop", 130),
                                ("finish", b"waiting in teardown", 0)):
        with subprocess.Popen([executable, "--parity-output=json", "fixture", case], cwd=root,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, **options) as child:
            lines = Queue()

            def read():
                for line in child.stderr:
                    lines.put(line)
                lines.put(b"")

            reader = threading.Thread(target=read, daemon=True)
            reader.start()
            try:
                while True:
                    line = lines.get(timeout=8)
                    assert line, (case, "fixture exited before readiness")
                    if ready in line:
                        break
                assert wait_after_stop(child) == status
                data = json.loads(child.stdout.read())
                reader.join(timeout=8)
                diagnostics = b"".join(iter(lines.get_nowait, b""))
                assert b"fixture service stopped" in diagnostics
                if status == 0:
                    assert data == {"schema": 1, "ok": True, "value": None}
                    assert b"observed stop after success" in diagnostics
                else:
                    assert data["error"] == {"code": "cancelled"}
                assert not (root / "session.open").exists()
            finally:
                if child.poll() is None:
                    child.kill()
                child.wait(timeout=8)
                reader.join(timeout=8)


def interactive_args(executable):
    return [executable, "--interactive", "--", "interactive-fixture"]


def interactive_commands(executable, root):
    limits = 32 * 1024
    exact = b"counter query"
    exact += b" " * (limits - len(exact))
    request = (
        b" \t\r\ncounter increment --amount=2\ncounter query\n"
        b'fixture echo --text="cafe \\"quoted\\" "\\plain\n'
        b"fixture echo -- ''\n"
        b"fixture echo -- 'private unfinished\n"
        b"fixture echo -- \xff\nfixture echo -- \x00\n"
        + exact + b"\r\n" + exact + b" \r\n"
        + b"counter query\n:help\ncounter reset --help\ncounter increment --help\n"
        b":quit\ncounter increment --amount 99\n"
    )
    result = subprocess.run(interactive_args(executable), input=request, capture_output=True,
                            cwd=root, timeout=10)
    assert result.returncode == 0, (result.returncode, result.stdout, result.stderr)
    output = result.stdout.decode().splitlines()
    assert output[:6] == ["2", "2", '"cafe \\"quoted\\" \\\\plain"', '""', "2", "2"], output
    assert "99" not in output and "> " not in output, output
    assert "counter increment" in "\n".join(output) and "counter reset" not in "\n".join(output)
    assert ":quit closes the session" in "\n".join(output)
    assert "  counter increment --amount <value>" in output
    errors = result.stderr
    assert errors.count(b"cli_token_text") == 2 and errors.count(b"cli_line_bytes") == 1
    assert b"cli_line_quote" in errors and b"private unfinished" not in errors
    assert b"cli_unknown_command" in errors and not (root / "session.open").exists()

    request = b"counter increment -- 1\n" * 24 + b"counter query"
    result = subprocess.run(interactive_args(executable), input=request, capture_output=True,
                            cwd=root, timeout=10)
    assert result.returncode == 0 and [int(line) for line in result.stdout.splitlines()] == [
        *range(1, 25), 24
    ], (result.returncode, result.stdout, result.stderr)
    assert not (root / "session.open").exists()
    for command in (b"fixture large\n", b"fixture encoded\n"):
        result = subprocess.run(interactive_args(executable), input=command + b"counter query\n",
                                capture_output=True, cwd=root, timeout=10)
        assert result.returncode == 5 and not result.stdout, (result.returncode, result.stdout)
        assert b"Action completed. Result unavailable" in result.stderr, result.stderr
    result = subprocess.run([*interactive_args(executable), "stop-after-large"],
                            input=b"fixture large\n", capture_output=True, cwd=root, timeout=10)
    assert result.returncode == 5, (result.returncode, result.stdout, result.stderr)


def wait_for_file(path, child):
    deadline = time.monotonic() + 4
    while time.monotonic() < deadline and child.poll() is None:
        if path.exists():
            return
        time.sleep(0.02)
    raise AssertionError((str(path), child.poll(), "did not reach fixture gate"))


def interactive_stop(executable, root):
    for active in (False, True):
        (root / "timer.ready").unlink(missing_ok=True)
        with subprocess.Popen(interactive_args(executable), stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              cwd=root, **console_options()) as child:
            try:
                wait_for_file(root / "timer.ready", child)
                if active:
                    child.stdin.write(b"fixture wait\n")
                    child.stdin.flush()
                    lines = Queue()

                    def read():
                        for line in child.stderr:
                            lines.put(line)
                        lines.put(b"")

                    reader = threading.Thread(target=read, daemon=True)
                    reader.start()
                    while True:
                        line = lines.get(timeout=5)
                        assert line, "active command did not start"
                        if b"action waiting for stop" in line:
                            break
                assert wait_after_stop(child) == 130
                if active:
                    reader.join(timeout=5)
                    assert (root / "action.cancelled").exists()
                assert not (root / "session.open").exists()
            finally:
                if child.poll() is None:
                    child.kill()
                child.wait(timeout=5)


def interactive_pressure(executable, root):
    for command in (b"fixture spill\n", b"fixture flood\n"):
        for name in ("state.progress", "timer.pressure"):
            (root / name).unlink(missing_ok=True)
        # Neither output pipe is drained before the writer's five-second deadline.
        options = {"pipesize": 4096} if sys.platform == "linux" else {}
        with subprocess.Popen(interactive_args(executable), stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=root,
                              **options) as child:
            try:
                child.stdin.write(command)
                child.stdin.flush()
                wait_for_file(root / "timer.pressure", child)
                wait_for_file(root / "state.progress", child)
                assert child.poll() is None, "writer stopped before the pressure deadline"
                status = child.wait(timeout=9)
                assert status == 5, (command, status)
                assert not (root / "session.open").exists()
            finally:
                if child.poll() is None:
                    child.kill()
                child.wait(timeout=5)


def interactive_jobs(executable, root):
    with subprocess.Popen([*interactive_args(executable), "gated-jobs"], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=root) as child:
        lines = Queue()

        def read():
            for line in child.stdout:
                lines.put(line)
            lines.put(b"")

        def request(command):
            child.stdin.write(command + b"\n")
            child.stdin.flush()
            response = lines.get(timeout=5)
            assert response, ("No response", command)
            return response.rstrip()

        reader = threading.Thread(target=read, daemon=True)
        reader.start()
        try:
            assert request(b"background start --batches 16") == b"1"
            deadline = time.monotonic() + 4
            while True:
                running = json.loads(request(b"background status --id 1"))
                assert running["id"] == 1 and running["total"] == 16 and running["phase"] == "running"
                if running["completed"] == 1:
                    break
                assert running["completed"] == 0 and time.monotonic() < deadline, running
                time.sleep(0.01)
            assert request(b"background cancel --id 1") == b"OK"
            deadline = time.monotonic() + 4
            while True:
                result = json.loads(request(b"background status --id 1"))
                if result["phase"] == "cancelled":
                    assert result["completed"] == 1 and result["checksum"] == 0, result
                    break
                assert result["phase"] == "cancelling" and time.monotonic() < deadline, result
                time.sleep(0.01)
            child.stdin.write(b":quit\n")
            child.stdin.flush()
            assert child.wait(timeout=5) == 0 and not (root / "session.open").exists()
        finally:
            if child.poll() is None:
                child.kill()
            child.wait(timeout=5)
            reader.join(timeout=5)


if __name__ == "__main__":
    executable = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix="parity-cli-") as directory:
        {"commands": commands, "routes": routes, "closed_output": closed_output,
         "signals": signals, "interactive_commands": interactive_commands,
         "interactive_stop": interactive_stop,
         "interactive_pressure": interactive_pressure,
         "interactive_jobs": interactive_jobs}[sys.argv[2]](executable, Path(directory))
