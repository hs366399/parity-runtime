#!/usr/bin/env bash
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)
if ! command -v python3 >/dev/null 2>&1 ||
    ! python3 -c 'import sys; sys.exit(0 if sys.version_info >= (3, 10) else 1)' >/dev/null 2>&1; then
    printf '%s\n' 'Parity requires an installed Python 3.10 or later. Put python3 on PATH.' >&2
    exit 1
fi
exec python3 -B "$root/tools/examples/run_examples.py" "$@"
