"""Build and run the examples described by registry.json."""

import argparse
import contextlib
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

from counter_session import DEFAULT_PROMPT, add_counter_arguments, codex_executable, launch_counter


ROOT = Path(__file__).resolve().parents[2]
REGISTRY = Path(__file__).with_name("registry.json")
FEATURES = {
    "cli": ("PARITY_ENABLE_CLI", ("nlohmann-json",)),
    "mcp": ("PARITY_ENABLE_MCP", ("cpp-httplib", "nlohmann-json")),
    "vault": ("PARITY_BUILD_VAULT", ("nlohmann-json",)),
}


class LaunchError(RuntimeError):
    pass


@dataclass(frozen=True)
class Toolchain:
    cmake: str
    version: tuple
    generator: str
    identity: str
    arguments: tuple


def installed(name):
    return shutil.which(name + ".exe" if os.name == "nt" else name)


def required(name, instruction):
    path = installed(name)
    if not path:
        raise LaunchError(instruction)
    return path


def run(arguments, *, capture=False, cwd=None):
    result = subprocess.run(arguments, cwd=cwd, check=False, text=True,
                            encoding="utf-8", errors="replace", capture_output=capture)
    if result.returncode:
        if capture and result.stderr:
            print(result.stderr.rstrip(), file=sys.stderr)
        raise LaunchError(f"{Path(arguments[0]).name} exited with code {result.returncode}")
    return result.stdout


def version_tuple(version):
    match = re.match(r"^(\d+(?:\.\d+)+)", version)
    return tuple(map(int, match[1].split("."))) if match else ()


