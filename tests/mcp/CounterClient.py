"""Independent HTTP client for the disposable headless Counter and an opt-in Codex check."""

import argparse
import concurrent.futures
import contextlib
import http.client
import json
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time


VERSION = "2025-11-25"
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/examples"))
from counter_process import BEARER_VARIABLE, CounterProcess


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def check_catalog(tools, risks):
    manifest = Path(__file__).resolve().parents[1] / "action_baker/golden/counter.json"
    declared = [action for action in json.loads(manifest.read_text(encoding="utf-8"))["actions"]
                if action["risk"] in risks]
    require([tool["name"] for tool in tools] == [action["id"] for action in declared],
            "Authorized tool identities differ from the canonical manifest")
    for tool, action in zip(tools, declared):
        require(tool["description"] == action["description"], "Tool description drifted")
        inputs = tool["inputSchema"]
        require(inputs["type"] == "object" and not inputs["additionalProperties"],
                "Tool arguments are not a closed object")
        require(inputs.get("required", []) == [argument["name"] for argument in action["arguments"]],
                "Tool argument names differ from the manifest")
        require(len(inputs["properties"]) == len(action["arguments"]), "Unexpected tool argument")
        for argument in action["arguments"]:
            require(argument["type"]["kind"] == "int64", "Update the Counter wire oracle")
            expected = {"type": "integer", **argument["range"]}
            require(inputs["properties"][argument["name"]] == expected,
                    "Tool argument range or type differs from its declaration")
        output = tool["outputSchema"]
        require(action["result"]["kind"] == "int64" and output["type"] == "object" and
                not output["additionalProperties"] and output["required"] == ["value", "changed"],
                "Tool result envelope differs from the native result")
        require(output["properties"] == {
            "value": {"type": "integer", "minimum": -(2 ** 63), "maximum": 2 ** 63 - 1},
            "changed": {"type": "boolean"},
            "revision": {"type": "integer", "minimum": 0, "maximum": 2 ** 64 - 1},
        }, "Tool result lost its exact integer or revision range")


class CounterProtocol:
    def headers(self, version=VERSION, authenticated=True):
        headers = {"Accept": "application/json, text/event-stream"}
        if authenticated:
            headers["Authorization"] = "Bearer " + self.token
        if version is not None:
            headers["MCP-Protocol-Version"] = version
        return headers

    def http(self, body=None, *, version=VERSION, authenticated=True, method="POST", extra=None):
        headers = self.headers(version, authenticated)
        if body is not None:
            headers["Content-Type"] = "application/json"
        headers.update(extra or {})
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=7)
        try:
            connection.request(method, "/mcp", body, headers)
            response = connection.getresponse()
            return response.status, dict(response.getheaders()), response.read()
        finally:
            connection.close()

    def rpc(self, method, *, request_id=None, params=None, version=VERSION):
        message = {"jsonrpc": "2.0", "method": method}
        if request_id is not None:
            message["id"] = request_id
        if params is not None:
            message["params"] = params
        status, headers, payload = self.http(json.dumps(message), version=version)
        headers = {key.lower(): value for key, value in headers.items()}
        require("mcp-session-id" not in headers, "JSON-only profile assigned an HTTP session ID")
        if request_id is None:
            require(status == 202 and not payload, "Expected an empty accepted notification")
            return None
        require(status == 200, f"Unexpected HTTP {status} for {method}")
        media = headers.get("content-type", "").split(";", 1)[0].strip().lower()
        require(media == "application/json", f"Unexpected response media for {method}")
        reply = json.loads(payload)
        require(reply["jsonrpc"] == "2.0" and reply["id"] == request_id, "Wrong JSON-RPC envelope")
        return reply

    def initialize(self):
        welcome = self.rpc("initialize", request_id="init", version=None, params={
            "protocolVersion": VERSION, "capabilities": {},
            "clientInfo": {"name": "parity-independent", "version": "1"},
        })["result"]
        require(welcome["protocolVersion"] == VERSION, "Wrong pinned protocol")
        require(welcome["capabilities"] == {"tools": {}}, "Unexpected optional capability")
        require(welcome["serverInfo"]["name"] == "Parity", "Wrong server identity")
        self.rpc("notifications/initialized")

    def call(self, name, request_id, arguments=None):
        params = {"name": name}
        if arguments is not None:
            params["arguments"] = arguments
        return self.rpc("tools/call", request_id=request_id, params=params)


