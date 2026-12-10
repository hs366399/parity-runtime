"""Exercise Vault through real CLI processes and an independent authenticated HTTP client."""

import argparse
import ctypes
from ctypes import wintypes
import hashlib
import http.client
import json
import os
from pathlib import Path
import queue
import random
import secrets
import subprocess
import tempfile
import threading
import time


VERSION = "2025-11-25"
BEARER = "PARITY_VAULT_MCP_BEARER"
CONFIG = "PARITY_VAULT_CONFIG"
ACTIONS = {
    "repository.status", "profile.define", "profile.list", "profile.get", "profile.set_enabled",
    "snapshot.create", "snapshot.list", "snapshot.get", "snapshot.entries", "snapshot.compare",
    "snapshot.verify", "snapshot.restore", "job.list", "job.get", "job.cancel", "job.result",
    "schedule.define", "schedule.list", "schedule.get", "schedule.set_enabled",
}
VAULT_MANIFEST = "cea17fe314ba4d8dc30fb34879970f6d6e56496969885cf9f5cdbb462db04bf2"
NULLABLE = {
    "profile.define": ("profile",),
    **{action: ("cursor", "limit") for action in (
        "profile.list", "snapshot.list", "snapshot.entries", "job.list", "job.result", "schedule.list")},
}


def require(condition, message):
    if not condition:
        raise AssertionError(message)


class ProcessMemory(ctypes.Structure):
    _fields_ = [("size", wintypes.DWORD), ("faults", wintypes.DWORD),
                ("peak", ctypes.c_size_t), ("working", ctypes.c_size_t),
                ("pools", ctypes.c_size_t * 6)]


def process_sample(process):
    handle = wintypes.HANDLE(int(process._handle))
    memory = ProcessMemory(size=ctypes.sizeof(ProcessMemory))
    times = [wintypes.FILETIME() for _ in range(4)]
    require(ctypes.windll.psapi.GetProcessMemoryInfo(handle, ctypes.byref(memory), memory.size),
            "Cannot sample Vault working set")
    require(ctypes.windll.kernel32.GetProcessTimes(handle, *(ctypes.byref(value) for value in times)),
            "Cannot sample Vault CPU time")
    ticks = sum((value.dwHighDateTime << 32) + value.dwLowDateTime for value in times[2:])
    return memory.peak, ticks


def json_record(path):
    digest, body = path.read_bytes().split(b"\n", 1)
    require(hashlib.sha256(body).hexdigest().encode() == digest, "Bad catalog checksum")
    return json.loads(body)


def journal(root, kind):
    paths = sorted((root / "repo").glob("commit-*.json"), key=lambda path: int(path.stem[7:]))
    return [record["value"] for path in paths if (record := json_record(path))["kind"] == kind]


def closed_object(properties, required=None):
    return {"type": "object", "properties": properties, "additionalProperties": False,
            "required": list(properties) if required is None else required}


def json_schema(descriptor):
    kind = descriptor["kind"]
    if kind == "record":
        return closed_object({field["name"]: json_schema(field["type"]) for field in descriptor["fields"]})
    if kind == "optional":
        return {"anyOf": [json_schema(descriptor["value"]), {"type": "null"}]}
    if kind == "list":
        return {"type": "array", "items": json_schema(descriptor["items"]), "maxItems": 256}
    if kind.startswith(("int", "uint")):
        signed = kind.startswith("int")
        bits = int(kind.removeprefix("int" if signed else "uint"))
        return {"type": "integer", "minimum": -(2 ** (bits - 1)) if signed else 0,
                "maximum": 2 ** (bits - signed) - 1}
    return {"type": {"utf8_string": "string", "bool": "boolean"}[kind]}


