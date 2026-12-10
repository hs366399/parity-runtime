"""Assemble SDK and Vault archives from verified Windows x64 Release package inputs."""

import argparse
from datetime import datetime, timezone
from hashlib import sha256
import json
from pathlib import Path, PurePosixPath
import re
import shutil
import stat
import subprocess
from uuid import uuid4
from zipfile import ZIP_DEFLATED, ZipFile


ROOT = Path(__file__).resolve().parents[2]
REPOSITORY = "https://github.com/hs366399/parity-runtime"
RECEIPT = "lib/cmake/ParityRuntime/ParitySdkReceipt-release.txt"


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT, encoding="utf-8").strip()


def digest(stream):
    hashed = sha256()
    for chunk in iter(lambda: stream.read(1024 * 1024), b""):
        hashed.update(chunk)
    return hashed.hexdigest()


def file_digest(path):
    with path.open("rb") as stream:
        return digest(stream)


def archive_inventory(path, prefix=""):
    files = {}
    names = set()
    with ZipFile(path) as archive:
        for item in archive.infolist():
            if item.is_dir():
                continue
            relative = item.filename.removeprefix(prefix)
            parsed = PurePosixPath(relative)
            if (not item.filename.startswith(prefix) or parsed.is_absolute() or ".." in parsed.parts
                    or "\\" in relative or ":" in relative or relative != parsed.as_posix()
                    or relative.casefold() in names):
                raise ValueError(f"unexpected archive member {item.filename!r}")
            names.add(relative.casefold())
            with archive.open(item) as stream:
                files[relative] = digest(stream)
    return files