class CounterHost(CounterProcess, CounterProtocol):
    def finish(self):
        output, _ = self.stop(10)
        require(self.child.returncode == 0, "Counter host failed on shutdown")
        rows = output.splitlines()
        require(len(rows) >= 2 and rows[0].startswith("FINAL "), "Missing owner state")
        require(rows[1] == "AUDIT_OVERWRITTEN 0", "The audit discarded evidence")
        state = tuple(map(int, rows[0].split()[1:]))
        audit = [(action, int(code)) for _, action, code in (row.split() for row in rows[2:])]
        return state, audit


def conformance(executable):
    with CounterHost(executable, "read-only") as host:
        require(host.http("{}", authenticated=False)[0] == 401, "Missing bearer was admitted")
        require(host.http("{}", extra={"Host": "localhost"})[0] == 403, "Wrong Host was admitted")
        require(host.http("{}", extra={"Origin": "null"})[0] == 403, "Unexpected Origin was admitted")
        require(host.http(method="GET")[0] == 405, "Unsupported GET changed")
        require(host.rpc("ping", request_id=1, version=None)["result"] == {}, "Pre-init ping failed")
        require(host.rpc("tools/list", request_id=2)["error"]["code"] == -32600, "List before init")
        host.initialize()
        require(host.http("{}", version=None)[0] == 400, "Accepted missing version")
        require(host.http("{}", version="2026-07-28")[0] == 400, "Accepted unsupported version")
        bad_status, _, bad_body = host.http('{"method":"ping","method":"tools/call"}')
        require(bad_status == 200 and json.loads(bad_body)["error"]["code"] == -32700,
                "Duplicate members were accepted")
        response = host.rpc("tools/list", request_id=3)["result"]
        require([tool["name"] for tool in response["tools"]] == ["counter.query"], "Grants leak")
        check_catalog(response["tools"], {"read"})
        require("nextCursor" not in response, "Single-result page has a cursor")
        require(host.rpc("unsupported", request_id=4)["error"]["code"] == -32601, "Unknown method")
        absent = host.call("counter.absent", 5)["error"]
        denied = host.call("counter.increment", 6, {"amount": 9})["error"]
        require(absent == denied, "Denied action leaked identity")
        require(host.call("counter.query", 7)["result"]["structuredContent"]["value"] == 0,
                "Denied mutation changed the Counter")
        require(host.finish()[0] == (0, 0), "Read-only final state changed")

    with CounterHost(executable) as host:
        host.initialize()
        with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
            replies = list(pool.map(lambda index: host.call("counter.query", index), (10, 11, 12)))
        require(all(reply["result"]["structuredContent"]["value"] == 0 for reply in replies),
                "Concurrent calls returned the wrong state")
        # An independent client can disconnect without implicitly requesting cancellation.
        body = json.dumps({"jsonrpc": "2.0", "id": 13, "method": "tools/call",
                           "params": {"name": "counter.query"}}).encode("utf-8")
        with socket.create_connection(("127.0.0.1", host.port), timeout=3) as peer:
            peer.sendall(raw_post(host, len(body)) + body)
        require(host.call("counter.query", 14)["result"]["structuredContent"]["value"] == 0,
                "Server was unusable after disconnect")
        require(host.finish()[0] == (0, 0), "Read-only calls changed Counter state")