def check_descriptors(manifest, tools):
    data = manifest.read_bytes()
    require(hashlib.sha256(data).hexdigest() == VAULT_MANIFEST, "Frozen Vault manifest drifted")
    declarations = {item["id"]: item for item in json.loads(data)["actions"]}
    require(set(declarations) == ACTIONS and set(tools) == ACTIONS, "Vault inventory drifted")
    for name, action in declarations.items():
        inputs = {arg["name"]: {**json_schema(arg["type"]), **arg.get("range", {})}
                  for arg in action["arguments"]}
        output = closed_object({"value": json_schema(action["result"]), "changed": {"type": "boolean"},
                                "revision": json_schema({"kind": "uint64"})}, ["value", "changed"])
        annotations = {"read": {"readOnlyHint": True},
                       "mutate_destructive": {"destructiveHint": True}}.get(action["risk"], {})
        tool = tools[name]
        require(tool["description"] == action["description"] and
                tool["inputSchema"] == closed_object(inputs) and tool["outputSchema"] == output and
                tool.get("annotations", {}) == annotations,
                f"{name} drifted from its frozen descriptor")


def fixture(root, dataset):
    for name in ("source", "private", "repo", "restore", "agent-restore"):
        (root / name).mkdir()
    (root / "source" / "empty").mkdir()
    (root / "source" / "nested").mkdir()
    files = {"same.bin": bytes(range(256)) * 2048, "nested/κόσμος.txt": b"real bytes", "zero": b""}
    if dataset != "small":
        rng = random.Random(90123)
        count = {"mixed": 280, "larger": 2000}[dataset]
        for index in range(count):
            size = (64, 4096, 65536, 262144)[index % 4]
            files[f"nested/data-{index:04}.bin"] = rng.randbytes(size)
    for name, payload in files.items():
        (root / "source" / name).write_bytes(payload)
    (root / "source" / "exclude").mkdir()
    (root / "source" / "exclude" / "never-include.txt").write_bytes(b"excluded data")
    (root / "private" / "restricted.txt").write_bytes(b"private fixture")
    policy = {
        "repository": str(root / "repo"),
        "sources": [
            {"id": "10", "path": str(root / "source"), "agent": True, "exclusions": [["exclude"]]},
            {"id": "11", "path": str(root / "private")},
        ],
        "destinations": [
            {"id": "20", "path": str(root / "restore")},
            {"id": "21", "path": str(root / "agent-restore"), "agent": True},
        ],
        "localRestore": True,
        "operatorObserveAgent": True,
        "agent": {"enabled": True, "write": True, "backup": True, "restore": True, "port": 0},
    }
    config = root / "operator-policy.json"
    config.write_text(json.dumps(policy), encoding="utf-8")
    return config, files


class Console:
    def __init__(self, executable, config):
        self.binary = str(executable)
        self.environment = {**os.environ, CONFIG: str(config)}
        self.environment.pop(BEARER, None)

    def cli(self, name, arguments=None, *, status=0):
        complete = subprocess.run(
            [self.binary, "--parity-output=json", *name.split("."),
             *([] if arguments is None else ["--parity-args-json", json.dumps(arguments)])],
            env=self.environment, capture_output=True, timeout=90, check=False)
        require(complete.returncode == status,
                f"{name} exited {complete.returncode}: {complete.stdout[:380]!r} {complete.stderr[:240]!r}")
        envelope = json.loads(complete.stdout)
        require(envelope["schema"] == 1, "Wrong CLI output schema")
        if status:
            return envelope
        require(envelope["ok"], "CLI operation reported denial")
        return envelope["value"]

    def initialize(self):
        initialized = subprocess.run([self.binary, "--headless", "--", "--initialize"],
                                     env=self.environment, capture_output=True, timeout=20)
        require(initialized.returncode == 0,
                f"Initialization failed: {initialized.stdout[:320]!r} {initialized.stderr[:280]!r}")