def windows_toolchain(generators):
    program_files = os.environ.get("ProgramFiles(x86)")
    vswhere = installed("vswhere")
    if not vswhere and program_files:
        candidate = Path(program_files) / "Microsoft Visual Studio/Installer/vswhere.exe"
        if candidate.is_file():
            vswhere = str(candidate)
    if not vswhere:
        raise LaunchError("Install Visual Studio or Build Tools with the Desktop development with C++ workload.")

    instances = json.loads(run([vswhere, "-products", "*", "-requires",
                                "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                                "-format", "json", "-utf8"], capture=True))
    available = {}
    for name in generators:
        match = re.match(r"^Visual Studio (\d+) ", name)
        if match:
            available[int(match[1])] = name
    for instance in sorted(instances, key=lambda row: version_tuple(row["installationVersion"]),
                           reverse=True):
        version = version_tuple(instance["installationVersion"])
        if not version or version[0] not in available or instance.get("isComplete") is False:
            continue
        path = instance["installationPath"]
        return available[version[0]], f"{path}:{instance['installationVersion']}", (
            "-A", "x64", f"-DCMAKE_GENERATOR_INSTANCE={path}",
        )
    raise LaunchError("No supported Visual Studio generator matches the installed C++ workload. "
                      "Update CMake or install a matching Visual Studio C++ toolchain.")


def windows_kit():
    import winreg

    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE,
                            r"SOFTWARE\Microsoft\Windows Kits\Installed Roots",
                            access=winreg.KEY_READ | winreg.KEY_WOW64_32KEY) as key:
            return Path(winreg.QueryValueEx(key, "KitsRoot10")[0])
    except OSError:
        program_files = os.environ.get("ProgramFiles(x86)")
        if program_files:
            return Path(program_files) / "Windows Kits/10"
        raise LaunchError("Install a Windows SDK using the Visual Studio Installer.") from None


def check_windows_sdk():
    kit = windows_kit()
    includes = kit / "Include"
    sdk_versions = [version_tuple(p.name) for p in includes.glob("10.*")
                    if (p / "um/Windows.h").is_file()
                    and (kit / "Lib" / p.name / "um/x64/kernel32.lib").is_file()]
    if not sdk_versions:
        raise LaunchError("Install an x64 Windows SDK using the Visual Studio Installer.")


def discover(platform):
    cmake = required("cmake", "Install CMake 3.25 or later and put it on PATH.")
    capabilities = json.loads(run([cmake, "-E", "capabilities"], capture=True))
    version = tuple(capabilities["version"][key] for key in ("major", "minor", "patch"))
    if version < (3, 25):
        raise LaunchError("Parity requires CMake 3.25 or later.")
    generators = {g["name"] for g in capabilities["generators"]}
    if platform == "windows":
        name, identity, arguments = windows_toolchain(generators)
        check_windows_sdk()
    else:
        if "Ninja" not in generators:
            raise LaunchError("Install a CMake build with the Ninja generator available.")
        ninja = required("ninja", "Install Ninja and put it on PATH.")
        requested = os.environ.get("CXX")
        choices = [requested] if requested else ["g++", "clang++"]
        compiler = next((path for name in choices if (path := shutil.which(name))), None)
        if not compiler:
            raise LaunchError("Install a C++20 compiler or set CXX to its executable.")
        name, identity = "Ninja", compiler
        arguments = (f"-DCMAKE_CXX_COMPILER={compiler}", f"-DCMAKE_MAKE_PROGRAM={ninja}")
    return Toolchain(cmake, version, name, identity, arguments)


def initialize_submodules(root, features):
    git = required("git", "Install Git and put it on PATH. Clone Parity to initialize its pinned dependencies.")
    dependencies = ["third_party/spdlog"]
    for feature in sorted(features):
        dependencies.extend(f"third_party/{name}" for name in FEATURES[feature][1])
    dependencies = list(dict.fromkeys(dependencies))
    status = run([git, "-C", str(root), "submodule", "status", "--", *dependencies], capture=True)
    missing = []
    for line in status.splitlines():
        fields = line[1:].split()
        if len(fields) < 2 or fields[1] not in dependencies:
            raise LaunchError("Git could not identify a required pinned dependency.")
        if line[0] in "+U":
            raise LaunchError(f"{fields[1]} differs from the pinned checkout. "
                              "Review its local state and restore the expected submodule revision.")
        if line[0] == "-":
            missing.append(fields[1])
    if missing:
        run([git, "-C", str(root), "submodule", "update", "--init", "--", *missing])


def configure_arguments(root, build, config, features, toolchain):
    options = ["-DPARITY_BUILD_EXAMPLES=ON", "-DPARITY_BUILD_TESTS=OFF",
               "-DPARITY_BUILD_SHARED=OFF", "-DPARITY_BUILD_ACTION_BAKER=OFF",
               "-DPARITY_BUILD_MCP_FUZZER=OFF"]
    options += [f"-D{option}={'ON' if feature in features else 'OFF'}"
                for feature, (option, _) in FEATURES.items()]
    if toolchain.generator == "Ninja":
        options.append(f"-DCMAKE_BUILD_TYPE={config}")
    return [toolchain.cmake, "-S", str(root), "-B", str(build), "-G", toolchain.generator,
            *toolchain.arguments, *options]


def build_directory(root, config, features, toolchain):
    identity = [toolchain.cmake, toolchain.version, toolchain.generator, toolchain.identity,
                toolchain.arguments, sorted(features), config]
    key = hashlib.sha256(json.dumps(identity).encode("utf-8")).hexdigest()[:12]
    name = "-".join(sorted(features)) or "console"
    return root / f"{name}-{config.lower()}-{key}"


@contextlib.contextmanager
def build_lock(build):
    build.mkdir(parents=True, exist_ok=True)
    with (build / ".launcher.lock").open("a+b") as lock:
        if lock.tell() == 0:
            lock.write(b"\x00")
            lock.flush()
        lock.seek(0)
        try:
            if os.name == "nt":
                import msvcrt
                msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            raise LaunchError("Another launcher is building this profile. Retry when it finishes.") from None
        yield


def artifact(build, config, target):
    reply = build / ".cmake/api/v1/reply"
    try:
        index_file = max(reply.glob("index-*.json"))
        index = json.loads(index_file.read_text(encoding="utf-8"))
        filename = index["reply"]["codemodel-v2"]["jsonFile"]
        model = json.loads((reply / filename).read_text(encoding="utf-8"))
        cfg = next(item for item in model["configurations"] if item["name"] == config)
        entry = next(item for item in cfg["targets"] if item["name"] == target)
        descriptor = json.loads((reply / entry["jsonFile"]).read_text(encoding="utf-8"))
    except (KeyError, StopIteration, ValueError, OSError):
        raise LaunchError(f"CMake did not report target {target} in {config}. Check the build output.") from None
    for file in descriptor.get("artifacts", ()):
        path = build / file["path"]
        if path.is_file() and (path.suffix.lower() == ".exe" if os.name == "nt"
                               else os.access(path, os.X_OK)):
            return path
    raise LaunchError(f"The build finished without a runnable {target} artifact in {config}.")


def build_example(root, build_root, platform, config, example):
    features = example["features"]
    toolchain = discover(platform)
    initialize_submodules(root, features)
    build = build_directory(build_root, config, features, toolchain)
    target = example["target"]
    with build_lock(build):
        query = build / ".cmake/api/v1/query"
        query.mkdir(parents=True, exist_ok=True)
        (query / "codemodel-v2").touch()
        print(f"Building {target} ({config}) in {build}", flush=True)
        run(configure_arguments(root, build, config, features, toolchain))
        run([toolchain.cmake, "--build", str(build), "--config", config, "--target", target])
        return artifact(build, config, target)


def choose(options):
    print("Parity examples")
    for index, item in enumerate(options, 1):
        print(f"  {index}. {item['title']} ({item['id']})")
    print("  0. Exit")
    while True:
        value = input("Select an example: ").strip()
        if value.isascii() and value.isdecimal() and len(value) <= len(str(len(options))):
            index = int(value)
            if index == 0:
                return None
            if index <= len(options):
                return options[index - 1]
        print("Enter a number from the menu.")


def main(arguments=None):
    if sys.version_info < (3, 10):
        raise LaunchError("Parity requires an installed Python 3.10 or later.")
    platform = {"win32": "windows", "linux": "linux"}.get(sys.platform)
    if platform is None:
        raise LaunchError("The example launcher supports Windows and Linux.")
    raw = list(sys.argv[1:] if arguments is None else arguments)
    if "--" in raw:
        split = raw.index("--")
        args, forwarded = raw[:split], raw[split + 1:]
    else:
        args, forwarded = raw, []
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--example", metavar="ID", help="select an example without the menu")
    parser.add_argument("--list", action="store_true", help="list example IDs for this platform")
    parser.add_argument("--config", choices=("Release", "Debug"), default="Release")
    parser.add_argument("--build-root", type=Path, default=ROOT / "build/example-launcher")
    parser.add_argument("--build-only", action="store_true", help="configure and build without launching")
    add_counter_arguments(parser)
    opts = parser.parse_args(args)

    options = [item for item in json.loads(REGISTRY.read_text(encoding="utf-8"))
               if platform in item["platforms"]]
    if opts.list:
        for item in options:
            print(f"{item['id']}  {item['title']}")
        return 0
    if opts.example:
        example = next((item for item in options if item["id"] == opts.example), None)
        if not example:
            raise LaunchError(f"Example {opts.example!r} is unavailable on this platform. Use --list.")
    else:
        if not sys.stdin.isatty():
            raise LaunchError("Select an example with --example ID or use --list in a noninteractive shell.")
        example = choose(options)
        if example is None:
            return 0

    is_mcp = example.get("mode") == "codex"
    if is_mcp and forwarded:
        parser.error("Use --prompt for the MCP Counter. The launcher supplies the host and Codex arguments.")
    if not is_mcp and (opts.codex or opts.mutable or opts.prompt is not None):
        parser.error("--codex, --mutable, and --prompt apply to mcp-counter.")
    client = codex_executable(opts.codex) if is_mcp and not opts.build_only else None
    executable = build_example(ROOT, opts.build_root.resolve(), platform, opts.config, example)
    if opts.build_only:
        print(executable)
        return 0
    if is_mcp:
        prompt = opts.prompt
        if prompt is None:
            prompt = DEFAULT_PROMPT
            if sys.stdin.isatty() and not opts.example:
                prompt = input("Codex prompt (Enter to query the Counter): ").strip() or prompt
        return launch_counter(executable, client, opts.mutable, prompt)
    return subprocess.run([executable, *example.get("arguments", ()), *forwarded],
                          check=False).returncode


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, RuntimeError, ValueError, EOFError) as error:
        print(f"Parity example launcher: {error}", file=sys.stderr)
        sys.exit(1)
    except KeyboardInterrupt:
        print("\nParity example launcher interrupted.", file=sys.stderr)
        sys.exit(130)
