"""Verify the managed Counter over process pipes and authenticated loopback HTTP."""

import contextlib
import json
import os
from pathlib import Path
import queue
import secrets
import socket
import subprocess
import sys
import tempfile
import threading
import time

from CounterClient import BEARER_VARIABLE, CounterProtocol, check_catalog, require

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "cli"))
from CliEntryTests import console_options, wait_after_stop


class ManagedCounter(CounterProtocol):
    def __init__(self, executable, mode):
        with socket.socket() as reservation:
            reservation.bind(("127.0.0.1", 0))
            self.port = reservation.getsockname()[1]
        self.token = secrets.token_hex(32)
        self.environment = {**os.environ, BEARER_VARIABLE: self.token}
        self.child = subprocess.Popen(
            [executable, mode, "--", "--mcp", str(self.port)], env=self.environment,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            **(console_options() if mode == "--headless" else {}),
        )

    def wait_ready(self):
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline and self.child.poll() is None:
            try:
                with socket.create_connection(("127.0.0.1", self.port), timeout=0.2):
                    return
            except OSError:
                time.sleep(0.05)
        require(False, "Managed Counter never opened its configured endpoint")

    def close(self):
        if self.child.poll() is None:
            self.child.kill()
        self.child.communicate(timeout=5)


def combined(executable):
    host = ManagedCounter(executable, "--interactive")
    with contextlib.ExitStack() as stack:
        stack.callback(host.close)
        host.wait_ready()
        require(host.http("{}", version="2026-07-28")[0] == 400,
                "Managed endpoint accepted an unsupported protocol revision")
        host.initialize()
        write = json.dumps({"jsonrpc": "2.0", "id": "untrusted", "method": "tools/call",
                            "params": {"name": "counter.increment", "arguments": {"amount": 99}}})
        wrong = ("1" if host.token[0] == "0" else "0") + host.token[1:]
        for headers in ({}, {"Authorization": "Bearer " + wrong}):
            status, _, body = host.http(write, authenticated=False, extra=headers)
            require(status == 401 and host.token.encode("ascii") not in body,
                    "Unauthenticated write was admitted or exposed the bearer")
        status, headers, body = host.http(method="GET")
        require(status == 405 and not body and
                {key.lower(): value for key, value in headers.items()}.get("allow") == "POST",
                "Managed endpoint advertised a GET stream")
        check_catalog(host.rpc("tools/list", request_id="list")["result"]["tools"], {"read"})
        absent = host.call("counter.absent", "absent")["error"]
        denied = host.call("counter.increment", "denied", {"amount": 99})["error"]
        require(absent == denied, "Denied agent write exposed the local CLI's authority")
        require(host.call("counter.query", "initial")["result"]["structuredContent"]["value"] == 0,
                "Denied agent mutation changed the native state")

        host.child.stdin.write(b"counter increment --amount 7\n")
        host.child.stdin.flush()
        deadline = time.monotonic() + 4
        expected = {"value": 7, "changed": False}
        for request_id in range(14):
            observed = host.call("counter.query", request_id)["result"]["structuredContent"]
            if observed == expected:
                break
            if time.monotonic() >= deadline:
                break
            time.sleep(0.27)
        require(observed == expected, "Agent did not observe the CLI's value")
        output, errors = host.child.communicate(b"counter query\n:quit\n", timeout=8)
        secret = host.token.encode("ascii")
        output_preview = output.replace(secret, b"[redacted]")[:160]
        require(host.child.returncode == 0 and output.splitlines() == [b"7", b"7"] and
                secret not in output + errors,
                f"CLI query did not read the same value (exit {host.child.returncode}): "
                f"{output_preview!r}")
        with socket.socket() as probe:
            require(probe.connect_ex(("127.0.0.1", host.port)) != 0,
                    "The listener survived interactive session stop")


