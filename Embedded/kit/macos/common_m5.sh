# Runtime layout for the standalone build only. No path into a developer's kit.
die() { printf '[Ethanol] ERROR: %s\n' "$*" >&2; exit 1; }
info() { printf '[Ethanol] %s\n' "$*"; }
warn() { printf '[Ethanol] %s\n' "$*" >&2; }
mac_abspath() { printf '%s\n' "$1"; }
mac_to_wine_path() { printf 'Z:%s\n' "$(printf '%s' "$1" | tr '/' '\\')"; }
to_lower() { printf '%s' "$1" | tr '[:upper:]' '[:lower:]'; }
m5_layout() {
    VODKA_BIN="$LAYER_DIR/ethanol/runtime"
    SHADERS_DIR="$VODKA_BIN/shader-replace"
    MODS_AVAIL="$LAYER_DIR/ethanol/menu/mods"
    FSR_DIR="$VODKA_BIN/fsr"
    STATE_ROOT="${GTA6_M5_STATE:?Open Ethanol to finish setup.}"
    DATA_DIR="${LARP_MAC_DATA:-$STATE_ROOT/data}"
    CACHE_DIR="${LARP_MAC_CACHE:-$STATE_ROOT/cache}"
    LOG_DIR="${GTA6_M5_LOGS:?Missing log location}"
    [ -f "$VODKA_BIN/vodka.exe" ] && [ -d "$SHADERS_DIR" ] || die 'Reinstall Ethanol to restore the graphics engine.'
}
check_apple_silicon() {
    [ "$(uname -m)" = arm64 ] || die 'Ethanol needs an Apple silicon Mac.'
    /usr/bin/arch -x86_64 /usr/bin/true || die 'Install Rosetta in Ethanol Setup first.'
}
check_compiler_dll() {
    local dll="$WINEPREFIX/drive_c/windows/system32/d3dcompiler_47.dll"
    [ -f "$dll" ] && [ "$(shasum -a 256 "$dll"|awk '{print $1}')" = 3e56c1a0867aa04cbca948b3664fcac5d51275865cd044a45a3fd6ce636ee914 ]
}
