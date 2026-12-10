"""Independent HTTP and CLI checks for governed operations in one managed session."""

import concurrent.futures
import contextlib
import http.client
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

from CounterClient import BEARER_VARIABLE, CounterProtocol, require
from ManagedCounterClient import console_options, wait_after_stop


class GovernedSession(CounterProtocol):
    def __init__(self, executable, directory, arguments, interrupt):
        self.token = secrets.token_hex(32)
        self.directory = directory
        self.interrupt = interrupt
        self.native_observation = None
        self.child = subprocess.Popen(
            [executable, "--interactive", "--", *arguments],
            cwd=directory, env={**os.environ, BEARER_VARIABLE: self.token},
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            **(console_options() if interrupt else {}),
        )
        self.lines = queue.Queue()
        self.diagnostic_bytes = 0
        self.credential_leaked = False
        self.diagnostics_complete = False
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.diagnostics = threading.Thread(target=self._drain_diagnostics, daemon=True)
        self.reader.start()
        self.diagnostics.start()

    def _read(self):
        for line in self.child.stdout:
            self.lines.put(line.rstrip(b"\r\n"))
        self.lines.put(None)

    def _drain_diagnostics(self):
        secret = self.token.encode("ascii")
        previous = b""
        while chunk := self.child.stderr.read1(4096):
            self.diagnostic_bytes += len(chunk)
            combined = previous + chunk
            self.credential_leaked |= secret in combined
            previous = combined[-(len(secret) - 1):]
        self.diagnostics_complete = True

    def ready(self):
        deadline = time.monotonic() + 6
        while self.child.poll() is None and time.monotonic() < deadline:
            try:
                written = (self.directory / "mcp.ready").read_text(encoding="ascii")
                if not written.endswith("\n"):
                    raise ValueError("Port publication is incomplete")
                port = int(written)
            except (FileNotFoundError, ValueError):
                time.sleep(0.02)
                continue
            require(0 < port < 65536, "Invalid managed fixture port")
            self.port = port
            return
        raise AssertionError("Managed fixture failed to publish its port")

    def cli(self, command):
        self.child.stdin.write(command.encode("ascii") + b"\n")
        self.child.stdin.flush()
        result = self.lines.get(timeout=5)
        if result is None:
            status = self.child.wait(timeout=3)
            self.diagnostics.join(timeout=3)
            raise AssertionError(f"CLI response stream closed with exit {status} "
                                 f"after {self.diagnostic_bytes} diagnostic bytes")
        return result

    def finish(self):
        if self.interrupt:
            require(wait_after_stop(self.child) == 130, "Managed fixture did not report interruption")
        else:
            self.child.stdin.write(b":quit\n")
            self.child.stdin.flush()
            require(self.child.wait(timeout=8) == 0, "Managed fixture did not stop cleanly")
        require(not (self.directory / "session.open").exists(), "Domain service did not stop")
        require(self.lines.get(timeout=3) is None, "Unexpected CLI result during shutdown")
        self.diagnostics.join(timeout=3)
        require(self.diagnostics_complete, "CLI diagnostic stream did not close cleanly")
        require(not self.credential_leaked, "Credential leaked")
        with socket.socket() as probe:
            require(probe.connect_ex(("127.0.0.1", self.port)) != 0, "MCP listener survived stop")

    def close(self):
        if self.child.poll() is None:
            self.child.kill()
        self.child.wait(timeout=5)
        self.reader.join(timeout=3)
        self.diagnostics.join(timeout=3)
        for handle in (self.child.stdin, self.child.stdout, self.child.stderr):
            handle.close()


@contextlib.contextmanager
def session(executable, *arguments, setup=None, agent_fixture=False, initialize=True, interrupt=False):
    with tempfile.TemporaryDirectory(prefix="parity-governed-") as directory:
        directory = Path(directory)
        if setup is not None:
            setup(directory)
        fixture = ("live-agent-fixture",) if agent_fixture else ("interactive-fixture", "mcp-fixture")
        host = GovernedSession(executable, directory, (*fixture, *arguments), interrupt)
        try:
            host.ready()
            if initialize:
                host.initialize()
            yield host
            host.finish()
            if agent_fixture:
                host.native_observation = (directory / "native.observation").read_text(
                    encoding="ascii").splitlines()
        finally:
            host.close()


def outcome(reply):
    result = reply["result"]
    return json.loads(result["content"][0]["text"]) if result.get("isError") else result["structuredContent"]["value"]


