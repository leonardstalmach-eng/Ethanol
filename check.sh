#!/bin/bash
# Run from a logged-in macOS desktop. No game, account or remote server needed.
set -euo pipefail
cd "$(dirname "$0")"
app="${1:-build/Ethanol Integrated.app}"
bin="$app/Contents/MacOS/Ethanol"
codesign --verify --deep --strict "$app"
test -x "$bin"
bundled="$app/Contents/Resources/Python/bin/python3.12"
python="${PYTHON:-python3}"
if [[ -x "$bundled" ]]; then python="$bundled"; fi
"$python" -IB -c 'import sys; assert (3,12) <= sys.version_info < (3,15), "Use Python 3.12, 3.13 or 3.14"'
"$python" -IB check_package.py "$app"
PYTHONPATH="$PWD/viewer" "$python" -B -m unittest discover -s tests
home="$(mktemp -d)"
trap 'rm -rf "$home"' EXIT
export HOME="$home" CFFIXED_USER_HOME="$home"
"$bin" --check
"$python" -IB -c 'import subprocess, sys
subprocess.run([sys.argv[1], "--files-smoke-test"], timeout=60, check=True)' "$bin"