def verify_producer(producer, linkage):
    cache = {}
    for line in (producer / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        if line and not line.startswith(("#", "//")) and "=" in line:
            declaration, value = line.split("=", 1)
            cache[declaration.split(":", 1)[0]] = value
    if (Path(cache["CMAKE_HOME_DIRECTORY"]).resolve() != ROOT or cache["CMAKE_GENERATOR_PLATFORM"] != "x64" or
            cache["PARITY_INSTALL_SDK_VAULT_EXAMPLE"] != "ON" or
            cache["PARITY_BUILD_SHARED"] != ("ON" if linkage == "shared" else "OFF")):
        raise ValueError("producer does not match the source checkout or Windows SDK profile")
    return cache["CMAKE_GENERATOR"]


def write_sdk_archive(prefix, target, linkage):
    files = {}
    with ZipFile(target, "x", compression=ZIP_DEFLATED) as archive:
        for path in sorted(prefix.rglob("*")):
            if (path.is_symlink() or
                    getattr(path.lstat(), "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
                raise ValueError(f"SDK prefix contains a link: {path.relative_to(prefix)}")
            if path.is_file():
                name = path.relative_to(prefix).as_posix()
                files[name] = file_digest(path)
                archive.write(path, name)
    if archive_inventory(target) != files:
        raise ValueError("SDK archive differs from its tested installed prefix")
    for required in (RECEIPT, "share/Parity/licenses/LICENSE", "share/Parity/licenses/NOTICE.md",
                     "lib/cmake/ParityRuntime/ParityRuntimeConfig.cmake",
                     "share/Parity/examples/vault/vendor/nlohmann/json.hpp"):
        if required not in files:
            raise ValueError(f"full candidate SDK is missing {required}")
    if ("bin/parity_core.dll" in files) != (linkage == "shared"):
        raise ValueError("SDK archive has the wrong linkage")
    for line in (prefix / RECEIPT).read_text(encoding="utf-8").splitlines():
        checksum, name = line.split(" ", 1)
        if files.get(name) != checksum.lower():
            raise ValueError(f"SDK receipt mismatch for {name}")
    return files


def verify_vault_archive(proof_path, sdk_files, linkage):
    proof = json.loads((proof_path / "package-inventory.json").read_text(encoding="utf-8-sig"))
    if proof["configuration"] != "Release" or proof["linkage"] != linkage:
        raise ValueError("Vault verifier used a different configuration or linkage")
    if proof["sdkReceipt"]["sha256"].lower() != sdk_files[RECEIPT]:
        raise ValueError("Vault verifier consumed a different SDK receipt")
    vendor = "share/Parity/examples/vault/vendor/"
    if {item["name"]: item["sha256"].lower() for item in proof["pinnedInputs"]} != {
            "json.hpp": sdk_files[vendor + "nlohmann/json.hpp"],
            "nlohmann-json-LICENSE.MIT": sdk_files[vendor + "nlohmann-json-LICENSE.MIT"]}:
        raise ValueError("Vault verifier used different pinned JSON inputs")
    archive = proof_path / "ParityVault.zip"
    inventory = archive_inventory(archive, "Vault binary bundle/")
    if file_digest(archive) != proof["archiveSha256"].lower() or inventory != {
            item["path"]: item["sha256"].lower() for item in proof["files"]}:
        raise ValueError("Vault archive differs from the verified binary bundle")
    for name in ("share/licenses/LICENSE", "share/licenses/NOTICE.md", "share/licenses/nlohmann-json-LICENSE.MIT",
                 "bin/parity_vault_cli.exe"):
        if name not in inventory:
            raise ValueError(f"Vault archive is missing {name}")
    if inventory["share/parity_vault_manifest.json"] != proof["manifestSha256"].lower():
        raise ValueError("Vault manifest differs from its independently verified digest")
    return archive, proof, inventory


def package(key, name, version, declared, location="NONE", source=""):
    return {"SPDXID": "SPDXRef-" + key, "name": name, "versionInfo": version, "downloadLocation": location,
            "filesAnalyzed": False, "licenseDeclared": declared, "licenseConcluded": "NOASSERTION",
            "copyrightText": "NOASSERTION", "sourceInfo": source}


def spdx_document(version, commit, linkage, sdk, vault):
    def dependency(key, repository, version, license_id, gitlink, note):
        revision = git("rev-parse", f"HEAD:third_party/{gitlink}")
        return package(key, repository.split("/")[-1], version, license_id,
                       f"https://github.com/{repository}/archive/{revision}.tar.gz", f"{revision}. {note}")

    def relate(left, right, relation):
        return {"spdxElementId": "SPDXRef-" + left, "relatedSpdxElement": "SPDXRef-" + right,
                "relationshipType": relation}

    description = f"Runtime {commit}, Windows x64 MSVC Release {linkage}"
    runtime = package("Runtime", "Parity Runtime SDK", version, "Apache-2.0", source=description)
    example = package("Vault", "Parity Vault example", version, "Apache-2.0", source=description)
    for artifact, descriptor in ((sdk, runtime), (vault, example)):
        descriptor["packageFileName"] = artifact.name
        descriptor["checksums"] = [{"algorithm": "SHA256", "checksumValue": file_digest(artifact)}]

    return {
        "spdxVersion": "SPDX-2.3", "dataLicense": "CC0-1.0", "SPDXID": "SPDXRef-DOCUMENT",
        "name": f"Parity Windows x64 Release {linkage} candidate",
        "documentNamespace": f"{REPOSITORY}/spdx/{commit}/{linkage}/{uuid4()}",
        "creationInfo": {"created": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
                         "creators": ["Tool: Parity Windows candidate evidence"]},
        "packages": [runtime, example,
                     dependency("spdlog", "gabime/spdlog", "1.17.0", "MIT", "spdlog",
                                "Private, statically linked logging."),
                     {**dependency("fmt", "gabime/spdlog", "12.1.0", "MIT WITH fmt-exception", "spdlog",
                                   "Bundled formatter at the spdlog gitlink."), "name": "fmt"},
                     dependency("httplib", "yhirose/cpp-httplib", "0.69.0", "MIT", "cpp-httplib",
                                "Private MCP HTTP adapter; TLS and compression disabled."),
                     dependency("json", "nlohmann/json", "3.12.0", "MIT", "nlohmann-json",
                                "Private CLI/MCP codec and optional Vault source input.")],
        "relationships": [relate("DOCUMENT", "Runtime", "DESCRIBES"), relate("DOCUMENT", "Vault", "DESCRIBES"),
                          relate("Runtime", "spdlog", "STATIC_LINK"), relate("spdlog", "fmt", "CONTAINS"),
                          relate("Runtime", "httplib", "DEPENDS_ON"), relate("Runtime", "json", "DEPENDS_ON"),
                          relate("Vault", "Runtime", "DEPENDS_ON"), relate("Vault", "json", "DEPENDS_ON")],
    }


def generate(options):
    commit = git("rev-parse", "HEAD")
    if commit != options.commit or git("status", "--porcelain", "--untracked-files=no", "--ignore-submodules=none"):
        raise ValueError("use a clean checkout of the selected candidate commit")
    producer = options.producer.resolve(strict=True)
    prefix = options.sdk_prefix.resolve(strict=True)
    proof_path = options.vault_proof.resolve(strict=True)
    output = options.output.resolve()
    if any(output.is_relative_to(input_path) for input_path in (producer, prefix, proof_path)):
        raise ValueError("use an output directory outside all package inputs")
    generator = verify_producer(producer, options.linkage)
    version_file = prefix / "include/Parity/Core/Version.h"
    version = re.search(r'VersionString\s*=\s*"([^"]+)"', version_file.read_text(encoding="utf-8"))
    if not version:
        raise ValueError("missing installed SDK version")
    output.mkdir(parents=True, exist_ok=False)
    suffix = f"{version[1]}-{commit[:7]}-windows-x64-msvc-{options.linkage}"
    sdk = output / f"ParityRuntime-{suffix}.zip"
    vault = output / f"ParityVault-{suffix}.zip"
    sdk_files = write_sdk_archive(prefix, sdk, options.linkage)
    core = "bin/parity_core.dll" if options.linkage == "shared" else "lib/parity_core.lib"
    if sdk_files.get(core) != file_digest(producer / "Release" / Path(core).name):
        raise ValueError("SDK Core binary differs from the selected producer")
    archive, proof, vault_files = verify_vault_archive(proof_path, sdk_files, options.linkage)
    shutil.copy2(archive, vault)
    if file_digest(vault) != proof["archiveSha256"].lower():
        raise ValueError("copied Vault archive differs from its verified input")
    sbom = output / "candidate.spdx.json"
    sbom.write_text(json.dumps(spdx_document(version[1], commit, options.linkage, sdk, vault), indent=2) + "\n",
                    encoding="utf-8")
    inventory = output / "package-members.json"
    inventory.write_text(json.dumps({"source": commit, "version": version[1], "linkage": options.linkage,
                                     "generator": generator, "toolchain": proof["toolchain"],
                                     "producerCoreSha256": sdk_files[core],
                                     "sdkReceiptSha256": sdk_files[RECEIPT],
                                     "vaultManifestSha256": proof["manifestSha256"].lower(),
                                     "archives": {sdk.name: sdk_files, vault.name: vault_files}},
                                    indent=2, sort_keys=True) + "\n", encoding="utf-8")
    (output / "SHA256SUMS.txt").write_text(
        "".join(f"{file_digest(path)}  {path.name}\n" for path in (sdk, vault, sbom, inventory)), encoding="utf-8")
    print(f"Verified and wrote {len(sdk_files)} SDK files and {len(vault_files)} Vault files for {options.linkage}.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--commit", required=True)
    parser.add_argument("--linkage", choices=("static", "shared"), required=True)
    parser.add_argument("--producer", type=Path, required=True)
    parser.add_argument("--sdk-prefix", type=Path, required=True)
    parser.add_argument("--vault-proof", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    generate(parser.parse_args())