def counter(executable):
    case = json.loads(Path(__file__).with_name("CounterWire.json").read_text(encoding="utf-8"))
    with CounterHost(executable) as host:
        host.initialize()
        tools = host.rpc("tools/list", request_id="tools")["result"]["tools"]
        require([tool["name"] for tool in tools] == case["tools"], "Unexpected Counter API")
        increment = next(tool for tool in tools if tool["name"] == "counter.increment")
        require(increment["inputSchema"]["properties"]["amount"]["minimum"] == 1,
                "Counter amount constraint missing from schema")
        check_catalog(tools, {"read", "mutate_reversible", "mutate_destructive"})
        for index, (name, arguments, value, revision, changed) in enumerate(case["calls"]):
            result = host.call(name, index, arguments)["result"]
            expected = {"value": value, "changed": changed}
            if revision is not None:
                expected["revision"] = revision
            require(result["structuredContent"] == expected, f"Wrong result for {name}")
            require(json.loads(result["content"][0]["text"]) == expected, "Wrong text fallback")
        failed = host.call("counter.increment", "invalid", {"amount": 0})["result"]
        require(failed["isError"] and "structuredContent" not in failed, "Invalid amount accepted")
        error = json.loads(failed["content"][0]["text"])
        require(error == case["invalid_amount"], "Wrong redacted validation result")
        state, audit = host.finish()
        require(state == tuple(case["final"]), "Independent Counter state did not match")
        require([name for name, code in audit if code == 0] == [row[0] for row in case["calls"]],
                "Native action audit did not match wire execution")


def raw_post(host, size):
    return (
        f"POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:{host.port}\r\n"
        f"Authorization: Bearer {host.token}\r\nContent-Type: application/json\r\n"
        f"Content-Length: {size}\r\n\r\n"
    ).encode("ascii")


def limits(executable):
    with CounterHost(executable) as host:
        for extra in (
            {"X-Fill": "a" * 2100},
            {f"X-{i}": "a" for i in range(33)},
            {f"X-{i}": "a" * 1800 for i in range(10)},
        ):
            try:
                status = host.http("{}", extra=extra)[0]
            except (ConnectionResetError, http.client.RemoteDisconnected):
                # The connection may close before sending a status when header parsing stops.
                continue
            require(status in (400, 431), "Header budget was not enforced")
        require(host.http(" " * (64 * 1024 + 1))[0] == 413, "Oversized wire body was accepted")

        # Ordinary authenticated keep-less pings exercise the steady-clock admission budget.
        admitted = 0
        for request_id in range(36):
            ping = {"jsonrpc": "2.0", "id": request_id, "method": "ping"}
            status, headers, _ = host.http(json.dumps(ping))
            if status == 429:
                require(headers.get("Retry-After") == "1", "Missing Retry-After")
                break
            require(status == 200, "Unexpected admission result")
            admitted += 1
        else:
            raise AssertionError("Rate limiter did not reject the burst")
        require(admitted >= 15, "Burst capacity was unexpectedly low")
        time.sleep(0.35)
        require(host.http('{"jsonrpc":"2.0","id":36,"method":"ping"}')[0] == 200,
                "Request budget did not refill")

    with CounterHost(executable) as host:
        with socket.create_connection(("127.0.0.1", host.port), timeout=3) as peer:
            peer.sendall(raw_post(host, 100))
            started = time.monotonic()
            peer.settimeout(0.10)
            while time.monotonic() - started < 7:
                try:
                    peer.sendall(b" ")
                    reply = peer.recv(256)
                    if not reply or b"HTTP/" in reply:
                        break
                except socket.timeout:
                    time.sleep(0.55)
                except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                    break
            elapsed = time.monotonic() - started
            require(3.5 <= elapsed <= 6.4, f"Slow-body absolute deadline was {elapsed:.2f}s")
        require(host.finish()[0] == (0, 0), "Incomplete input changed Counter state")

    with CounterHost(executable) as host, contextlib.ExitStack() as accepted:
        # Hold four worker sockets and fill the 16 waiting slots on this disposable listener.
        for _ in range(20):
            accepted.enter_context(socket.create_connection(("127.0.0.1", host.port), timeout=1))
        try:
            with socket.create_connection(("127.0.0.1", host.port), timeout=1) as excess:
                excess.settimeout(1)
                require(excess.recv(1) == b"", "The excess socket was retained")
        except (ConnectionResetError, ConnectionAbortedError):
            pass
        require(host.finish()[0] == (0, 0), "Stopping a full listener changed Counter state")


