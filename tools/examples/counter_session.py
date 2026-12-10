"""Connect one disposable Codex session to a locally built Counter host."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from counter_process import BEARER_VARIABLE, CounterProcess


DEFAULT_PROMPT = "Use the Parity Counter MCP query and report the current value."


def add_counter_arguments(parser):
    parser.add_argument("--codex", metavar="PATH", help="override the installed Codex CLI for MCP Counter")
    parser.add_argument("--mutable", action="store_true", help="grant the existing mutable Counter profile")
    parser.add_argument("--prompt", help="prompt for the disposable Codex Counter run")


def codex_executable(override):
    if override:
        path = shutil.which(override)
    else:
        path = shutil.which("codex.exe" if os.name == "nt" else "codex")
    if not path or (os.name == "nt" and Path(path).suffix.lower() != ".exe"):
        raise RuntimeError("Install and sign in to Codex CLI. On Windows, pass codex.exe with --codex or put it on PATH.")
    return path


def launch_counter(executable, codex, mutable, prompt):
    with tempfile.TemporaryDirectory(prefix="parity-counter-") as directory:
        with CounterProcess(executable, "counter" if mutable else "read-only") as host:
            print(f"Counter is ready at http://127.0.0.1:{host.port}/mcp. Running a disposable Codex session.",
                  flush=True)
            command = [codex, "-a", "never", "--disable", "shell_tool",
                       "-c", f'mcp_servers.parity_counter.url="http://127.0.0.1:{host.port}/mcp"',
                       "-c", f'mcp_servers.parity_counter.bearer_token_env_var="{BEARER_VARIABLE}"',
                       "-c", "mcp_servers.parity_counter.required=true", "exec", "--ignore-user-config",
                       "--ephemeral", "--sandbox", "read-only", "--skip-git-repo-check", "--", prompt]
            try:
                result = subprocess.run(command, cwd=directory, env=host.codex_environment(),
                                        timeout=120, capture_output=True, text=True,
                                        encoding="utf-8", errors="replace", check=False)
            except subprocess.TimeoutExpired:
                raise RuntimeError("The Codex session exceeded its two-minute run limit.") from None
            for stream, output in ((sys.stdout, result.stdout), (sys.stderr, result.stderr)):
                if output:
                    stream.write(output.replace(host.token, "[redacted]"))
            try:
                host.stop(8)
            except subprocess.TimeoutExpired:
                raise RuntimeError("The Counter host exceeded its shutdown deadline.") from None
            if host.child.returncode:
                raise RuntimeError("The Counter host failed to shut down cleanly.")
            return result.returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path, help="the manually built Counter host")
    add_counter_arguments(parser)
    options = parser.parse_args()
    return launch_counter(options.executable.resolve(), codex_executable(options.codex),
                          options.mutable, options.prompt or DEFAULT_PROMPT)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, RuntimeError, ValueError) as error:
        print(f"Parity MCP Counter: {error}", file=sys.stderr)
        sys.exit(1)
    except KeyboardInterrupt:
        print("Parity MCP Counter interrupted.", file=sys.stderr)
        sys.exit(130)
