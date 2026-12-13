#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
PYTHONDONTWRITEBYTECODE=1 "${PYTHON:-python3}" "$root/tests/ttttexturegenerator/main.py"
