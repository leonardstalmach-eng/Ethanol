#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Build the two offline replay plug-ins without running any Windows code.
set -euo pipefail
export LC_ALL=C
if [[ $# != 2 || ! -f "$1" || -z "$2" || -e "$2" || -L "$2" ]]; then
    echo "Usage: LLVM_MINGW=/path/to/llvm-mingw bash $0 /path/to/ViceHook.dll /path/to/new-output" >&2
    exit 2
fi
expected=46392d8109bb86ebf2135725b2ad0a5aefc13c855d362841b74a8f68cbeb6db0
if [[ "$(shasum -a 256 < "$1" | awk '{print $1}')" != "$expected" ]]; then
    echo "Use ViceHook.dll from ViceHook 0.29.2." >&2
    exit 1
fi

src="$(cd "$(dirname "$0")" && pwd -P)"
menu="$(cd "${MENU_DIR:-$src/../menu}" && pwd -P)"
[[ -f "$menu/sdk/natives.h" ]] || { echo "Missing menu/sdk/natives.h" >&2; exit 1; }
target=x86_64-w64-mingw32
llvm="$(cd "${LLVM_MINGW:?Set LLVM_MINGW to the extracted llvm-mingw directory}" && pwd -P)"
compiler="$llvm/bin/$target-clang++"
for tool in "$compiler" "$target-objdump" "$target-dlltool" "$target-g++"; do
    command -v "$tool" >/dev/null || { echo "Missing $tool" >&2; exit 1; }
done
mkdir -- "$2"
out="$(cd "$2" && pwd -P)"
work="$(mktemp -d "$out/.objects.XXXXXXXX")"
trap 'rm -rf "$work"' EXIT
export TMPDIR="$work"
mkdir "$work/camera" "$work/obj"
{
    echo 'LIBRARY ViceHook.dll'
    echo 'EXPORTS'
    "$target-objdump" -p "$1" | sed -n '/Ordinal\/Name Pointer/,/^$/p' | awk '/\+base\[/{print $NF}'
} > "$work/camera/vh.def"

cd "$work"
"$target-dlltool" -d camera/vh.def -l camera/libvicehook.a
"$target-g++" -std=c++20 -O2 -msse4.2 -mno-avx -shared -static -s -D_WIN32_WINNT=0x0A00 \
    -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_CRT_RAND_S -Wall -Wno-unused-function -Wno-class-memaccess \
    -I"$menu" -Wl,--no-insert-timestamp,--image-base,0x369d00000 \
    -o EthanolCamera.asi "$src/Camera.cpp" camera/libvicehook.a

diary_compile() {
    "$compiler" -std=c++17 -O2 -msse4.2 -mno-avx -fms-extensions -fseh-exceptions -DDD_RUNTIME=1 \
        -D_CRT_SECURE_NO_WARNINGS -D_WIN32_WINNT=0x0A00 -DNOMINMAX -DWIN32_LEAN_AND_MEAN -D_CRT_RAND_S \
        -I"$menu/sdk" -I"$src/diary/include" -fno-color-diagnostics -w "$@"
}
export compiler menu src
export -f diary_compile
printf '%s\0' "$src"/diary/src/*.cpp | xargs -0 -P 2 -n 1 /bin/bash -c \
    'name="${1##*/}"; diary_compile -c "$1" -o "obj/${name%.cpp}.o"' _
diary_compile -shared -static -s -Wl,--no-insert-timestamp,--image-base,0x366000000 \
    -o EthanolReplay.asi obj/*.o camera/libvicehook.a -lgdiplus -lgdi32 -luser32 -lole32 -luuid -ldxguid -lpsapi
cp EthanolCamera.asi EthanolReplay.asi "$out/"
cd "$out"
shasum -a 256 EthanolCamera.asi EthanolReplay.asi