class Session:
    def __init__(self, console, initialize=True, cwd=None):
        self.initialize = initialize
        self.token = secrets.token_hex(32)
        self.process = subprocess.Popen(
            [console.binary, "--interactive", "--", "--mcp"],
            env={**console.environment, BEARER: self.token}, cwd=cwd,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8")
        self.output = queue.Queue()
        self.private_diagnostic = False

        def drain():
            for line in self.process.stdout:
                self.output.put(line.rstrip())
            self.output.put(None)

        def diagnostic():
            for line in self.process.stderr:
                self.private_diagnostic |= self.token in line

        self.stdout = threading.Thread(target=drain, daemon=True)
        self.stderr = threading.Thread(target=diagnostic, daemon=True)
        self.stdout.start()
        self.stderr.start()
        self.id = 0
        self.credit = 12.0
        self.refill = time.monotonic()

    def __enter__(self):
        try:
            ready = self.output.get(timeout=12)
            require(ready and ready.startswith("VAULT_MCP_PORT="), f"MCP startup failed: {ready!r}")
            self.port = int(ready.split("=", 1)[1])
            if self.initialize:
                welcome = self.rpc("initialize", {"protocolVersion": VERSION, "capabilities": {},
                                                   "clientInfo": {"name": "vault-independent", "version": "1"}},
                                   initialize=True)
                require(welcome["result"]["protocolVersion"] == VERSION, "Wrong MCP protocol")
                self.rpc("notifications/initialized", notification=True)
            return self
        except BaseException:
            self.__exit__(None, None, None)
            raise

    def __exit__(self, error_type, error, trace):
        if self.process.poll() is None:
            try:
                self.process.stdin.write(":quit\n")
                self.process.stdin.flush()
                self.process.wait(timeout=10)
            except (OSError, subprocess.TimeoutExpired):
                self.process.kill()
                self.process.wait(timeout=5)
        self.stdout.join(timeout=3)
        self.stderr.join(timeout=3)
        for stream in (self.process.stdin, self.process.stdout, self.process.stderr):
            stream.close()
        if error_type is None:
            require(self.process.returncode == 0 and not self.private_diagnostic,
                    "Managed CLI failed to close or leaked a credential")

    def exchange(self, message, *, initialize=False, authorized=True):
        if authorized:
            now = time.monotonic()
            self.credit = min(12.0, self.credit + (now - self.refill) / 0.255)
            if self.credit < 1:
                time.sleep((1 - self.credit) * 0.255)
                self.credit = 1
            self.refill = time.monotonic()
            self.credit -= 1
        headers = {"Accept": "application/json, text/event-stream", "Content-Type": "application/json"}
        if authorized:
            headers["Authorization"] = "Bearer " + self.token
        if not initialize:
            headers["MCP-Protocol-Version"] = VERSION
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=8)
        try:
            connection.request("POST", "/mcp", json.dumps(message), headers)
            reply = connection.getresponse()
            body = reply.read()
            require(self.token.encode() not in body, "MCP leaked bearer data")
            return reply.status, body
        finally:
            connection.close()

    def rpc(self, method, params=None, *, initialize=False, notification=False):
        self.id += 1
        message = {"jsonrpc": "2.0", "method": method}
        if not notification:
            message["id"] = self.id
        if params is not None:
            message["params"] = params
        status, body = self.exchange(message, initialize=initialize)
        if notification:
            require(status == 202 and not body, "Wrong notification result")
            return None
        require(status == 200, f"MCP HTTP {status} for {method}")
        reply = json.loads(body)
        require(reply["id"] == self.id and reply["jsonrpc"] == "2.0", "Wrong RPC envelope")
        return reply

    def tools(self):
        tools = {}
        params = {}
        while True:
            page = self.rpc("tools/list", params)["result"]
            tools.update((tool["name"], tool) for tool in page["tools"])
            if not page.get("nextCursor"):
                return tools
            params = {"cursor": page["nextCursor"]}

    def call(self, name, arguments=None, *, denied=False):
        values = {**dict.fromkeys(NULLABLE.get(name, ())), **(arguments or {})}
        reply = self.rpc("tools/call", {"name": name, "arguments": values})
        if denied:
            require("error" in reply or reply.get("result", {}).get("isError"), f"{name} was permitted")
            return reply
        require("error" not in reply and not reply["result"].get("isError"),
                f"{name} was refused: {reply!r}")
        structured = reply["result"]["structuredContent"]
        return structured["value"] if "value" in structured else structured

    def until(self, receipt):
        job = receipt["job"]
        deadline = time.monotonic() + 85
        while time.monotonic() < deadline:
            reply = self.call("job.get", {"job": job})
            if reply["status"] not in {"running", "cancelling"}:
                return reply
            time.sleep(0.01)
        raise AssertionError("MCP job did not settle")

    def local(self, command):
        self.process.stdin.write(command + "\n")
        self.process.stdin.flush()
        result = self.output.get(timeout=8)
        require(result is not None and self.token not in result, "Invalid human CLI response")
        return result


