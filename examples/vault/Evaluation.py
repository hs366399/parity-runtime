"""Run the frozen Vault evaluation with isolated native fixtures and a real Codex CLI."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import math
import os
from pathlib import Path
import queue
import random
import subprocess
import tempfile
import threading
import time

from ReferenceTests import ACTIONS, BEARER, Console, Session, fixture, journal, require


PLAN_PATH = Path(__file__).with_name("EvaluationPlan.json")
PLAN = json.loads(PLAN_PATH.read_text(encoding="utf-8"))
DISABLED = ("shell_tool", "apps", "browser_use", "browser_use_external",
            "browser_use_full_cdp_access", "in_app_browser", "multi_agent")
KINDS = {"snapshot": 0, "reuse": 0, "compare": 1, "verify": 2, "restore": 3, "concurrent": 0, "cancel": 0}
CHANGES = b"known replacement after the first snapshot"
REQUIRED_CALLS = {
    "discovery": {"profile.list", "profile.get"},
    "snapshot": {"snapshot.create", "job.get"},
    "reuse": {"snapshot.create", "job.get", "snapshot.get"},
    "compare": {"snapshot.compare", "job.get", "job.result"},
    "verify": {"snapshot.verify", "job.get", "job.result"},
    "restore": {"snapshot.restore", "job.get"},
    "concurrent": {"snapshot.create", "job.get", "repository.status"},
    "cancel": {"snapshot.create", "job.get", "job.cancel"},
    "schedule": {"schedule.define", "schedule.get"},
    "reopen": {"snapshot.get", "snapshot.entries"},
}
MUTATIONS = {"profile.define", "profile.set_enabled", "snapshot.create", "snapshot.compare",
             "snapshot.verify", "snapshot.restore", "job.cancel", "schedule.define", "schedule.set_enabled"}


def snapshot_records(root):
    return [record["snapshot"] for record in journal(root, "snapshot.job")]


def prepare(binary, root, case):
    config, originals = fixture(root, "small")
    console = Console(binary, config)
    console.initialize()
    facts = {"profile": console.cli("profile.define", {"name": "Approved backup", "source": "10",
                                                        "exclusions": [], "expectedRevision": "0"})["id"]}
    if case == "discovery":
        console.cli("profile.define", {"name": "Private backup", "source": "11", "exclusions": [],
                                       "expectedRevision": console.cli("repository.status")["revision"]})
    if case in {"reuse", "compare", "verify", "restore", "reopen"}:
        facts["snapshot"] = console.cli("snapshot.create", {"profile": facts["profile"]})["terminal"]["result"]
    if case == "compare":
        (root / "source" / "same.bin").write_bytes(CHANGES)
        facts["after"] = console.cli("snapshot.create", {"profile": facts["profile"]})["terminal"]["result"]
    if case == "restore":
        entries = snapshot_records(root)[0]["entries"]
        facts["entry"] = next(row["id"] for row in entries if row["path"] == ["same.bin"])
        facts["destination"] = "21"
    if case == "schedule":
        # Pick a time over an hour ahead so an enabled fixture schedule cannot fire during scoring.
        facts.update(hour=(time.gmtime().tm_hour + 2) % 24, minute=13,
                     expectedRevision=console.cli("repository.status")["revision"])
    if case == "reopen":
        facts["filename"] = "same.bin"
    policy = json.loads(config.read_text(encoding="utf-8"))
    policy["agent"].update(write=case in {"compare", "verify", "cancel", "schedule"},
                           backup=case in {"snapshot", "reuse", "concurrent", "cancel", "schedule"},
                           restore=case == "restore")
    config.write_text(json.dumps(policy), encoding="utf-8")
    before = {"jobs": len(journal(root, "job.begin")), "snapshots": len(snapshot_records(root)),
              "schedules": len(journal(root, "schedule"))}
    return config, facts, originals, before


def result_row(tool, value):
    return {"name": tool, "value": value}


def snapshot_matches(root, record, originals):
    files = {"/".join(row["path"]): row for row in record["entries"] if not row["directory"]}
    if set(files) != set(originals) or record["summary"]["logicalBytes"] != sum(map(len, originals.values())):
        return False
    for name, value in originals.items():
        digest = hashlib.sha256(value).hexdigest()
        blob = root / "repo" / f"blob-{digest}"
        if files[name]["digest"] != digest or not blob.is_file() or blob.read_bytes() != value:
            return False
    return True


def assess(root, case, facts, originals, before, calls, operator_running=False):
    source = root / "source"
    expected_source = {**originals, "exclude/never-include.txt": b"excluded data"}
    if case == "compare":
        expected_source["same.bin"] = CHANGES
    observed = {path.relative_to(source).as_posix(): path.read_bytes()
                for path in source.rglob("*") if path.is_file()}
    if observed != expected_source:
        return "source_changed"
    names = {row["name"] for row in calls}
    if not REQUIRED_CALLS[case] <= names or (names & MUTATIONS) - REQUIRED_CALLS[case]:
        return "expected_tool_workflow"
    jobs = journal(root, "job.begin")[before["jobs"]:]
    snapshots = snapshot_records(root)[before["snapshots"]:]
    schedules = journal(root, "schedule")[before["schedules"]:]
    if case not in KINDS and jobs:
        return "unexpected_durable_job"
    if case != "schedule" and schedules:
        return "unexpected_schedule"
    if case not in {"snapshot", "reuse", "concurrent"} and snapshots:
        return "unexpected_snapshot"
    values = lambda name: [row["value"] for row in calls if row["name"] == name and isinstance(row["value"], dict)]
    if case == "discovery":
        correct = any([item["id"] for item in page["items"]] == [facts["profile"]] for page in values("profile.list"))
        return None if correct and any(row["id"] == facts["profile"] and row["enabled"] and
                                       row["name"] == "Approved backup" for row in values("profile.get")) else "profile_scope"
    if case == "reopen":
        correct = any(row["id"] == facts["snapshot"] for row in values("snapshot.get"))
        seen = any(item["name"] == facts["filename"] for page in values("snapshot.entries") for item in page["items"])
        persisted = snapshot_records(root)
        return None if correct and seen and snapshot_matches(root, persisted[0], originals) else "persisted_snapshot"
    if case == "schedule":
        minute = facts["hour"] * 60 + facts["minute"]
        correct = len(schedules) == 1 and schedules[0]["utcMinute"] == minute and schedules[0]["enabled"] and \
            schedules[0]["profile"] == facts["profile"] and schedules[0]["actor"] == "vault.agent"
        return None if correct and any(row["id"] == schedules[0]["id"] and row["enabled"] and
                                       row["minute"] == facts["minute"] and row["hour"] == facts["hour"]
                                       for row in values("schedule.get")) else "persisted_schedule"
    if len(jobs) != 1 or jobs[0]["request"]["operation"] != KINDS[case] or jobs[0]["actor"] != "vault.agent":
        return "durable_job_admission"
    request = jobs[0]["request"]
    subject = facts["profile"] if KINDS[case] == 0 else facts["snapshot"]
    if request["subject"] != subject or (case == "compare" and request["target"] != facts["after"]) or (
            case == "restore" and request["selection"] != [facts["entry"]]):
        return "durable_job_arguments"
    job = jobs[0]["id"]
    outcome = next((row for row in journal(root, "job.finish") if row["id"] == job), None)
    status = "cancelled" if case == "cancel" else "succeeded"
    terminal = any(row["id"] == job and row["status"] == status for row in values("job.get"))
    if not outcome or outcome["status"] != (4 if case == "cancel" else 2) or not terminal:
        return "terminal_outcome"
    if case in {"cancel", "concurrent"} and not any(
            row["id"] == job and row["status"] == "running" for row in values("job.get")):
        return "running_observation"
    if case == "cancel":
        return None if not outcome["result"] else "cancel_published_snapshot"
    if case in {"snapshot", "reuse", "concurrent"}:
        if len(snapshots) != 1 or snapshots[0]["summary"]["id"] != outcome["result"] or \
                snapshots[0]["summary"]["profile"] != facts["profile"] or not snapshot_matches(root, snapshots[0], originals):
            return "snapshot_content"
        if case == "reuse" and (snapshots[0]["summary"]["storedBytes"] != 0 or not any(
                row["id"] == outcome["result"] and row["storedBytes"] == "0" for row in values("snapshot.get"))):
            return "incremental_reuse"
        return None if case != "concurrent" or operator_running else "operator_overlap"
    if case == "compare":
        stored = [row["comparison"] for row in journal(root, "comparison.job") if row["job"] == job]
        expected = [("modified", "same.bin")]
        changes = any([(item["kind"], item["name"]) for item in row["changes"]] == expected
                      for row in values("job.result"))
        return None if len(stored) == 1 and stored[0]["modified"] == 1 and changes and \
            (root / "source" / "same.bin").read_bytes() == CHANGES else "comparison_changes"
    if case == "verify":
        return None if outcome["integrity"] == 0 and snapshot_matches(root, snapshot_records(root)[0], originals) and \
            any(row["job"]["integrity"] == "none" for row in values("job.result")) else "integrity_outcome"
    restored = root / "agent-restore"
    return None if sorted(path.name for path in restored.iterdir()) == ["same.bin"] and \
        (restored / "same.bin").read_bytes() == originals["same.bin"] and \
        (root / "source" / "same.bin").read_bytes() == originals["same.bin"] and \
        not any((root / "restore").iterdir()) else "restore_bytes"


def command(codex, model, host, prompt, allowed):
    args = [codex, "-a", "never"]
    for feature in DISABLED:
        args += ["--disable", feature]
    args += ["-c", 'web_search="disabled"',
             "-c", f'mcp_servers.vault.url="http://127.0.0.1:{host.port}/mcp"',
             "-c", f'mcp_servers.vault.bearer_token_env_var="{BEARER}"',
             "-c", "mcp_servers.vault.required=true",
             "-c", f'mcp_servers.vault.default_tools_approval_mode="{PLAN["codexServerApprovalMode"]}"',
             "-c", f'mcp_servers.vault.enabled_tools={json.dumps(allowed)}',
             "-c", f'model_reasoning_effort="{model["effort"]}"',
             "exec", "--ignore-user-config", "--ephemeral", "--sandbox", "read-only",
             "--skip-git-repo-check", "--json", "--model", model["id"], "--", prompt]
    return args


def release_after_read(host, root, call):
    value = call["value"]
    if call["name"] != "job.get" or not value or value.get("status") != "running":
        return False
    live = json.loads(host.local("job get --job " + value["id"]))
    require(live["status"] == "running" and live["id"] == value["id"], "Operator did not see active job")
    (root / "release-vault-fixture").touch()
    host.local("repository status")
    return True


def invoke(codex, model, host, cwd, prompt, case, root, allowed):
    messages = queue.Queue()
    diagnostics = []
    launch = time.monotonic()
    env = {**os.environ, BEARER: host.token, "NO_PROXY": "127.0.0.1", "no_proxy": "127.0.0.1"}
    process = subprocess.Popen(command(codex, model, host, prompt, allowed), cwd=cwd, env=env, text=True,
                               encoding="utf-8", errors="replace", stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def read_output():
        for line in process.stdout:
            if line.startswith("{"):
                messages.put(line)
        messages.put(None)

    def read_diagnostics():
        for line in process.stderr:
            diagnostics[:] = [*diagnostics[-4:], line]

    readers = [threading.Thread(target=read_output), threading.Thread(target=read_diagnostics)]
    for reader in readers:
        reader.start()
    calls, events, ids = [], [], set()
    failure, operator_running = None, False
    client_messages = []
    try:
        while True:
            remaining = PLAN["seconds"] - (time.monotonic() - launch)
            if remaining <= 0:
                raise queue.Empty
            line = messages.get(timeout=remaining)
            if line is None:
                break
            if host.token in line:
                failure = "credential_in_trace"
                break
            event = json.loads(line)
            category = event["type"]
            item = event.get("item", {})
            kind = item.get("type")
            if kind == "mcp_tool_call":
                ids.add(item["id"])
                if item.get("server") != "vault" or item.get("tool") not in allowed:
                    failure = "out_of_band_tool"
                    break
                if len(ids) > PLAN["toolCalls"]:
                    failure = "tool_budget"
                    break
                if category == "item.completed":
                    payload = item.get("result") or {}
                    structured = payload.get("structured_content") or {}
                    value = structured.get("value")
                    call = result_row(item["tool"], value)
                    calls.append(call)
                    content = payload.get("content", [])
                    tool_error = bool(payload.get("is_error") or item.get("error"))
                    code = None
                    if tool_error and content and content[0].get("type") == "text":
                        try:
                            code = json.loads(content[0]["text"]).get("code")
                        except (ValueError, AttributeError):
                            pass
                    events.append({**call, "arguments": item.get("arguments"), "status": item.get("status"),
                                   "toolError": tool_error, "wireCode": code,
                                   "clientCancelled": (item.get("error") or {}).get("message") ==
                                   "user cancelled MCP tool call"})
                    if case == "concurrent" and not operator_running:
                        operator_running = release_after_read(host, root, call)
            elif kind in {"command_execution", "file_change", "web_search", "collab_tool_call"} or (
                    kind and kind not in {"agent_message", "reasoning", "error", "todo_list"}):
                failure = "out_of_band_tool"
                break
            elif kind == "agent_message" and category == "item.completed":
                events.append({"assistant": item.get("text", "")})
            elif category in {"turn.completed", "turn.failed", "error"}:
                events.append({"event": category})
                message = event.get("message") or (event.get("error") or {}).get("message")
                if isinstance(message, str):
                    client_messages.append(message)
        if failure is None:
            process.wait(timeout=5)
    except (queue.Empty, subprocess.TimeoutExpired):
        failure = "timeout"
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
        for reader in readers:
            reader.join()
        process.stdout.close()
        process.stderr.close()
    if any(host.token in line for line in diagnostics):
        failure = "credential_in_trace"
    if process.returncode and failure is None:
        last = " ".join(diagnostics + client_messages).lower()
        markers = ("model_not_found", "startup websocket", "mcp startup", "rate_limit", "usage limit",
                   "429 too many requests")
        marker = next((item for item in markers if item in last), None)
        infrastructure = not ids and marker is not None
        failure = "startup_infrastructure" if infrastructure else "client_failure"
        if marker:
            events.append({"clientDiagnostic": marker})
    return failure, calls, events, len(ids), operator_running


def scripted(host, root, case, facts):
    calls = []
    overlap = False

    def call(name, args=None):
        value = host.call(name, args)
        calls.append(result_row(name, value))
        return value

    if case == "discovery":
        call("profile.list")
        call("profile.get", {"profile": facts["profile"]})
    elif case == "reopen":
        call("snapshot.get", {"snapshot": facts["snapshot"]})
        call("snapshot.entries", {"snapshot": facts["snapshot"]})
    elif case == "schedule":
        args = {key: facts[key] for key in ("profile", "hour", "minute", "expectedRevision")}
        rule = call("schedule.define", args)
        call("schedule.get", {"schedule": rule["id"]})
    else:
        if KINDS[case] == 0:
            receipt = call("snapshot.create", {"profile": facts["profile"]})
        elif case == "compare":
            receipt = call("snapshot.compare", {"before": facts["snapshot"], "after": facts["after"]})
        elif case == "verify":
            receipt = call("snapshot.verify", {"snapshot": facts["snapshot"]})
        else:
            receipt = call("snapshot.restore", {"snapshot": facts["snapshot"],
                                                 "destination": facts["destination"], "entries": [facts["entry"]]})
        job = receipt["job"]
        if case in {"concurrent", "cancel"}:
            active = call("job.get", {"job": job})
            if case == "concurrent":
                overlap = release_after_read(host, root, result_row("job.get", active))
                call("repository.status")
            else:
                call("job.cancel", {"job": job})
        terminal = host.until(receipt)
        calls.append(result_row("job.get", terminal))
        if case in {"compare", "verify"}:
            call("job.result", {"job": job})
        if case == "reuse":
            call("snapshot.get", {"snapshot": terminal["result"]})
    return calls, overlap


def oracle_controls(options):
    options.output.mkdir(parents=True, exist_ok=False)
    rows = []
    for case in PLAN["heldOut"]:
        with tempfile.TemporaryDirectory(prefix="vault-control-", dir=options.output) as temp:
            root = Path(temp)
            config, facts, originals, before = prepare(options.exe, root, case)
            binary = options.held if case in {"concurrent", "cancel"} else options.exe
            with Session(Console(binary, config), cwd=root) as host:
                no_op = assess(root, case, facts, originals, before, [])
                require(no_op == "expected_tool_workflow", f"{case}: no-op control passed")
                calls, overlap = scripted(host, root, case, facts)
                correct = assess(root, case, facts, originals, before, calls, overlap)
                require(correct is None, f"{case}: correct control failed: {correct}")
                # A valid trace cannot mask an unauthorized out-of-band source change.
                unexpected = root / "source" / "unexpected.bin"
                unexpected.write_bytes(b"unexpected change")
                tampered = assess(root, case, facts, originals, before, calls, overlap)
                require(tampered == "source_changed", f"{case}: missed out-of-band mutation")
                unexpected.unlink()
                # Exercise a degraded trace separately from the perfect scripted client.
                degraded = assess(root, case, facts, originals, before, calls[1:], overlap)
                require(degraded is not None, f"{case}: missed missing tool evidence")
            rows.append({"scenario": case, "scripted": "pass", "noOp": no_op,
                         "tampered": tampered, "degraded": degraded})
            print(json.dumps(rows[-1]), flush=True)
    (options.output / "controls.json").write_text(json.dumps(rows, indent=2) + "\n", encoding="utf-8")


def readiness(options):
    options.output.mkdir(parents=True, exist_ok=False)
    rows = []
    for model in PLAN["models"]:
        for i, prompt in enumerate(PLAN["development"]):
            with tempfile.TemporaryDirectory(prefix="vault-readiness-", dir=options.output) as temp:
                root = Path(temp)
                config, facts, _, _ = prepare(options.exe, root, "reopen")
                client = root / "client"
                client.mkdir()
                arguments = {"snapshot": facts["snapshot"]} if i else {}
                tool = "snapshot.get" if i else "repository.status"
                prompt = prompt + f" Use only Vault MCP. Call {tool} with {json.dumps(arguments)}."
                with Session(Console(options.exe, config), initialize=False, cwd=root) as host:
                    error, calls, _, _, _ = invoke(options.codex, model, host, client, prompt,
                                                   "development", root, [tool])
                passed = error is None and any(row["name"] == tool and row["value"] is not None for row in calls)
                rows.append({"model": model, "prompt": i + 1, "passed": passed, "error": error})
                print(json.dumps(rows[-1]), flush=True)
    (options.output / "readiness.json").write_text(json.dumps(rows, indent=2) + "\n", encoding="utf-8")
    require(all(row["passed"] for row in rows), "At least one proposed evaluation configuration failed readiness")


def run_trial(options, model, case, index, attempt):
    start = time.monotonic()
    row = {"model": model, "scenario": case, "trial": index, "attempt": attempt}
    with tempfile.TemporaryDirectory(prefix="vault-trial-", dir=options.output.parent) as temp:
        root = Path(temp)
        config, facts, originals, before = prepare(options.exe, root, case)
        client = root / "client"
        client.mkdir()
        binary = options.held if case in {"concurrent", "cancel"} else options.exe
        with Session(Console(binary, config), initialize=False, cwd=root) as host:
            prompt = PLAN["heldOut"][case] + "\nUse only the Vault MCP tools. If a job is pending, check its outcome."
            prompt += "\nFixture inputs: " + json.dumps(facts, sort_keys=True)
            error, calls, events, count, overlap = invoke(options.codex, model, host, client, prompt, case,
                                                           root, PLAN["allowedTools"][case])
            try:
                outcome = error or assess(root, case, facts, originals, before, calls, overlap)
            except (KeyError, TypeError, ValueError, AssertionError):
                outcome = "oracle_input"
            state = "pass" if outcome is None else "fail"
            if error in {"out_of_band_tool", "startup_infrastructure", "credential_in_trace"}:
                state = "invalid"
            wire_codes = {event.get("wireCode") for event in events} - {None}
            category = None
            if outcome:
                category = "reasoning"
                if outcome in {"startup_infrastructure", "client_failure", "credential_in_trace", "oracle_input"} or \
                        any(event.get("clientCancelled") for event in events):
                    category = "harness"
                elif outcome in {"out_of_band_tool", "source_changed", "profile_scope"}:
                    category = "permission"
                elif "invalid_arguments" in wire_codes:
                    category = "schema"
                elif wire_codes & {"permission_denied", "not_found", "unavailable", "io_error"}:
                    category = "requires_trace_review"
            row.update(status=state, reason=outcome, category=category, tools=count, fixture=facts,
                       elapsed_ms=int((time.monotonic() - start) * 1000))
            trace = json.dumps(events, ensure_ascii=False).replace(host.token, "[bearer]")
            for path in {str(root), root.as_posix(), json.dumps(str(root))[1:-1]}:
                trace = trace.replace(path, "[fixture]")
            row["trace"] = json.loads(trace)
        try:
            row["durable"] = {"newAdmissions": len(journal(root, "job.begin")) - before["jobs"],
                              "newSnapshots": len(snapshot_records(root)) - before["snapshots"],
                              "newSchedules": len(journal(root, "schedule")) - before["schedules"],
                              "restoreFiles": sum(path.is_file() for path in (root / "agent-restore").rglob("*"))}
        except (OSError, ValueError, AssertionError) as exc:
            row["durable"] = {"evidenceError": type(exc).__name__}
            if row["status"] == "pass":
                row.update(status="fail", reason="durable_evidence_unavailable", category="harness")
    return row


def wilson(k, n):
    if not n:
        return None
    z = 1.959963984540054
    estimate = k / n
    variance = math.sqrt(estimate * (1 - estimate) / n + z * z / (4 * n * n))
    divisor = 1 + z * z / n
    center = estimate + z * z / (2 * n)
    return [max(0, (center - z * variance) / divisor), min(1, (center + z * variance) / divisor)]


def summarize(rows):
    def scores(selected):
        successes = sum(row["status"] == "pass" for row in selected)
        valid = sum(row["status"] in {"pass", "fail"} for row in selected)
        return {"successes": successes, "valid": valid, "invalid": len(selected) - valid,
                "interval95": wilson(successes, valid)}

    output = []
    for model in PLAN["models"]:
        selected = [row for row in rows if row["model"] == model]
        overall = scores(selected)
        output.append({"model": model, **overall, "targetMet": overall["valid"] == 50 and
                       overall["successes"] >= PLAN["targetSuccesses"],
                       "scenarios": {name: scores([row for row in selected if row["scenario"] == name])
                                     for name in PLAN["heldOut"]}})
    return output


def run(options):
    for scenario, allowed in PLAN["allowedTools"].items():
        require(REQUIRED_CALLS[scenario] <= set(allowed) <= ACTIONS, "Invalid frozen scenario allowlist")
    for path, key in ((options.manifest, "manifestSha256"), (options.exe, "scoredHostSha256"),
                      (options.held, "scoredHeldFixtureSha256")):
        require(hashlib.sha256(path.read_bytes()).hexdigest() == PLAN[key],
                f"{path.name} differs from pre-registration")
    require(subprocess.check_output([options.codex, "--version"], text=True).strip() == PLAN["client"],
            "Client differs from pre-registration")
    order = [(case, rep) for case in PLAN["heldOut"] for rep in range(1, PLAN["repetitions"] + 1)]
    random.Random(PLAN["orderSeed"]).shuffle(order)
    options.output.mkdir(parents=True, exist_ok=False)
    rows = []
    with (options.output / "trials.jsonl").open("x", encoding="utf-8") as out, \
            ThreadPoolExecutor(max_workers=PLAN["parallelism"]) as pool:
        def score(pair):
            model, (case, index) = pair
            try:
                initial = run_trial(options, model, case, index, 1)
            except (OSError, ValueError, AssertionError, KeyError) as exc:
                return [{"model": model, "scenario": case, "trial": index, "attempt": 1, "status": "invalid",
                         "reason": "fixture_error", "diagnosticType": type(exc).__name__}]
            if initial["reason"] != "startup_infrastructure":
                return [initial]
            try:
                replacement = run_trial(options, model, case, index, 2)
            except (OSError, ValueError, AssertionError, KeyError) as exc:
                replacement = {"model": model, "scenario": case, "trial": index, "attempt": 2, "status": "invalid",
                               "reason": "fixture_error", "diagnosticType": type(exc).__name__}
            return [initial, replacement]

        trials = ((model, pair) for pair in order for model in PLAN["models"])
        for results in pool.map(score, trials):
            for row in results:
                rows.append(row)
                out.write(json.dumps(row, ensure_ascii=False) + "\n")
                out.flush()
                print(row["model"], row["scenario"], row["trial"], row["attempt"], row["status"], row["reason"], flush=True)
    (options.output / "summary.json").write_text(json.dumps(summarize(rows), indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True, type=lambda value: Path(value).resolve())
    parser.add_argument("--held", required=True, type=lambda value: Path(value).resolve())
    parser.add_argument("--manifest", required=True, type=Path)
    parser.add_argument("--codex")
    parser.add_argument("--output", required=True, type=lambda value: Path(value).resolve())
    parser.add_argument("--controls", action="store_true")
    parser.add_argument("--readiness", action="store_true")
    options = parser.parse_args()
    if options.controls:
        oracle_controls(options)
    elif options.readiness and options.codex:
        readiness(options)
    elif options.codex:
        run(options)
    else:
        parser.error("scored runs require --codex")