def service(executable):
    host = ManagedCounter(executable, "--headless")
    with contextlib.ExitStack() as stack:
        stack.callback(host.close)
        host.wait_ready()
        host.initialize()
        require(host.call("counter.query", "service")["result"]["structuredContent"]["value"] == 0,
                "Managed service query failed")
        require(wait_after_stop(host.child) == 0, "Headless service failed on stop")
        output, errors = host.child.communicate(timeout=8)
        scrubbed = (output + errors).replace(host.token.encode("ascii"), b"[redacted]")
        require(host.child.returncode == 0 and not output and host.token.encode("ascii") not in errors,
                f"Headless service did not stop cleanly: {scrubbed[:300]!r}")

    ordinary = subprocess.run([executable, "counter", "query"], env=host.environment,
                              capture_output=True, timeout=8, check=False)
    require(ordinary.returncode == 0 and ordinary.stdout.splitlines() == [b"0"] and
            not ordinary.stderr, "An ambient bearer changed the one-shot CLI path")
    environment = {name: value for name, value in host.environment.items()
                   if name != BEARER_VARIABLE}
    invalid = subprocess.run([executable, "--interactive", "--", "--mcp", str(host.port)],
                             env=environment, input=b":quit\n", capture_output=True, timeout=8,
                             check=False)
    require(invalid.returncode == 4 and not invalid.stdout,
            "Explicit managed service without a bearer failed to reject startup")


def run_codex(codex, url, token, prompt):
    env = {**os.environ, BEARER_VARIABLE: token}
    proxy_exceptions = ",".join(value for value in (env.get("NO_PROXY"), "127.0.0.1") if value)
    env["NO_PROXY"] = proxy_exceptions
    env["no_proxy"] = proxy_exceptions
    with tempfile.TemporaryDirectory(prefix="parity-managed-agent-") as directory:
        result = subprocess.run(
            [codex, "-a", "never", "--disable", "shell_tool",
             "-c", f'mcp_servers.parity.url="{url}"',
             "-c", f'mcp_servers.parity.bearer_token_env_var="{BEARER_VARIABLE}"',
             "-c", "mcp_servers.parity.required=true", "exec", "--ignore-user-config",
             "--ephemeral", "--sandbox", "read-only", "--skip-git-repo-check", "--json", "--",
             prompt],
            cwd=directory, env=env, capture_output=True, timeout=120, check=False,
        )
    secret = token.encode("ascii")
    require(secret not in result.stdout and secret not in result.stderr,
            "Live client emitted the bearer credential")
    require(result.returncode == 0, f"Live client exited with status {result.returncode}")
    return result.stdout


def live(executable, codex):
    token = secrets.token_hex(32)
    host = subprocess.Popen([executable, "managed_agent_proof"], stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        host.stdin.write(token.encode("ascii") + b"\n")
        host.stdin.flush()
        endpoint = queue.Queue(maxsize=1)
        reader = threading.Thread(target=lambda: endpoint.put(host.stdout.readline(32)), daemon=True)
        reader.start()
        ready = endpoint.get(timeout=8).split()
        reader.join(timeout=2)
        require(len(ready) == 2 and ready[0] == b"READY" and 0 < int(ready[1]) < 65536,
                "Managed agent fixture did not announce a valid port")
        url = f"http://127.0.0.1:{int(ready[1])}/mcp"
        run_codex(codex, url, token,
                  "Use only the Parity MCP counter.query tool once to read the Counter. "
                  "Report its value. Do not invoke other tools.")
        output, errors = host.communicate(b"\n", timeout=8)
        require(host.returncode == 0 and token.encode("ascii") not in errors and
                output.splitlines() == [b"FINAL 0 0", b"AUDIT counter.query agent ok"],
                f"Native oracle failed (exit {host.returncode}) "
                f"{output[:200].replace(token.encode('ascii'), b'[redacted]')!r}")
        print("Live Codex query succeeded. Native audit recorded counter.query (Agent), value 0, revision 0.")
    finally:
        if host.poll() is None:
            host.kill()
        host.communicate(timeout=5)


if __name__ == "__main__":
    executable = str(Path(sys.argv[1]).resolve())
    if sys.argv[2] == "live":
        live(executable, sys.argv[3])
    else:
        {"combined": combined, "service": service}[sys.argv[2]](executable)