def entries(call, snapshot):
    token = None
    ids = {}
    while True:
        page = call("snapshot.entries", {"snapshot": snapshot, **({"cursor": token} if token else {})})
        for row in page["items"]:
            require(row["name"] not in ids, "Entry repeated in stable paging")
            ids[row["name"]] = row
        token = page.get("cursor")
        if not token:
            return ids


def timed(call, timing, name, args):
    begin = time.perf_counter_ns()
    result = call(name, args)
    timing[name] = (time.perf_counter_ns() - begin) // 1000
    return result


def smoke(executable, root, dataset, manifest=None, codex=None):
    config, originals = fixture(root, dataset)
    console = Console(executable, config)
    console.initialize()
    timing = {}
    status = timed(console.cli, timing, "repository.status", None)
    profile = console.cli("profile.define", {"name": "managed", "source": "10", "exclusions": [],
                                             "expectedRevision": status["revision"]})["id"]
    local_private = console.cli("profile.define", {"name": "private", "source": "11", "exclusions": [],
                                                   "expectedRevision": console.cli("repository.status")["revision"]})
    first = timed(console.cli, timing, "snapshot.create", {"profile": profile})
    require(first["terminal"]["status"] == "succeeded", "One-shot exited without completed snapshot")
    baseline = first["terminal"]["result"]
    written = console.cli("snapshot.get", {"snapshot": baseline})
    require(int(written["storedBytes"]) == sum(map(len, originals.values())), "Wrong initial stored bytes")
    local_page = console.cli("snapshot.entries", {"snapshot": baseline})
    timing["one_shot_bytes"] = sum(map(len, originals.values()))
    first_job = first["job"]

    with Session(console) as host:
        idle_start = time.perf_counter_ns()
        _, before_idle = process_sample(host.process)
        time.sleep(0.16)
        _, after_idle = process_sample(host.process)
        timing["idle_us"] = (time.perf_counter_ns() - idle_start) // 1000
        timing["idle_cpu_100ns"] = after_idle - before_idle
        require(host.call("snapshot.entries", {"snapshot": baseline})["items"] == local_page["items"],
                "CLI and MCP entry pages disagree")
        source_rows = entries(host.call, baseline)
        require("exclude" not in source_rows and "exclude/never-include.txt" not in source_rows,
                "Configured exclusion escaped the backup scope")
        for name, value in originals.items():
            digest = hashlib.sha256(value).hexdigest()
            require(source_rows[name]["digest"] == digest and
                    (root / "repo" / f"blob-{digest}").read_bytes() == value,
                    "Backup does not match the independent bytes")
        claimed = host.tools()
        require(set(claimed) == ACTIONS, f"MCP inventory differs: {sorted(set(claimed) ^ ACTIONS)}")
        if manifest:
            check_descriptors(manifest, claimed)
        status, _ = host.exchange({"jsonrpc": "2.0", "id": 9, "method": "tools/list"}, authorized=False)
        require(status == 401, "Unauthenticated Vault discovery was permitted")
        require(host.call("repository.status")["id"] == json_record(root / "repo" / "vault.json")["repository"],
                "Repository ID differs from the native catalog")
        require([value["id"] for value in host.call("profile.list")["items"]] == [profile], "Profile scope leaked")
        host.call("profile.get", {"profile": local_private["id"]}, denied=True)
        host.call("job.get", {"job": first_job}, denied=True)
        host.call("snapshot.restore", {"snapshot": baseline, "destination": "20",
                   "entries": [source_rows["same.bin"]["id"]]}, denied=True)
        require(profile in host.local("profile get --profile " + profile), "Interactive CLI could not see profile")
        require(host.call("profile.get", {"profile": profile})["name"] == "managed", "Agent profile read")
        require(host.call("snapshot.list", {"profile": profile})["items"][0]["id"] == baseline,
                "MCP did not see the CLI commit")

        begin = time.perf_counter_ns()
        admitted = host.call("snapshot.create", {"profile": profile})
        owner_query_start = time.perf_counter_ns()
        require(json_record(root / "repo" / "vault.json")["repository"] in host.local("repository status"),
                "Owner catalog query failed during a managed job")
        timing["interactive_query_after_admission_us"] = (time.perf_counter_ns() - owner_query_start) // 1000
        repeat = host.until(admitted)
        timing["managed_repeat_us"] = (time.perf_counter_ns() - begin) // 1000
        repeat_id = repeat["result"]
        require(repeat["status"] == "succeeded" and
                host.call("snapshot.get", {"snapshot": repeat_id})["storedBytes"] == "0",
                "Repeat backup allocated new objects")
        require(repeat_id in host.local("snapshot get --snapshot " + repeat_id),
                "Local CLI did not see the same MCP commit")
        require(host.call("job.result", {"job": repeat["id"]})["job"]["result"] == repeat_id,
                "MCP could not retrieve its durable terminal result")
        (root / "source" / "same.bin").write_bytes(b"changed")
        newer = host.until(host.call("snapshot.create", {"profile": profile}))["result"]
        begin = time.perf_counter_ns()
        compared = host.until(host.call("snapshot.compare", {"before": baseline, "after": newer}))
        timing["managed_compare_us"] = (time.perf_counter_ns() - begin) // 1000
        changes = host.call("job.result", {"job": compared["id"]})["changes"]
        require([(row["kind"], row["name"]) for row in changes] == [("modified", "same.bin")],
                "Independent comparison mismatch")
        begin = time.perf_counter_ns()
        checked = host.until(host.call("snapshot.verify", {"snapshot": baseline}))
        timing["managed_verify_us"] = (time.perf_counter_ns() - begin) // 1000
        require(checked["status"] == "succeeded" and checked["integrity"] == "none", "MCP verify failed")
        begin = time.perf_counter_ns()
        restored = host.until(host.call("snapshot.restore", {"snapshot": baseline, "destination": "21",
            "entries": [source_rows["same.bin"]["id"], source_rows["nested/κόσμος.txt"]["id"]]}))
        timing["managed_restore_us"] = (time.perf_counter_ns() - begin) // 1000
        timing["managed_restore_bytes"] = len(originals["same.bin"]) + len(originals["nested/κόσμος.txt"])
        require(restored["status"] == "succeeded" and
                all(value["disposition"] == "published" for value in
                    host.call("job.result", {"job": restored["id"]})["restored"]),
                "MCP restore had no publication receipts")
        for name in ("same.bin", "nested/κόσμος.txt"):
            require((root / "agent-restore" / name).read_bytes() == originals[name], "Restored bytes differ")
        require((root / "source" / "same.bin").read_bytes() == b"changed", "Restore touched the source")

        revision = host.call("repository.status")["revision"]
        disabled = host.call("profile.set_enabled", {"profile": profile, "enabled": False,
                                                    "expectedRevision": revision})
        host.call("profile.set_enabled", {"profile": profile, "enabled": True,
                                          "expectedRevision": revision}, denied=True)
        enabled = host.call("profile.set_enabled", {"profile": profile, "enabled": True,
                                                   "expectedRevision": disabled["revision"]})
        schedule = host.call("schedule.define", {"profile": profile, "hour": 1, "minute": 5,
                                                "expectedRevision": enabled["revision"]})
        require(host.call("schedule.list")["items"][0]["id"] == schedule["id"] and
                host.call("schedule.get", {"schedule": schedule["id"]})["minute"] == 5,
                "Schedule readback failed")
        host.call("schedule.set_enabled", {"schedule": schedule["id"], "enabled": False,
                                          "expectedRevision": schedule["revision"]})
        require(host.call("job.list")["items"], "Empty agent job list")
        host.call("job.cancel", {"job": checked["id"]}, denied=True)
        prior_jobs = journal(root, "job.begin")
        host.call("schedule.define", {"profile": profile, "hour": 24, "minute": 0,
                                      "expectedRevision": enabled["revision"]}, denied=True)
        host.call("snapshot.restore", {"snapshot": baseline, "destination": "21", "entries": []}, denied=True)
        require(journal(root, "job.begin") == prior_jobs, "Invalid operation admitted a durable job")
        scratch = host.call("profile.define", {"source": "10", "name": "Agent fixture", "exclusions": [],
                                              "expectedRevision": host.call("repository.status")["revision"]})
        require(scratch["id"] != profile, "Agent could not create a scoped profile")

        timing["managed_peak_working_bytes"], _ = process_sample(host.process)

    if codex:
        with Session(console, initialize=False) as host:
            live_smoke(host, codex, baseline, root)
    terminal = console.cli("job.result", {"job": first_job})
    require(terminal["job"]["result"] == baseline, "One-shot restart lost terminal job")
    local = timed(console.cli, timing, "snapshot.restore", {"snapshot": baseline, "destination": "20",
                                            "entries": [source_rows["zero"]["id"]]})
    require(local["terminal"]["status"] == "succeeded" and (root / "restore" / "zero").read_bytes() == b"",
            "One-shot CLI restore failed")
    if dataset == "small":
        help_output = subprocess.run([console.binary, "--help"], env=console.environment,
                                     capture_output=True, check=True, timeout=20).stdout.decode("utf-8")
        require(all(action.replace(".", " ") in help_output for action in ACTIONS),
                "Generated CLI help omitted a Vault operation")
        require(console.cli("job.get", {"job": first_job})["status"] == "succeeded" and
                console.cli("job.list")["items"], "Operator job queries")
        console.cli("job.cancel", {"job": first_job}, status=4)
        require({row["id"] for row in console.cli("profile.list")["items"]} >=
                {profile, local_private["id"]}, "Operator profile inventory")
        require(console.cli("profile.get", {"profile": profile})["id"] == profile and
                baseline in {row["id"] for row in console.cli("snapshot.list", {"profile": profile})["items"]},
                "Operator snapshot inventory")
        compared = console.cli("snapshot.compare", {"before": baseline, "after": newer})
        verified = console.cli("snapshot.verify", {"snapshot": baseline})
        require(compared["terminal"]["status"] == "succeeded" and
                verified["terminal"]["integrity"] == "none", "One-shot compare and verify")
        require(console.cli("job.result", {"job": compared["job"]})["changes"] == changes,
                "CLI and MCP comparison pages differ")
        updated = console.cli("profile.set_enabled", {"profile": local_private["id"], "enabled": False,
                                                      "expectedRevision": console.cli("repository.status")["revision"]})
        rule = console.cli("schedule.define", {"profile": local_private["id"], "hour": 3, "minute": 10,
                                               "expectedRevision": updated["revision"]})
        require(console.cli("schedule.get", {"schedule": rule["id"]})["minute"] == 10 and
                console.cli("schedule.list")["items"][0]["id"] == rule["id"], "Local schedule queries")
        console.cli("schedule.set_enabled", {"schedule": rule["id"], "enabled": False,
                                             "expectedRevision": rule["revision"]})
    timing["size"] = dataset
    timing["files"] = len(originals)
    print(json.dumps(timing, sort_keys=True))


