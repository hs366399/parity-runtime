"""Process and credential lifetime shared by the Counter launcher and HTTP tests."""

import contextlib
import os
import queue
import re
import secrets
import subprocess
import threading


BEARER_VARIABLE = "PARITY_MCP_COUNTER_BEARER"


class CounterProcess:
    def __init__(self, executable, profile="counter", *, startup_timeout=8):
        self.executable = executable
        self.profile = profile
        self.startup_timeout = startup_timeout
        self.child = None
        self.stopped = None
        self.aborted = False

    def __enter__(self):
        self.token = secrets.token_hex(32)
        self.child = subprocess.Popen(
            [self.executable, self.profile],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            env={**os.environ, BEARER_VARIABLE: self.token},
            text=True,
            encoding="utf-8",
            errors="replace",
            creationflags=subprocess.CREATE_NEW_PROCESS_GROUP if os.name == "nt" else 0,
            start_new_session=os.name != "nt",
        )
        ready = queue.Queue(maxsize=1)

        def receive():
            try:
                ready.put(self.child.stdout.readline(32))
            except OSError:
                ready.put("")

        reader = threading.Thread(target=receive, daemon=True)
        try:
            reader.start()
            line = ready.get(timeout=self.startup_timeout)
            match = re.fullmatch(r"READY ([0-9]{1,5})\n", line)
            if not match or not 0 < int(match[1]) < 65536:
                raise RuntimeError("Counter host did not report a valid loopback endpoint")
            self.port = int(match[1])
            return self
        except queue.Empty:
            self.abort()
            raise RuntimeError("Counter host did not become ready in time") from None
        except BaseException:
            self.abort()
            raise
        finally:
            if reader.ident is not None:
                reader.join(timeout=5)

    def __exit__(self, *_):
        if self.aborted:
            return
        try:
            self.stop(8)
        except (KeyboardInterrupt, OSError, subprocess.TimeoutExpired):
            self.abort()

    def abort(self):
        if self.aborted:
            return
        self.aborted = True
        if self.child.poll() is None:
            with contextlib.suppress(ProcessLookupError):
                self.child.kill()
        self.child.wait(timeout=5)
        for pipe in (self.child.stdin, self.child.stdout):
            if pipe is not None:
                pipe.close()

    def stop(self, timeout):
        if self.stopped is not None:
            return self.stopped
        try:
            self.child.stdin.close()
            self.child.stdin = None
            self.stopped = self.child.communicate(timeout=timeout)
            return self.stopped
        except (KeyboardInterrupt, OSError, subprocess.TimeoutExpired):
            self.abort()
            raise

    def codex_environment(self):
        env = {**os.environ, BEARER_VARIABLE: self.token}
        exemptions = [value for name, value in env.items()
                      if name.lower() == "no_proxy" and value]
        proxy_exceptions = ",".join([*exemptions, "127.0.0.1"])
        env["NO_PROXY"] = proxy_exceptions
        env["no_proxy"] = proxy_exceptions
        return env