def slow_header(executable):
    with CounterHost(executable) as host:
        with socket.create_connection(("127.0.0.1", host.port), timeout=3) as peer:
            peer.sendall(b"POST /mcp HTTP/1.1\r\nX-Partial: ")
            started = time.monotonic()
            peer.settimeout(0.05)
            while time.monotonic() - started < 4:
                try:
                    peer.sendall(b" ")
                    if peer.recv(256) == b"":
                        break
                except socket.timeout:
                    time.sleep(0.25)
                except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                    break
            elapsed = time.monotonic() - started
            require(1.3 <= elapsed <= 3.5, f"Incomplete header lifetime was {elapsed:.2f}s")
        host.initialize()
        _, audit = host.finish()
        require(not audit, "An incomplete header reached native action execution")


def live_codex(executable, codex, approve_counter_mutations):
    with CounterHost(executable) as host, tempfile.TemporaryDirectory(prefix="parity-counter-") as work:
        cli_env = host.codex_environment()
        config = [
            f'mcp_servers.parity.url="http://127.0.0.1:{host.port}/mcp"',
            f'mcp_servers.parity.bearer_token_env_var="{BEARER_VARIABLE}"',
            "mcp_servers.parity.required=true",
        ]
        if approve_counter_mutations:
            config.extend((
                'mcp_servers.parity.enabled_tools=["counter.query","counter.increment",'
                '"counter.decrement","counter.reset"]',
                'mcp_servers.parity.tools={"counter.increment"={approval_mode="approve"},'
                '"counter.decrement"={approval_mode="approve"},'
                '"counter.reset"={approval_mode="approve"}}',
            ))
        command = [codex, "-a", "never", "--disable", "shell_tool"]
        for setting in config:
            command.extend(("-c", setting))
        command.extend((
            "exec", "--ignore-user-config", "--ephemeral", "--sandbox", "read-only",
            "--skip-git-repo-check", "--json",
            "Use only the Parity MCP Counter tools. Read the Counter, increment by 7, "
            "decrement by 2, and read again. Then reset it and read again. "
            "Each action should finish before the next. Finally attempt increment by 0 "
            "once to verify validation; a tool error is expected. Do not retry mutations.",
        ))
        result = subprocess.run(command, cwd=work, env=cli_env, capture_output=True, text=True,
                                timeout=150, check=False)
        state, audit = host.finish()
        expected = ["counter.query", "counter.increment", "counter.decrement",
                    "counter.query", "counter.reset", "counter.query"]
        successful = [name for name, code in audit if code == 0]
        invalid = ("counter.increment", 1) in audit
        print(f"Codex exit={result.returncode}, owner-state={state}, native-audit={audit}")
        passed = result.returncode == 0 and state == (0, 3) and successful == expected and invalid
        if not passed:
            diagnostic = (result.stderr + "\n" + result.stdout).replace(host.token, "[redacted]")
            for line in diagnostic.splitlines()[-8:]:
                print(line[:512])
        require(passed, "Live Codex client outcome did not match the native Counter evidence")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("counter_host", type=lambda path: str(Path(path).resolve()))
    groups = {"limits": limits, "conformance": conformance, "counter": counter,
              "slow_header": slow_header}
    parser.add_argument("group", choices=(*groups, "live"))
    parser.add_argument("--codex", default="codex")
    parser.add_argument("--approve-counter-mutations", action="store_true")
    args = parser.parse_args()
    if args.group == "live":
        live_codex(args.counter_host, args.codex, args.approve_counter_mutations)
    else:
        groups[args.group](args.counter_host)
        print(f"MCP independent {args.group} passed")


if __name__ == "__main__":
    main()
