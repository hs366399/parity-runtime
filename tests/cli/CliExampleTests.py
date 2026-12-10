import json
import subprocess
import sys


def run(executable, *args, lines=None):
    result = subprocess.run([executable, *args], input=lines, capture_output=True, timeout=8)
    assert result.returncode == 0, (result.returncode, result.stdout, result.stderr)
    return result.stdout.splitlines()


def verify_counter(executable):
    values = run(executable, "--interactive", lines=(
        b"counter increment --amount 7\ncounter decrement -- 3\ncounter query\n:quit\n"
    ))
    assert values == [b"7", b"4", b"4"], values
    fresh = run(executable, "--parity-output=json", "counter", "query")
    assert json.loads(fresh[0]) == {"schema": 1, "ok": True, "value": 0}, fresh


def verify_jobs(executable):
    values = run(executable, "--interactive", lines=(
        b"background start --batches 4\nbackground status --id 1\n:quit\n"
    ))
    assert len(values) == 2 and values[0] == b"1", values
    status = json.loads(values[1])
    assert status["id"] == 1 and status["total"] == 4 and 0 <= status["completed"] <= 4
    assert status["phase"] in ("running", "succeeded"), status


if __name__ == "__main__":
    verify_counter(sys.argv[1])
    verify_jobs(sys.argv[2])