def revisions(executable):
    with session(executable) as host:
        listing = host.rpc("tools/list", request_id="tools")["result"]["tools"]
        advance = next(tool for tool in listing if tool["name"] == "revision.advance")
        require(advance["inputSchema"]["required"] == ["expectedRevision"] and
                advance["inputSchema"]["properties"]["expectedRevision"]["type"] == "string",
                "The required precondition is absent from the declared wire schema")
        initial = {"value": 0, "revision": "9007199254740993"}
        require(json.loads(host.cli("revision snapshot")) == initial, "Unexpected CLI state")
        require(outcome(host.call("revision.advance", "missing"))["code"] == "invalid_arguments",
                "MCP allowed a missing required revision")
        for index, token in enumerate((9007199254740993, "", "00", "+1", "-1", "1x",
                                       "18446744073709551616")):
            reply = host.call("revision.advance", index, {"expectedRevision": token})
            require(outcome(reply)["code"] == "invalid_arguments",
                    f"Malformed revision case {index} returned {outcome(reply)!r}")
        for token in ("0", "9007199254740992", "18446744073709551615"):
            reply = host.call("revision.advance", token, {"expectedRevision": token})
            require(outcome(reply) == {"code": "conflict", "reason": "stale_revision"},
                    "Valid stale revision failed the governed mapping")
        require(json.loads(host.cli("revision snapshot")) == initial, "A rejected call mutated state")

        def compete(request_id):
            return outcome(host.call("revision.advance", request_id,
                                     {"expectedRevision": initial["revision"]}))

        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            results = list(pool.map(compete, ("first", "second")))
        current = {"value": 1, "revision": "9007199254740994"}
        require(results.count(current) == 1 and
                results.count({"code": "conflict", "reason": "stale_revision"}) == 1,
                "Competing writes did not have exactly one winner")
        require(json.loads(host.cli("revision snapshot")) == current, "CLI state diverged")
        final = json.loads(host.cli("revision advance --expectedRevision 9007199254740994"))
        require(final == {"value": 2, "revision": "9007199254740995"}, "Fresh CLI write failed")
        time.sleep(0.3)  # Replenish one token under the existing four-request-per-second budget.
        require(outcome(host.call("revision.snapshot", "final")) == final, "MCP state diverged")


def job_status(host, phase, completed):
    deadline = time.monotonic() + 4
    while time.monotonic() < deadline:
        status = json.loads(host.cli("background status --id 1"))
        if status["phase"] == phase and status["completed"] == completed:
            return status
        time.sleep(0.04)
    raise AssertionError("Background job did not publish the expected phase and progress")


def one_batch_checksum():
    return sum((index + 1) * (index % 97 + 1) for index in range(32768))


def jobs(executable):
    with session(executable, "gated-jobs") as host:
        # Keep the versioned Start connection open until another request observes admission.
        # Discard the Start response so the caller must recover through the domain job status.
        request = json.dumps({"jsonrpc": "2.0", "id": "disconnected-start",
                              "method": "tools/call",
                              "params": {"name": "background.start", "arguments": {"batches": 16}}})
        headers = {**host.headers(), "Content-Type": "application/json"}
        connection = http.client.HTTPConnection("127.0.0.1", host.port, timeout=2)
        try:
            connection.request("POST", "/mcp", request, headers)
            deadline = time.monotonic() + 4
            for attempt in range(16):
                active = outcome(host.call("background.status", f"admission-{attempt}", {"id": 1}))
                if active.get("id") == 1:
                    break
                require(active.get("code") == "not_found" and time.monotonic() < deadline,
                        f"Unexpected result during admission: {active!r}")
                time.sleep(0.27)
            else:
                raise AssertionError("Start did not admit the job")
        finally:
            connection.close()

        running = job_status(host, "running", 1)
        require(running["total"] == 16 and running["checksum"] == 0, "Unexpected running state")
        require(outcome(host.call("background.status", "after-disconnect", {"id": 1})) == running,
                "Disconnect affected an admitted job")
        host.rpc("notifications/cancelled", params={"requestId": "disconnected-start"})
        require(outcome(host.call("background.status", "still-running", {"id": 1})) == running,
                "RPC cancellation affected an admitted job")
        require(outcome(host.call("background.start", "busy", {"batches": 1}))["code"] == "conflict",
                "Active worker admitted a second job")
        require(outcome(host.call("background.cancel", "cancel", {"id": 1})) is None,
                "Governed MCP cancellation failed")
        terminal = job_status(host, "cancelled", 1)
        require(terminal["checksum"] == 0 and
                outcome(host.call("background.status", "terminal", {"id": 1})) == terminal,
                "MCP did not observe the same terminal cancellation outcome")

    with session(executable, "plain-jobs") as host:
        require(outcome(host.call("background.start", "success-start", {"batches": 1})) == 1,
                "MCP did not return the admitted job ID")
        success = job_status(host, "succeeded", 1)
        require(success["checksum"] == one_batch_checksum() and
                outcome(host.call("background.status", "success-status", {"id": 1})) == success,
                "Successful job result differs from independent calculation")
        require(outcome(host.call("background.cancel", "late-cancel", {"id": 1}))["code"]
                == "conflict", "Late cancellation changed a committed job")


