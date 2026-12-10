"""Check the observable contracts shown in the integration tutorials."""

import subprocess
import sys


def check(binary, args, output, error="", allow_timer_wait=False):
    result = subprocess.run([binary, *args], capture_output=True, text=True, timeout=5)
    if (result.returncode == 0) != (not error):
        raise AssertionError(f"{args}: unexpected exit {result.returncode}: {result.stderr}")
    lines = result.stdout.splitlines()
    if allow_timer_wait and lines[2:3] == ["Host: wait for timer"]:
        # A descheduled host can reach the deadline before its first turn returns.
        del lines[2]
    if lines != output or result.stderr.rstrip("\n") != error:
        raise AssertionError(
            f"{args}: unexpected transcript: stdout={result.stdout!r}, stderr={result.stderr!r}"
        )


def custom_main(binary):
    before = "Host: before Runtime"
    after = "Host: after Runtime"
    check(binary, [], [before, "Runtime: hello from the session", after])
    check(binary, ["--fail-start"], [before, after], "Host: Startup rejected by host option")


def host_loop(binary):
    first_turn = ["Host: update", "Runtime: timer scheduled"]
    second_turn = first_turn + ["Host: update"]
    check(binary, [], second_turn + ["Runtime: timer fired", "Host: shutdown"], allow_timer_wait=True)
    check(binary, ["--close-early"], first_turn + ["Host: close requested", "Host: shutdown"])
    check(binary, ["--fail-timer"], second_turn, "Host: tick failed: Example timer failed",
          allow_timer_wait=True)


if __name__ == "__main__":
    {"custom_main": custom_main, "host_loop": host_loop}[sys.argv[1]](sys.argv[2])