def held_job(executable, held, root):
    config, _ = fixture(root, "small")
    operator = Console(executable, config)
    operator.initialize()
    profile = operator.cli("profile.define", {"name": "held fixture", "source": "10", "exclusions": [],
                                               "expectedRevision": "0"})["id"]
    with Session(Console(held, config)) as host:
        receipt = host.call("snapshot.create", {"profile": profile})
        job = receipt["job"]
        require(host.call("job.get", {"job": job})["status"] == "running", "Agent job was not active")
        require(json.loads(host.local("job get --job " + job))["status"] == "running",
                "Operator could not observe the active agent job")
        require(journal(root, "job.begin") and not journal(root, "job.finish"),
                "Owner had already published a terminal record")
        require("running" in host.local("job get --job " + job), "Owner read changed the active job")
        require(host.call("job.cancel", {"job": job})["status"] == "cancelling", "Agent cancel was not admitted")
        require(host.until(receipt)["status"] == "cancelled", "Agent cancellation did not settle")

        local_job = json.loads(host.local("snapshot create --profile " + profile))["job"]
        host.call("job.cancel", {"job": local_job}, denied=True)
        require(json.loads(host.local("job get --job " + local_job))["status"] == "running",
                "Denied agent call affected the active operator job")
        require(json.loads(host.local("job cancel --job " + local_job))["status"] == "cancelling",
                "Operator cancellation was not admitted")
        when = time.monotonic() + 8
        while time.monotonic() < when:
            if json.loads(host.local("job get --job " + local_job))["status"] == "cancelled":
                break
            time.sleep(0.02)
        else:
            raise AssertionError("Operator cancellation did not settle")

    require(not journal(root, "snapshot.job") and
            {row["id"] for row in journal(root, "job.finish")} == {local_job, job},
            "Cancellation did not preserve committed snapshot state")
    require(operator.cli("job.get", {"job": local_job})["status"] == "cancelled",
            "Operator cancellation did not survive reopening")