def resources(executable):
    def setup(directory):
        for root in ("source", "media", "repository", "restore"):
            (directory / root).mkdir()
        (directory / "source" / "fixture.txt").write_bytes(b"source")
        (directory / "media" / "fixture.txt").write_bytes(b"media")

    with session(executable, "resource-fixture", setup=setup) as host:
        listing = host.rpc("tools/list", request_id="resources-catalog")["result"]["tools"]
        names = [tool["name"] for tool in listing if tool["name"].startswith("resource.")]
        require(names == ["resource.read", "resource.restore", "resource.store"],
                "Authorized resource operations were absent or changed")
        require(outcome(host.call("resource.read", "source", {"resource": 1})) == 6 and
                outcome(host.call("resource.read", "media", {"resource": 4})) == 5,
                "Resource reads did not use their separately granted roots")
        unknown = outcome(host.call("resource.store", "unknown", {"resource": 100}))
        denied = outcome(host.call("resource.store", "read-only", {"resource": 1}))
        wrong = outcome(host.call("resource.store", "wrong-purpose", {"resource": 3}))
        require(unknown == denied == wrong == {"code": "not_found"},
                "The denial exposed unauthorized resource information")
        require(not (host.directory / "source" / "new.txt").exists() and
                not list((host.directory / "restore").iterdir()),
                "An ungranted operation affected the filesystem")
        require(outcome(host.call("resource.store", "write", {"resource": 2})) is None and
                outcome(host.call("resource.restore", "restore", {"resource": 3})) is None,
                "An explicitly granted file effect failed")
        require(outcome(host.call("resource.store", "collision", {"resource": 2}))["code"]
                == "conflict", "An existing file was overwritten")
        for root in ("repository", "restore"):
            directory = host.directory / root
            require(list(directory.iterdir()) == [directory / "new.txt"] and
                    (directory / "new.txt").read_bytes() == b"PR",
                    "Independent file observation did not match the granted operation")


def prepare_agent_session(host):
    require(host.cli("counter increment --amount 7") == b"7", "Human Counter write failed")
    require(host.cli("background start --batches 1") == b"1", "Human job start failed")
    terminal = job_status(host, "succeeded", 1)
    require(terminal == {"id": 1, "phase": "succeeded", "completed": 1, "total": 1,
                         "checksum": one_batch_checksum()}, "Unexpected CLI terminal job outcome")
    return terminal


def check_native_observation(lines, checksum):
    require(lines[:3] == ["COUNTER 7 1", f"JOB 1 1 1 1 {checksum}", "OVERWRITTEN 0"],
            "Owner state differs from the same-session CLI outcomes or audit is incomplete")
    require(lines.count("human fixture.local counter.increment ok") == 1 and
            lines.count("human fixture.local background.start ok") == 1,
            "Owner audit missed the governed human operations")
    require(sorted(line for line in lines[3:] if line.startswith("agent ")) == [
        "agent fixture.live.agent background.status ok", "agent fixture.live.agent counter.query ok"],
        "Owner audit differs from the two allowed agent observations")


def independent_agent(executable):
    with session(executable, agent_fixture=True) as host:
        terminal = prepare_agent_session(host)
        tools = host.rpc("tools/list", request_id="agent-catalog")["result"]["tools"]
        require([tool["name"] for tool in tools] == ["background.status", "counter.query"],
                "Read-only agent fixture exposed an unexpected capability")
        require(outcome(host.call("background.status", "agent-job", {"id": 1})) == terminal,
                "Independent client observed a different job outcome")
        require(outcome(host.call("counter.query", "agent-counter")) == 7,
                "Independent client observed a different Counter value")
        require(host.cli("counter query") == b"7", "Agent reads affected the CLI value")
    check_native_observation(host.native_observation, terminal["checksum"])


def live_agent(executable, codex):
    from ManagedCounterClient import run_codex

    with session(executable, agent_fixture=True, initialize=False) as host:
        terminal = prepare_agent_session(host)
        stream = run_codex(codex, f"http://127.0.0.1:{host.port}/mcp", host.token,
                           "Use only these two Parity MCP tools once each: counter.query and "
                           "background.status with id 1. Report the Counter value and the job status. "
                           "Do not invoke other tools.")
        require(host.cli("counter query") == b"7", "Agent reads affected the CLI value")
    check_native_observation(host.native_observation, terminal["checksum"])

    # Codex 0.144.5 JSONL exposes the received structured tool results separately from model text.
    replies = {}
    for event in map(json.loads, stream.splitlines()):
        item = event.get("item", {})
        if event["type"] == "item.completed" and item.get("type") == "mcp_tool_call":
            require(item["server"] == "parity" and item["status"] == "completed" and
                    not item["error"] and item["tool"] not in replies,
                    "Codex reported an unexpected or failed MCP invocation")
            replies[item["tool"]] = item["result"]["structured_content"]["value"]
    require(replies == {"counter.query": 7, "background.status": terminal},
            "Codex received a different structured result from the same-session CLI")
    print("Live Codex received Counter value 7 and a successful one-batch job. "
          "Native Counter revision was 1 and the audit recorded both Agent reads.")


if __name__ == "__main__":
    executable = str(Path(sys.argv[1]).resolve())
    if sys.argv[2] == "live":
        live_agent(executable, sys.argv[3])
    else:
        {"revision": revisions, "jobs": jobs, "resources": resources,
         "agent_fixture": independent_agent}[sys.argv[2]](executable)
