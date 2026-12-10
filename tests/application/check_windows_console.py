"""Exercise a headless fixture in a new Windows console, separate from the caller."""

import argparse
import ctypes
from ctypes import wintypes
import os
from pathlib import Path
from queue import Empty, Queue
import subprocess
import threading


CTRL_C = 0
CTRL_BREAK = 1
TIMEOUT = 8
HANDLER = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.DWORD)


def bind(library, name, result, *params):
    function = getattr(library, name)
    function.restype = result
    function.argtypes = params
    return function


def checked(result):
    if not result:
        raise ctypes.WinError(ctypes.get_last_error())


kernel = ctypes.WinDLL("kernel32", use_last_error=True)
free_console = bind(kernel, "FreeConsole", wintypes.BOOL)
attach_console = bind(kernel, "AttachConsole", wintypes.BOOL, wintypes.DWORD)
console_processes = bind(kernel, "GetConsoleProcessList", wintypes.DWORD,
                         ctypes.POINTER(wintypes.DWORD), wintypes.DWORD)
control_handler = bind(kernel, "SetConsoleCtrlHandler", wintypes.BOOL, HANDLER, wintypes.BOOL)
generate_control = bind(kernel, "GenerateConsoleCtrlEvent", wintypes.BOOL,
                        wintypes.DWORD, wintypes.DWORD)


@HANDLER
def ignore_own_interrupt(code):
    return code in (CTRL_C, CTRL_BREAK)


def verify(executable, action):
    environment = os.environ.copy()
    environment.pop("PARITY_HEADLESS", None)
    with subprocess.Popen(
        [str(executable), "--headless"], env=environment,
        creationflags=subprocess.CREATE_NEW_CONSOLE, stdout=subprocess.PIPE,
        stderr=subprocess.PIPE, text=True,
    ) as child:
        lines = Queue()

        def read_output():
            for line in child.stdout:
                lines.put(line.rstrip("\r\n"))
            lines.put(None)

        reader = threading.Thread(target=read_output, daemon=True)
        reader.start()
        attached = False
        try:
            if lines.get(timeout=TIMEOUT) != "Parity signal fixture idle":
                raise RuntimeError("Fixture did not reach the headless wait")
            checked(free_console())
            checked(attach_console(child.pid))
            attached = True
            pids = (wintypes.DWORD * 3)()
            count = console_processes(pids, len(pids))
            if count != 2 or set(pids[:count]) != {child.pid, os.getpid()}:
                raise RuntimeError("Refusing to signal a console shared with another process")

            checked(control_handler(ignore_own_interrupt, True))
            checked(generate_control(CTRL_C if action == "ctrl-c" else CTRL_BREAK, 0))

            if lines.get(timeout=TIMEOUT) != "Parity signal worker joined":
                raise RuntimeError("Fixture did not join its service worker")
            status = child.wait(timeout=TIMEOUT)
            if status != 0:
                raise RuntimeError(f"Cooperative shutdown exit status was {status}")
            if child.stderr.read():
                raise RuntimeError("Fixture wrote shutdown diagnostics")
            print(f"{action}: idle observed, worker joined, process exit {status}", flush=True)
        except Empty as error:
            raise RuntimeError(f"Timed out waiting for the fixture during {action}") from error
        finally:
            if attached:
                free_console()
            if child.poll() is None:
                child.kill()
            child.wait(timeout=TIMEOUT)
            reader.join(timeout=TIMEOUT)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("action", choices=("ctrl-c", "ctrl-break"))
    args = parser.parse_args()
    verify(args.executable.resolve(strict=True), args.action)
