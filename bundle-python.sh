#!/bin/bash
# Called only by the optional self-contained build, before outer app signing.
set -euo pipefail
umask 022
app="${1:?Usage: bash bundle-python.sh /path/to/unsigned/Ethanol.app}"
res="$app/Contents/Resources"
if [[ ! -d "$res" || -L "$app" || -L "$app/Contents" || -L "$res" ||
      -e "$app/Contents/_CodeSignature" || -e "$res/Python" || -L "$res/Python" ]]; then
    echo "Bundle Python into a fresh, unsigned app with an empty Python destination." >&2
    exit 1
fi

work="$(mktemp -d "$res/.python-build.XXXXXXXX")"
trap 'rm -rf "$work"' EXIT
archive="$work/python.tar.zst"
url='https://github.com/astral-sh/python-build-standalone/releases/download/20260901/cpython-3.12.14%2B20260901-aarch64-apple-darwin-pgo%2Blto-full.tar.zst'
sha='dbefa04d4107b449e17022f9c78d3eacbd37a1aa8c166c6220dbd95addf3f318'
if [[ -n "${ETHANOL_PYTHON_ARCHIVE:-}" ]]; then
    test -f "$ETHANOL_PYTHON_ARCHIVE"
    cp "$ETHANOL_PYTHON_ARCHIVE" "$archive"
else
    echo "Downloading Astral's CPython 3.12.14 release for Apple silicon"
    /usr/bin/curl --disable --fail --silent --show-error --location \
        --proto '=https' --proto-redir '=https' --max-filesize 54682677 \
        --retry 2 --connect-timeout 15 --max-time 300 --output "$archive" "$url"
fi
if [[ "$(stat -f %z "$archive")" != 54682677 || "$(/usr/bin/shasum -a 256 < "$archive")" != "$sha  -" ]]; then
    echo "The Python archive did not match the pinned release." >&2
    exit 1
fi

# This build statically includes the modules used by Ethanol. Keep only the
# interpreter, selected standard-library sources and upstream license notices.
root="$work/Python"
"${PYTHON:-python3}" -IB - "$archive" "$root" <<'PY'
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import sys
import tarfile

archive, root = map(Path, sys.argv[1:])
stdlib = PurePosixPath("python/install/lib/python3.12")
notices = PurePosixPath("python/licenses")
modules = set("""
__future__ _collections_abc _compat_pickle _compression _markupbase _osx_support
_py_abc _pydatetime _pydecimal _pyio _pylong _sitebuiltins _strptime _threading_local _weakrefset
abc argparse ast base64 bisect bz2 calendar cmd code codecs codeop contextlib contextvars
copy copyreg csv dataclasses datetime decimal difflib dis enum filecmp fileinput fnmatch
fractions functools genericpath getopt getpass gettext glob gzip hashlib heapq hmac inspect io
ipaddress keyword linecache locale lzma mimetypes netrc ntpath nturl2path numbers opcode operator
optparse os pathlib pickle pkgutil platform plistlib posixpath pprint py_compile queue quopri
random reprlib runpy secrets selectors shlex shutil signal site socket socketserver ssl stat
string stringprep struct subprocess sysconfig tarfile tempfile textwrap threading time token
tokenize traceback types typing uuid warnings weakref zipimport
""".split())
packages = set("""
asyncio collections concurrent ctypes email encodings html http importlib json logging re
sqlite3 unittest urllib xml zipfile
""".split())

def destination(src):
    if src.is_absolute() or ".." in src.parts:
        raise ValueError("Invalid archive path")
    if src == PurePosixPath("python/install/bin/python3.12"):
        return root / "bin/python3.12"
    if src.parent == notices and src.match("LICENSE.*.txt"):
        return root / "licenses" / src.name
    if not src.is_relative_to(stdlib):
        return None
    rel = src.relative_to(stdlib)
    if rel == PurePosixPath("LICENSE.txt"):
        return root / "lib/python3.12" / rel
    if rel.suffix != ".py" or any(p in {"test", "tests", "__pycache__"} for p in rel.parts):
        return None
    if (len(rel.parts) == 1 and rel.stem in modules) or rel.parts[0] in packages:
        return root / "lib/python3.12" / rel

def unpack(stream):
    with tarfile.open(fileobj=stream, mode="r|", bufsize=1024**2) as package:
        for member in package:
            out = destination(PurePosixPath(member.name))
            if out is None or member.isdir():
                continue
            if not member.isfile() or not 0 <= member.size <= 32 * 1024**2:
                raise ValueError("Unexpected Python archive entry: " + member.name)
            out.parent.mkdir(parents=True, exist_ok=True)
            with package.extractfile(member) as source, out.open("xb") as target:
                shutil.copyfileobj(source, target)
    # Consume any remaining tar padding before the external decompressor exits.
    while stream.read(1024**2):
        pass

if sys.version_info >= (3, 14):
    from compression import zstd
    with zstd.open(archive, "rb") as stream:
        unpack(stream)
elif shutil.which("zstd"):
    with subprocess.Popen(["zstd", "-dcq", str(archive)], stdout=subprocess.PIPE) as proc:
        unpack(proc.stdout)
        if proc.wait():
            raise SystemExit("Failed to decompress the Python archive.")
else:
    raise SystemExit("Bundling needs zstd or a Python 3.14 builder with compression.zstd.")
if len(list((root / "licenses").glob("LICENSE.*.txt"))) != 19:
    raise SystemExit("Missing upstream Python notices.")
(root / "lib/python3.12/lib-dynload").mkdir()
PY

bin="$root/bin/python3.12"
chmod 755 "$bin"
test -s "$root/lib/python3.12/LICENSE.txt"
test -z "$(find "$root" -type l -print -quit)"
/usr/bin/codesign --force --sign - "$bin"
/usr/bin/codesign --verify --strict "$bin"
"$bin" -IB - "$root" <<'PY'
import os, sys
from pathlib import Path
assert sys.version_info[:3] == (3, 12, 14)
assert all(os.path.samefile(prefix, sys.argv[1]) for prefix in (sys.prefix, sys.exec_prefix))
assert all(Path(entry).resolve().is_relative_to(Path(sys.argv[1]).resolve()) for entry in sys.path)
import argparse, ctypes, hashlib, http.client, http.server, ipaddress, json, lzma
import plistlib, secrets, sqlite3, ssl, subprocess, tarfile, tempfile, urllib.parse, zipfile
assert ssl.create_default_context().cert_store_stats()["x509_ca"] > 0
PY
cp "$(dirname "$0")/docs/python-runtime.md" "$root/"
mv -n "$root" "$res/Python"
test ! -d "$root"
echo "Bundled verified CPython 3.12.14"
