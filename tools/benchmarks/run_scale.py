"""Collect unsanitized Runtime Release scale measurements in independent processes."""

import argparse
import hashlib
import json
from pathlib import Path
import platform
import re
import statistics
import subprocess


CASES = {
    "objects": ("parity_object_stress", "--benchmark", "1346458185"),
    "object_allocations": ("parity_object_allocations", "--benchmark", "1346458185"),
}


def command(*args):
    result = subprocess.run(args, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, timeout=120)
    if result.returncode:
        raise RuntimeError(f"{args[0]} exited with {result.returncode}:\n{result.stderr}\n{result.stdout}")
    return result.stdout.strip()


def environment(executables):
    root = executables.parent
    cache = (root / "CMakeCache.txt").read_text(encoding="utf-8")
    cache_keys = {"CMAKE_GENERATOR", "CMAKE_CXX_FLAGS", "CMAKE_CXX_FLAGS_RELEASE", "CMAKE_SYSTEM_VERSION",
                  "CMAKE_MSVC_RUNTIME_LIBRARY", "CMAKE_INTERPROCEDURAL_OPTIMIZATION",
                  "PARITY_ENABLE_STATIC_ANALYSIS",
                  "PARITY_BUILD_SHARED", "PARITY_BUILD_SCALE_BENCHMARKS", "PARITY_SANITIZER"}
    options = {}
    for line in cache.splitlines():
        key, _, value = line.partition("=")
        if key.partition(":")[0] in cache_keys and value:
            options[key.partition(":")[0]] = value
    if (options.get("PARITY_BUILD_SHARED") != "OFF"
            or options.get("PARITY_SANITIZER") != "none"
            or options.get("PARITY_BUILD_SCALE_BENCHMARKS") != "ON"):
        raise ValueError("Use the opted-in, unsanitized static Release build for this runner.")
    versions = list((root / "CMakeFiles").glob("*/CMakeCXXCompiler.cmake"))
    compiler = versions[0].read_text(encoding="utf-8") if len(versions) == 1 else ""
    compiler_ids = dict(re.findall(r'set\((CMAKE_CXX_COMPILER_(?:ID|VERSION)) "([^"]+)"\)', compiler))
    windows = {}
    if platform.system() == "Windows":
        probe = (
            "$cpu = Get-CimInstance Win32_Processor | Select-Object Name,NumberOfCores,"
            "NumberOfLogicalProcessors,MaxClockSpeed;"
            "$gpu = @(Get-CimInstance Win32_VideoController | Select-Object Name,DriverVersion);"
            "$os = Get-CimInstance Win32_OperatingSystem | Select-Object Caption,Version,BuildNumber,"
            "TotalVisibleMemorySize;"
            "$power = powercfg /getactivescheme;"
            "@{cpu=$cpu;gpu=$gpu;os=$os;power=$power} | ConvertTo-Json -Depth 3 -Compress"
        )
        windows = json.loads(command("powershell.exe", "-NoProfile", "-NonInteractive", "-Command", probe))
    return {
        "source_base": command("git", "rev-parse", "HEAD"),
        "modified_source_tree": bool(command("git", "status", "--porcelain", "--ignore-submodules=all")),
        "cmake": command("cmake", "--version").splitlines()[0],
        "compiler": compiler_ids,
        "configuration": "Release",
        "options": options,
        "machine": platform.machine(),
        "os": platform.platform(),
        "windows": windows,
    }


def summarize(trials):
    metrics = {}
    for stdout in trials:
        for line in stdout.splitlines():
            fields = dict(re.findall(r"([\w]+)=([^\s]+)", line))
            if not fields:
                continue
            prefix = (line.partition(" ")[0] + "." if line.startswith(
                ("phase_ms ", "scalar_allocations ")) else "")
            for name, value in fields.items():
                try:
                    number = float(value)
                except ValueError:
                    continue
                if name in {"sample", "seed"}:
                    continue
                metrics.setdefault(prefix + name, []).append(number)
    result = {}
    for name, values in metrics.items():
        result[name] = {"count": len(values), "median": statistics.median(values),
                        "min": min(values), "max": max(values)}
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--executables", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--trials", type=int, default=3)
    args = parser.parse_args()
    if args.trials < 3 or args.executables.name.lower() != "release":
        parser.error("Use the Release output directory and at least three trials.")
    executables = args.executables.resolve()
    result = {"environment": environment(executables), "trials": args.trials,
              "unmeasured_process_warmup": 1, "cases": {}}
    for case, (name, *arguments) in CASES.items():
        binary = executables / (name + (".exe" if platform.system() == "Windows" else ""))
        before = hashlib.sha256(binary.read_bytes()).hexdigest()
        command(str(binary), *arguments)
        samples = [command(str(binary), *arguments) for _ in range(args.trials)]
        if hashlib.sha256(binary.read_bytes()).hexdigest() != before:
            raise ValueError(f"{binary} changed during measurement.")
        result["cases"][case] = {"binary_sha256": before, "arguments": arguments,
                                 "raw_stdout": samples, "summary": summarize(samples)}
        print(case, "passed", args.trials, "trials", flush=True)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