def live_smoke(host, executable, snapshot, root):
    home = root / "disposable-client"
    home.mkdir()
    env = {**os.environ, BEARER: host.token, "NO_PROXY": "127.0.0.1", "no_proxy": "127.0.0.1"}
    url = f"http://127.0.0.1:{host.port}/mcp"
    process = subprocess.run(
        [executable, "-a", "never", "--disable", "shell_tool",
         "-c", f'mcp_servers.vault.url="{url}"', "-c", f'mcp_servers.vault.bearer_token_env_var="{BEARER}"',
         "-c", "mcp_servers.vault.required=true", "exec", "--ignore-user-config", "--ephemeral",
         "--sandbox", "read-only", "--skip-git-repo-check", "--json", "--",
         "Use only the Vault MCP snapshot.get tool to read snapshot " + snapshot + ". Report its ID."],
        cwd=home, env=env, capture_output=True, check=False, timeout=100)
    require(host.token.encode() not in process.stdout + process.stderr, "Independent client exposed its bearer")
    if process.returncode:
        diagnostic = process.stderr.decode("utf-8", errors="replace").strip().splitlines()
        raise AssertionError(f"Independent Codex client exited {process.returncode}: {'; '.join(diagnostic[-3:])[:700]}")
    events = [json.loads(line) for line in process.stdout.splitlines() if line.startswith(b"{")]
    matched = [item for event in events if event.get("type") == "item.completed"
               for item in [event.get("item", {})]
               if item.get("type") == "mcp_tool_call" and item.get("tool") == "snapshot.get"
               and item.get("status") == "completed" and snapshot in json.dumps(item.get("result", {}))]
    require(matched, "Codex did not return the independently observed snapshot")
    print("Vault external client read the known committed snapshot.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("executable", type=Path)
    parser.add_argument("--dataset", choices=("small", "mixed", "larger"), default="small")
    parser.add_argument("--manifest", type=Path)
    parser.add_argument("--held-fixture", type=Path)
    parser.add_argument("--codex")
    opts = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="vault-reference-", dir=Path.cwd()) as temporary:
        root = Path(temporary)
        if opts.held_fixture:
            held_root = root / "held"
            held_root.mkdir()
            held_job(opts.executable.resolve(), opts.held_fixture.resolve(), held_root)
        smoke(opts.executable.resolve(), root, opts.dataset, opts.manifest, opts.codex)
