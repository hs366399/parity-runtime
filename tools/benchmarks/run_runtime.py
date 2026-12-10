"""Collect separate Runtime Release benchmark samples and checked client outcomes."""

import argparse
import hashlib
import json
from pathlib import Path
import statistics
import subprocess
import sys
import time

from run_scale import CASES as SCALE_CASES, command, environment, summarize

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests" / "mcp"))
from CounterClient import require
from GovernedClient import job_status, one_batch_checksum, session


def binary_digest(binary):
    return hashlib.sha256(binary.read_bytes()).hexdigest()


def stats(values):
    return {"min": min(values), "median": statistics.median(values), "max": max(values)}


def native_samples(executables, source):
    cases = {
        **SCALE_CASES,
        "events": ("parity_event_benchmark", source),
        "dispatcher": ("parity_command_tests", "benchmark"),
        "state_queries": ("parity_state_query_tests", "benchmark"),
        "state_publication": ("parity_state_publication_tests", "benchmark"),
        "action_definition": ("parity_action_definition_tests", "benchmark"),
        "manifest": ("parity_manifest_tests", "benchmark"),
        "cli_native": ("parity_runtime_cli_benchmark",),
        "custom_mcp": ("parity_mcp_server_tests", "benchmark"),
    }
    results = {}
    for label, (name, *arguments) in cases.items():
        binary = executables / (name + ".exe")
        digest = binary_digest(binary)
        command(str(binary), *arguments)
        samples = [command(str(binary), *arguments) for _ in range(3)]
        require(binary_digest(binary) == digest, f"{name} changed during measurement")
        results[label] = {"binary": binary.name, "binary_sha256": digest, "arguments": arguments,
                          "raw_stdout": samples}
        if label in SCALE_CASES:
            results[label]["summary"] = summarize(samples)
        print(f"{label} passed three measured processes", flush=True)
    return results


def cli_samples(binary):
    routes = {
        "one_shot_query": (["counter", "query"], None, 1),
        "interactive_one_query": (["--interactive"], b"counter query\n:quit\n", 1),
        "interactive_24_queries": (["--interactive"], b"counter query\n" * 24 + b":quit\n", 24),
    }

    def measure(route):
        arguments, input_bytes, count = route
        start = time.perf_counter_ns()
        result = subprocess.run([binary, *arguments], input=input_bytes, capture_output=True,
                                timeout=8, check=True)
        elapsed = (time.perf_counter_ns() - start) / 1_000_000
        require(result.stdout.splitlines() == [b"0"] * count and not result.stderr,
                "Unexpected whole-process CLI outcome")
        return round(elapsed, 3)

    trials = []
    order = list(routes)
    digest = binary_digest(binary)
    for _ in range(3):
        values = {name: [] for name in routes}
        for route in routes.values():
            for _ in range(4):
                measure(route)
        for index in range(24):
            offset = index % len(order)
            for name in order[offset:] + order[:offset]:
                values[name].append(measure(routes[name]))
        trials.append({"raw_ms": values, "summary_ms": {name: stats(v) for name, v in values.items()}})
    require(binary_digest(binary) == digest, "CLI binary changed during measurement")
    return {"binary": binary.name, "binary_sha256": digest, "trials": trials}


def managed_mcp_samples(binary):
    digest = binary_digest(binary)
    trials = []
    for _ in range(3):
        with session(str(binary), agent_fixture=True) as host:
            require(host.cli("counter increment --amount 7") == b"7", "MCP fixture state failed")
            require(host.cli("background start --batches 1") == b"1", "MCP fixture job did not start")
            require(job_status(host, "succeeded", 1)["checksum"] == one_batch_checksum(),
                    "MCP fixture job outcome differs before measurement")
            warm = host.call("counter.query", "warmup")
            require(warm["result"]["structuredContent"] == {"value": 7, "changed": False},
                    "MCP fixture warm-up failed")
            samples = []
            begin = time.perf_counter()
            for request_id in range(24):
                body = json.dumps({"jsonrpc": "2.0", "id": request_id, "method": "tools/call",
                                   "params": {"name": "counter.query"}})
                start = time.perf_counter()
                status, _, response = host.http(body)
                elapsed = time.perf_counter() - start
                require(status == 200, "Managed MCP measurement request failed")
                reply = json.loads(response)
                require(reply["id"] == request_id and reply["result"]["structuredContent"] ==
                        {"value": 7, "changed": False}, "Managed MCP measurement outcome differs")
                samples.append({"latency_ms": round(elapsed * 1000, 6), "body_bytes": len(response)})
                # Pace admitted work below the existing four authenticated requests per second.
                time.sleep(max(0.0, start + 1 / 3 - time.perf_counter()))
            wall = time.perf_counter() - begin
        require(host.native_observation[:3] == ["COUNTER 7 1", f"JOB 1 1 1 1 {one_batch_checksum()}",
                                               "OVERWRITTEN 0"], "Native final state differs")
        trials.append({"raw": samples, "wall_seconds": round(wall, 6),
                       "tool_calls_per_second": round(len(samples) / wall, 6),
                       "latency_ms": stats([row["latency_ms"] for row in samples]),
                       "response_body_bytes": stats([row["body_bytes"] for row in samples])})
    require(binary_digest(binary) == digest, "Managed Runtime binary changed during measurement")
    return {"binary": binary.name, "binary_sha256": digest, "target_calls_per_second": 3,
            "trials": trials}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--executables", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    if sys.platform != "win32" or args.executables.name.lower() != "release":
        parser.error("Use a Windows unsanitized static Release output directory")
    executables = args.executables.resolve()
    configuration = environment(executables)
    report = {"environment": configuration, "native": native_samples(executables, configuration["source_base"]),
              "cli_process": cli_samples(executables / "parity_cli_counter.exe"),
              "managed_mcp": managed_mcp_samples(executables / "parity_cli_entry_fixture.exe")}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
