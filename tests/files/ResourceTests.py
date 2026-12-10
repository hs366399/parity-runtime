"""Disposable Windows NTFS resources and independent postcondition checks."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main(executable):
    with tempfile.TemporaryDirectory(prefix="parity-resource-") as directory:
        root = Path(directory)
        for name in ("source/nested", "repository/nested", "restore", "outside"):
            (root / name).mkdir(parents=True)
        (root / "source" / "ok.txt").write_bytes(b"safe")
        outside = root / "outside" / "outside.txt"
        outside.write_bytes(b"unchanged")
        os.link(outside, root / "source" / "linked.txt")
        for name in ("source", "repository"):
            subprocess.run(["cmd.exe", "/d", "/c", "mklink", "/J",
                            str(root / name / "junction"), str(root / "outside")],
                           check=True, capture_output=True, timeout=5)
        subprocess.run([executable], cwd=root, timeout=15, check=True)
        assert outside.read_bytes() == b"unchanged"
        assert not (root / "outside" / "unauthorized.txt").exists()
        assert (root / "repository" / "nested" / "new.txt").read_bytes() == b"NT"
        assert not list((root / "repository").glob("**/.parity-stage-*"))
        assert not list((root / "restore").iterdir())


if __name__ == "__main__":
    main(str(Path(sys.argv[1]).resolve()))
