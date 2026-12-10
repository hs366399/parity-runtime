"""Independent filesystem oracle for the Windows Vault business example."""

import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def require(value, message):
    if not value:
        raise AssertionError(message)


def decode(path):
    checksum, record = path.read_bytes().split(b"\n", 1)
    require(hashlib.sha256(record).hexdigest().encode() == checksum, path.name)
    return json.loads(record)


def run_suite(executable, root):
    source = root / "source"
    repository = root / "repository"
    for name in (source, repository, root / "restore"):
        name.mkdir()
    (source / "empty").mkdir()
    (source / "skip").mkdir()
    (source / "skip" / "ignored.txt").write_bytes(b"excluded")
    payload = bytes(range(256)) * 2048
    fixture = {"payload.bin": payload, "café 空.txt": b"unicode\n", "zero": b""}
    for name, content in fixture.items():
        (source / name).write_bytes(content)

    def run(mode):
        return subprocess.check_output([executable, mode], cwd=root, text=True, timeout=20).split()

    def catalog():
        return {p.name: p.read_bytes() for p in repository.glob("commit-*.json")}

    def check_snapshot(name, expected):
        record = decode(repository / name)["value"]
        entries = record["entries"]
        require({"empty"} == {item["path"][0] for item in entries if item["directory"]},
                "empty folder or exclusion")
        actual = {item["path"][0]: item for item in entries if not item["directory"]}
        require(actual.keys() == expected.keys(), "entry set")
        for path, data in expected.items():
            digest = hashlib.sha256(data).hexdigest()
            require(actual[path]["digest"] == digest, "independent digest")
            require((repository / f"blob-{digest}").read_bytes() == data, "stored bytes")
            require(actual[path]["size"] == len(data), "stored length")
            mtime_ns = (source / path).stat().st_mtime_ns
            require(actual[path]["lastWrite"] == mtime_ns // 100 + 116444736000000000,
                    "source last-write metadata")
        return record["summary"]["id"]

    first = run("create")
    require(first[2] == check_snapshot("commit-2.json", fixture), "first snapshot identity")
    require(int(first[4]) == sum(map(len, fixture.values())), "first stored byte count")
    repeat = run("repeat")
    require(repeat[:2] == first[:2] and repeat[2] != first[2] and repeat[4] == "0",
            "stable repository/profile identity and deduplication")
    require(repeat[2] == check_snapshot("commit-3.json", fixture), "repeat snapshot identity")
    before = catalog()
    run("deny")
    require(catalog() == before and not list((root / "restore").iterdir()), "denied effect")
    require(not (repository / "poisoned").exists() and not (repository / "unflushed").exists(),
            "an invalid stage became visible")
    require(all((source / name).read_bytes() == data for name, data in fixture.items()),
            "backup mutated source")

    def terminate_at(mode):
        child = subprocess.Popen([executable, mode], cwd=root, stdin=subprocess.PIPE,
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            ready = child.stdout.readline().split()
            require(ready and ready[0] == "ready", "child milestone")
            run("busy")
        finally:
            if child.poll() is None:
                child.kill()
            child.communicate(timeout=10)
        return ready[1:]

    terminate_at("abandon")
    require(catalog() == before, "unpublished stage changed history")
    require(list(repository.glob(".parity-stage-*")), "fixture left no interrupted stage")
    require(run("inspect") == [first[0], first[1], "3", "2"], "restart before publication")

    payload_path = source / "payload.bin"
    times = payload_path.stat()
    fixture["payload.bin"] = b"\x87" + payload[1:]
    payload_path.write_bytes(fixture["payload.bin"])
    os.utime(payload_path, ns=(times.st_atime_ns, times.st_mtime_ns))
    terminate_at("after")
    require(run("inspect") == [first[0], first[1], "4", "3"], "restart after publication")
    check_snapshot("commit-4.json", fixture)
    require(all(catalog()[name] == data for name, data in before.items()), "changed prior history")

    before = catalog()
    fixture_digest = hashlib.sha256(fixture["payload.bin"]).hexdigest()
    corrupted = repository / f"blob-{fixture_digest}"
    corrupted.write_bytes(b"\x32" + fixture["payload.bin"][1:])
    run("fail")
    require(catalog() == before, "corrupt reused object created a snapshot")
    corrupted.write_bytes(fixture["payload.bin"])
    orphan_bytes = b"should survive only as an unreferenced blob"
    (source / "000-new.txt").write_bytes(orphan_bytes)
    os.link(payload_path, source / "linked.bin")
    run("fail")
    require(catalog() == before, "linked source created a snapshot")
    orphan = repository / ("blob-" + hashlib.sha256(orphan_bytes).hexdigest())
    require(orphan.read_bytes() == orphan_bytes, "late failure did not leave the expected orphan")
    (source / "linked.bin").unlink()
    (source / "000-new.txt").unlink()

    corrupted.unlink()
    run("invalid")
    snapshot_id = decode(repository / "commit-4.json")["value"]["summary"]["id"]
    subprocess.run([executable, "diagnose"], cwd=root, input=snapshot_id + "\n",
                   text=True, check=True, timeout=20)
    corrupted.write_bytes(fixture["payload.bin"])
    last = repository / "commit-4.json"
    saved = last.read_bytes()
    broken = decode(last)
    broken["format"] = 2
    body = json.dumps(broken, sort_keys=True, ensure_ascii=False, separators=(",", ":")).encode()
    last.write_bytes(hashlib.sha256(body).hexdigest().encode() + b"\n" + body)
    run("invalid")
    last.write_bytes(saved)
    require(run("inspect") == [first[0], first[1], "4", "3"], "recovered valid catalog")
    comparison, = run("compare")
    subprocess.run([executable, "comparison-reopen"], cwd=root, input=comparison + "\n",
                   text=True, check=True, timeout=20)
    run("verify")
    corrupted.write_bytes(b"\x32" + fixture["payload.bin"][1:])
    run("verify-corrupt")
    corrupted.write_bytes(fixture["payload.bin"])
    conflict = root / "restore" / "PAYLOAD.BIN"
    conflict.write_bytes(b"existing data")
    persistent_before = catalog()
    run("restore-conflict")
    require(list((root / "restore").iterdir()) == [conflict] and
            conflict.read_bytes() == b"existing data" and catalog() == persistent_before,
            "preflight mutated one of the roots")
    conflict.unlink()
    restore, = run("restore")
    require((root / "restore" / "empty").is_dir(), "empty directory restore")
    for name in ("payload.bin", "café 空.txt"):
        output = root / "restore" / name
        require(output.read_bytes() == fixture[name], "restored exact bytes")
        require(output.stat().st_mtime_ns == (source / name).stat().st_mtime_ns,
                "restored exact last-write time")
    subprocess.run([executable, "restore-status"], cwd=root, input=restore + "\n",
                   text=True, check=True, timeout=20)
    name = source / "café 空.txt"
    intermediate = name.with_name("case-change.tmp")
    name.rename(intermediate)
    intermediate.rename(name.with_name("Café 空.txt"))
    for index in range(19):
        (source / f"managed-{index:02}.bin").write_bytes(f"managed data {index}".encode())
    (source / "deep").mkdir()
    (source / "deep" / "leaf.bin").write_bytes(b"nested")
    managed = run("managed")
    require((root / "restore" / "zero").read_bytes() == b"", "managed restore contents")
    require((root / "restore" / "deep" / "leaf.bin").read_bytes() == b"nested",
            "restore failed to create nested parents")
    (root / "restore" / "deep" / "leaf.bin").unlink()
    (root / "restore" / "deep").rmdir()
    blocked_parent = root / "restore" / "deep"
    blocked_parent.write_bytes(b"existing file")
    run("nested-conflict")
    require(blocked_parent.read_bytes() == b"existing file", "restore overwrote a non-directory parent")
    subprocess.run([executable, "managed-reopen"], cwd=root, input=" ".join(managed) + "\n",
                   text=True, check=True, timeout=20)
    interrupted_backup, = terminate_at("managed-interrupt-backup")
    subprocess.run([executable, "recover-backup"], cwd=root, input=interrupted_backup + "\n",
                   text=True, check=True, timeout=20)
    (root / "restore" / "zero").unlink()
    interrupted_restore, = terminate_at("managed-interrupt-restore")
    require((root / "restore" / "zero").read_bytes() == b"", "file was not visible before the receipt")
    subprocess.run([executable, "recover-restore"], cwd=root, input=interrupted_restore + "\n",
                   text=True, check=True, timeout=20)
    stopped, = run("managed-stop")
    subprocess.run([executable, "stopped-job"], cwd=root, input=stopped + "\n",
                   text=True, check=True, timeout=20)
    print(f"Verified {len(fixture)} file contents, two reuse/recovery paths, and {len(before)} records")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="vault-test-", dir=Path.cwd()) as directory:
        run_suite(Path(sys.argv[1]).resolve(), Path(directory))
