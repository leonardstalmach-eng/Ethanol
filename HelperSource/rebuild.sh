#!/bin/bash
# Rebuild the first-party helpers into an empty output tree. No game or profile is needed.
set -euo pipefail
if [[ $# != 2 || -e "$2" || -L "$2" ]]; then
    echo "Usage: $0 /path/to/ViceHook.dll /path/to/new-output" >&2
    exit 2
fi
expected=46392d8109bb86ebf2135725b2ad0a5aefc13c855d362841b74a8f68cbeb6db0
[[ "$(shasum -a 256 < "$1" | awk '{print $1}')" == "$expected" ]] || {
    echo 'Use ViceHook 0.29.2 from the matching release.' >&2
    exit 1
}
prefix=x86_64-w64-mingw32
python="${PYTHON:-python3}"
"$python" -B -c 'import numpy'
for tool in clang codesign "$prefix"-{objdump,dlltool,gcc,g++}; do
    command -v "$tool" >/dev/null || { echo "Missing $tool" >&2; exit 1; }
done
mkdir "$2"
out="$(cd "$2" && pwd -P)"
native="$out/ethanol/native"
menu="$out/ethanol/menu/mods"
mkdir -p "$native" "$menu" "$out/build"
cp "$1" "$menu/ViceHook.dll"
cd "$(dirname "$0")"
cp licenses/{LICENSE-nativedb,VICEHOOK_LICENSE,VICEHOOK_NOTICE.md} "$menu/"
work="$(mktemp -d "$out/.objects.XXXXXXXX")"
trap 'rm -rf "$work"' EXIT
export TMPDIR="$work"
clang -O2 -arch x86_64 -arch arm64 -mmacosx-version-min=12.0 -dynamiclib \
    -install_name @rpath/ethanol_boost.dylib native/ethanol_boost.c -o "$native/ethanol_boost.dylib"
clang -O2 -arch x86_64 -mmacosx-version-min=13.0 -dynamiclib \
    -install_name @rpath/ethanol_sound.dylib native/ethanol_sound.c \
    -framework AudioToolbox -framework CoreAudio -framework CoreFoundation -o "$native/ethanol_sound.dylib"
clang -O2 -Wall -Wextra -Werror -fobjc-arc -arch x86_64 -mmacosx-version-min=13.0 -dynamiclib \
    -install_name @rpath/ethanol_window.dylib native/ethanol_window.m \
    -framework Foundation -o "$native/ethanol_window.dylib"
for lib in "$native"/*.dylib; do codesign --force -s - "$lib"; done
"$prefix-gcc" -O2 -Wall -Wextra -municode -Wl,--no-insert-timestamp \
    -o "$out/build/vodka_eb_launch.exe" launcher/vodka_eb_launch.c -static-libgcc
{
    echo 'LIBRARY ViceHook.dll'
    echo 'EXPORTS'
    "$prefix-objdump" -p "$menu/ViceHook.dll" | sed -n '/Ordinal\/Name Pointer/,/^$/p' | awk '/\+base\[/{print $NF}'
} > "$work/vh.def"
"$prefix-dlltool" -d "$work/vh.def" -l "$work/libvicehook.a"
"$prefix-g++" -std=c++20 -O2 -msse4.2 -mno-avx -shared -static -s -D_WIN32_WINNT=0x0A00 \
    -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_CRT_RAND_S -Wall -Wno-unused-function -Wno-class-memaccess \
    -Wl,--no-insert-timestamp,--image-base,0x361d00000 -o "$menu/EthanolMenu.asi" menu/EthanolMenu.cpp "$work/libvicehook.a" -lws2_32 -luser32
"$python" -B emotes/export.py "$menu/emotes.bin"
echo "Helper build complete in $out"
