#!/bin/bash
# Build the Windows graphics helper locally.
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
cc=/opt/homebrew/bin/x86_64-w64-mingw32-gcc
if [[ ! -x "$cc" ]]; then cc="$(command -v x86_64-w64-mingw32-gcc)"; fi
mkdir -p build
out=build/d3d12_eb_shim.dll
tmp="$(mktemp -d build/.trial.XXXXXXXX)"
"$cc" -O2 -Wall -Wextra -shared -static-libgcc -Wl,--no-insert-timestamp \
  -o "$tmp/d3d12_eb_shim.dll" src/d3d12_eb_shim.c
if [[ -f "$out" ]]; then cp -p "$out" "$tmp/previous.dll"; fi
mv "$tmp/d3d12_eb_shim.dll" "$out"
if [[ ! -f "$tmp/previous.dll" ]]; then rmdir "$tmp"; fi
shasum -a 256 "$out"
