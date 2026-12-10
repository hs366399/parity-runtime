"""Record Windows process resources during controlled managed CLI and loopback activity."""

import argparse
from collections import deque
import hashlib
import json
from pathlib import Path
import platform
import subprocess
import time

from CounterClient import require
from GovernedClient import one_batch_checksum, outcome, session


def sample(pid, phase, elapsed):
    process = subprocess.run(
        ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command",
         f"Get-Process -Id {pid} -ErrorAction Stop | "
         "Select-Object HandleCount,PrivateMemorySize64,WorkingSet64,CPU,"
         "@{Name='ThreadCount';Expression={$_.Threads.Count}} | ConvertTo-Json -Compress"],
        capture_output=True, check=True, timeout=10,
    )
    return {"phase": phase, "seconds": round(elapsed, 3), **json.loads(process.stdout)}


def collect_phase(host, name, seconds, interval, work=None):
    start = time.monotonic()
    stop = start + seconds
    next_sample = start
    samples = []
    while time.monotonic() < stop:
        now = time.monotonic()
        if now >= next_sample:
            samples.append(sample(host.child.pid, name, now - start))
            next_sample += interval
        if time.monotonic() >= stop:
            break
        if work is None:
            next_wake = next_sample
        else:
            next_wake = time.monotonic() + 0.5
            work()
        time.sleep(max(0.0, min(next_wake, stop) - time.monotonic()))
    elapsed = time.monotonic() - start
    samples.append(sample(host.child.pid, name, elapsed))
    return round(elapsed, 3), samples


def trial(executable, idle_seconds, active_seconds, interval):
    terminal = {"id": 1, "phase": "succeeded", "completed": 1, "total": 1,
                "checksum": one_batch_checksum()}
    value = 0
    job_reads = 0
    expected_tail = deque(maxlen=256)
    with session(executable, agent_fixture=True, initialize=False, interrupt=True) as host:
        idle, idle_samples = collect_phase(host, "idle", idle_seconds, interval)
        print(f"Idle complete after {idle} seconds. Starting sustained activity.", flush=True)
        host.initialize()
        require(host.cli("background start --batches 1") == b"1", "Job admission changed")
        expected_tail.append("human fixture.local background.start ok")

        def work():
            nonlocal value, job_reads
            value += 1
            require(host.cli("counter increment --amount 1") == str(value).encode("ascii"),
                    "Human CLI value differs from the expected increment")
            expected_tail.append("human fixture.local counter.increment ok")
            reply = host.call("counter.query", f"counter-{value}")
            require(outcome(reply) == value, "MCP returned a different live Counter value")
            expected_tail.append("agent fixture.live.agent counter.query ok")
            if value % 60 == 0:
                job_reads += 1
                reply = host.call("background.status", f"job-{job_reads}", {"id": 1})
                require(outcome(reply) == terminal, "MCP lost the retained terminal outcome")
                expected_tail.append("agent fixture.live.agent background.status ok")

        active, active_samples = collect_phase(host, "active", active_seconds, interval, work)
        require(value > 0 and json.loads(host.cli("background status --id 1")) == terminal,
                "CLI lost the retained terminal outcome")
        expected_tail.append("human fixture.local background.status ok")
        interrupt_start = time.monotonic()

    interrupt_seconds = time.monotonic() - interrupt_start
    require(not host.directory.exists(), "Disposable app directory survived host shutdown")
    lines = host.native_observation
    # One start and one final status through CLI, plus each recorded query/increment pair.
    expected_audit = 2 * value + job_reads + 2
    retained = min(expected_audit, 256)
    overwritten = expected_audit - retained
    require(lines[:3] == [f"COUNTER {value} {value}", f"JOB 1 1 1 1 {terminal['checksum']}",
                          f"OVERWRITTEN {overwritten}"], "Unexpected native state at interrupted stop")
    require(lines[3:] == list(expected_tail), "Ordered audit suffix differs from the admitted work")
    return {"idle_seconds": idle, "active_seconds": active, "interrupt_seconds": round(interrupt_seconds, 3),
            "exit_code": host.child.returncode, "pairs": value, "job_reads": job_reads,
            "counter_value": value, "counter_revision": value, "job_status": terminal,
            "audit_retained": retained, "audit_overwritten": overwritten,
            "diagnostic_bytes_drained": host.diagnostic_bytes,
            "samples": idle_samples + active_samples}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--smoke", action="store_true", help="Run one short harness self-check")
    args = parser.parse_args()
    if platform.system() != "Windows":
        parser.error("The process sampling and interruption contract is Windows-specific")
    binary = args.executable.resolve()
    idle, active, interval, count = (1, 4, 1, 1) if args.smoke else (300, 600, 30, 3)
    report = {
        "source_base": subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip(),
        "binary_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
        "mode": "smoke" if args.smoke else "soak", "os": platform.platform(),
        "plan": {"idle_seconds": idle, "active_seconds": active, "sample_interval_seconds": interval,
                 "trials": count, "pair_interval_seconds": 0.5},
        "trials": [],
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    for index in range(count):
        print(f"Starting trial {index + 1} of {count}", flush=True)
        result = trial(str(binary), idle, active, interval)
        require(hashlib.sha256(binary.read_bytes()).hexdigest() == report["binary_sha256"],
                "The fixture binary changed during measurement")
        report["trials"].append(result)
        args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8", newline="\n")
        print(f"Trial {index + 1} verified {result['pairs']} pairs and clean interruption.", flush=True)


if __name__ == "__main__":
    main()
