"""Check the programs built from the relocated Runtime SDK's source quickstart."""

import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests" / "cli"))
from CliExampleTests import verify_counter, verify_jobs

sys.path.insert(0, str(ROOT / "tests" / "mcp"))
from ManagedCounterClient import combined, service


def run(executable, *args, status=0):
    result = subprocess.run([executable, *args], capture_output=True, timeout=15, check=False)
    assert result.returncode == status, (executable.name, result.returncode, result.stderr)
    return result.stdout


def main(build, configuration, profile):
    binaries = build / configuration
    greeting = b"Hello from Parity HelloWorld (headless)"
    assert greeting in run(binaries / "parity_hello_world.exe", "--headless")
    assert greeting in run(binaries / "parity_hello_world_custom_main.exe")
    assert b"Counter value is 7" in run(binaries / "parity_counter.exe", "--headless")
    assert b"Checksum 6734858680159" in run(binaries / "parity_background_jobs.exe", "--headless")
    print("Verified the four installed headless and custom-main quickstarts.")

    counter = binaries / "parity_cli_counter.exe"
    jobs = binaries / "parity_cli_background_jobs.exe"
    manifest_dir = build / "counter" / "manifests" / configuration
    if profile == "Minimal":
        assert not any(path.exists() for path in (counter, jobs, manifest_dir))
        return

    verify_counter(str(counter))
    verify_jobs(str(jobs))
    help_output = run(counter, "counter", "increment", "--help")
    assert b"counter increment" in help_output and b"--amount" in help_output, help_output
    invalid = json.loads(run(counter, "--parity-output=json", "counter", "increment", "--amount", "0", status=2))
    assert invalid["schema"] == 1 and invalid["ok"] is False
    assert invalid["error"]["code"] == "invalid_arguments", invalid
    combined(str(counter))
    service(str(counter))
    print("Verified installed CLI help, invalid arguments, interactive jobs and live managed MCP.")

    manifest = manifest_dir / "parity_counter_manifest.json"
    digest = hashlib.sha256(manifest.read_bytes()).hexdigest().upper()
    assert digest == "B66F37820A1FE3D811BE1049186A82A69258DFCE5C824C08257BAE574CA44283", digest
    print(f"Verified identical Counter manifest from the installed ActionBaker: {digest}.")


if __name__ == "__main__":
    build = Path(sys.argv[1]).resolve()
    os.chdir(build)
    main(build, sys.argv[2], sys.argv[3])
