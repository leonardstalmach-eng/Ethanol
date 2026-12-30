#!/usr/bin/env bash
# Drop-in flag-compatible launcher for GTA VI (VODKA 0.7.5 / 0.8.1) on Apple Silicon M5
# using free Wine 11 + D3DMetal 3.0 + our D3D12 Enhanced-Barriers & Rosetta vpmaskmov shim.
# Strictly read-only on ~/Games/GTA6/App/ and ~/Games/GTA6/macos-m5-kit/.
#
# The one place that knows how to start the game; Ethanol.app only passes options. In order:
#   options -> which vodka.exe (--ethanol, --vodka) -> which Wine -> environment (D3DM_* Apple's layer, LARP_* vodka,
#   GTA6_* our shim, ETHANOL_* our helpers) -> MetalFX / FSR -> frame generation -> mods and menu -> command line
#   -> --print-env stops here -> watchdog -> game.
# The app uses: --native-lit --ethanol --windowed|--borderless --res WxH --scale N [--metalfx] | --no-fsr, --fg, --menu | --mods,
# or --safe-profile alone. Try a change with: run_with_eb_shim.sh OPTIONS --print-env (starts nothing).
# Never add a D3DM_* variable or change its value lightly: some are part of the shader cache's version, and a new value
# throws away 2.5 GB of compiled shaders. Never edit this file in place while the game runs (bash reads it as it goes):
# write a new file and rename it over this one.
set -euo pipefail

# Integrated test always runs the engine in this exact bundle.
LAYER_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
KIT_ROOT="$LAYER_DIR/kit"
source "$KIT_ROOT/macos/common_m5.sh"

MODE="play"
PRESET="safe"
USE_DXR=0
USE_LIT_EMPTY_TLAS=0
USE_FSR=0
USE_METALFX=0
USE_FG=0
USE_MODS=0
USE_MENU=0
ONLINE_VIMP=0
ONLINE_FASTER=0
SAFE_PROFILE=0
GTA6_M5_RUNNER="free"
USE_MTL4=0
USE_SUN_PACK=0
USE_PERF=0
USE_MTL_HUD=1
DISPLAY_MODE_CLI=""
RES_OVERRIDE=""
FPS_CAP="60"
VODKA_SPEC=""
USE_ENGINE_ONLY=0
USE_SMOOTH=0
USE_M5_OPT=0
PRINT_ENV=0
GAME_INPUT=""
EXTRA_ARGS=()
USE_ETHANOL=0

while [ $# -gt 0 ]; do
    case "$1" in
        --dry-run) MODE="dry-run" ;;
        --prepare) MODE="prepare" ;;
        --config) MODE="config" ;;
        --safe) PRESET="safe" ;;
        --14inch) PRESET="14inch"; USE_FSR=1 ;;
        --perf|--60fps) PRESET="14inch"; USE_PERF=1; USE_FSR=1; USE_FG=1 ;;
        --max-fps) PRESET="maxfps"; USE_PERF=1; USE_FSR=1; USE_FG=1; USE_DXR=0 ;;
        --dxr) USE_DXR=1 ;;
        --no-dxr) USE_DXR=0; USE_LIT_EMPTY_TLAS=0 ;;
        --lit) USE_DXR=1; USE_LIT_EMPTY_TLAS=1 ;;
        --native-lit) PRESET="native_lit"; USE_DXR=1; USE_LIT_EMPTY_TLAS=1; USE_FSR=1; USE_FG=0; USE_SMOOTH=1; USE_M5_OPT=1; USE_MTL_HUD=0; USE_SUN_PACK=1; RES_OVERRIDE="1280x720" ;;
        --native-max) PRESET="native_max"; USE_DXR=0; USE_LIT_EMPTY_TLAS=0; USE_FSR=1; USE_FG=0; USE_SMOOTH=1; USE_M5_OPT=1; USE_MTL_HUD=0; USE_SUN_PACK=1; RES_OVERRIDE="1280x720" ;;
        --fsr) USE_FSR=1 ;;
        --no-fsr) USE_FSR=0; USE_METALFX=0; USE_FG=0 ;;
        # Apple's upscaler in place of FSR (Ethanol only). --scale counts for both.
        --metalfx) USE_METALFX=1; USE_FSR=1 ;;
        --scale) shift; [ $# -gt 0 ] || die "--scale needs a number such as 0.67"; export LARP_UPSCALER_SCALE="$1" ;;
        # The fallback: --native-lit as it ran before Ethanol, with everything optional off and the game's own densities.
        --safe-profile) SAFE_PROFILE=1; USE_METALFX=0; VODKA_SPEC="0.8.1"; PRESET="native_lit"; USE_ETHANOL=0; USE_DXR=1; USE_LIT_EMPTY_TLAS=1; USE_FSR=1; USE_FG=0; USE_MODS=0; USE_MENU=0; USE_SMOOTH=1; USE_M5_OPT=1; USE_MTL_HUD=0; USE_SUN_PACK=1; RES_OVERRIDE="1280x720"; DISPLAY_MODE_CLI="windowed" ;;
        --fg) USE_FG=1; USE_FSR=1 ;;
        --no-fg) USE_FG=0 ;;
        --mods) USE_MODS=1 ;;
        --online-vimp) ONLINE_VIMP=1 ;;
        --online-faster) ONLINE_FASTER=1 ;;
        --menu) USE_MODS=1; USE_MENU=1 ;;
        --free) : ;;
        --mtl4) USE_MTL4=1 ;;
        --no-mtl4) USE_MTL4=0 ;;
        --sun-pack) USE_SUN_PACK=1 ;;
        --no-sun-pack) USE_SUN_PACK=0 ;;
        --no-hud) USE_MTL_HUD=0 ;;
        --windowed) DISPLAY_MODE_CLI="windowed" ;;
        --borderless) DISPLAY_MODE_CLI="borderless" ;;
        --fullscreen) DISPLAY_MODE_CLI="fullscreen" ;;
        --res) shift; [ $# -gt 0 ] || die "--res needs WxH"; RES_OVERRIDE="$1" ;;
        --fps) shift; FPS_CAP="${1:-60}" ;;
        --vodka) shift; [ $# -gt 0 ] || die "--vodka needs 0.7.5, 0.8.1, 0.9.0-rc.4, or a path"; VODKA_SPEC="$1" ;;
        --ethanol) USE_ETHANOL=1 ;;
        --engine-only) USE_ENGINE_ONLY=1 ;;
        --smooth) USE_SMOOTH=1 ;;
        --m5-opt) USE_M5_OPT=1 ;;
        --runner) shift; [ "$1" = "free" ] || die "Only --runner free is available." ;;
        --print-env) PRINT_ENV=1 ;;
        --) shift; while [ $# -gt 0 ]; do EXTRA_ARGS+=("$1"); shift; done; break ;;
        -*) die "Unknown option: $1" ;;
        *) [ -z "$GAME_INPUT" ] || die "Pass only one game path."; GAME_INPUT="$1" ;;
    esac
    shift
done

m5_layout
check_apple_silicon
if [ "$ONLINE_FASTER" -eq 1 ]; then
    [ "$ONLINE_VIMP$USE_MENU$USE_MODS$USE_ENGINE_ONLY$USE_M5_OPT$SAFE_PROFILE$USE_FG" = 0000000 ] || die 'FasterMP cannot share another session.'
    unset GTA6_EXTRA_DLL ETHANOL_MENU LARP_MODS_DIR
    ONLINE_SESSION="${ETHANOL_ONLINE_SESSION:-}"
    [[ "$ONLINE_SESSION" =~ ^[0-9A-Fa-f-]{36}$ ]] || die 'Missing FasterMP session.'
    ONLINE_DIR="$HOME/Library/Application Support/Ethanol Integrated/FasterMP/Sessions/$ONLINE_SESSION/mods"
    [ ! -L "$ONLINE_DIR" ] && [ -f "$ONLINE_DIR/sixm.dll" ] && [ -f "$ONLINE_DIR/sixm_host.dll" ] || die 'Missing FasterMP files.'
    shopt -s dotglob
    for plugin in "$ONLINE_DIR"/*; do
        case "$plugin" in
            "$ONLINE_DIR/sixm.dll"|"$ONLINE_DIR/sixm_host.dll") [ ! -L "$plugin" ] || die 'Linked plugin.' ;;
            *) die 'Unexpected plugin in FasterMP session.' ;;
        esac
    done
    shopt -u dotglob
    export FASTERMP_NO_ANALYTICS=1
elif [ "$ONLINE_VIMP" -eq 1 ]; then
    [ "$USE_MENU$USE_MODS$USE_ENGINE_ONLY$USE_M5_OPT$SAFE_PROFILE" = 00000 ] ||
        die "Single-player mods and profiles cannot be used online."
    unset GTA6_EXTRA_DLL ETHANOL_MENU LARP_MODS_DIR
    ONLINE_SESSION="${ETHANOL_ONLINE_SESSION:-}"
    [[ "$ONLINE_SESSION" =~ ^[0-9A-Fa-f-]{36}$ ]] || die "Missing VI:MP session."
    ONLINE_DIR="$HOME/Library/Application Support/Ethanol Integrated/VI-MP/Sessions/$ONLINE_SESSION/mods"
    [ -n "${VIMP_SERVER:-}" ] && [ -n "${VIMP_NAME:-}" ] && [ ! -L "$ONLINE_DIR" ] &&
        [ -f "$ONLINE_DIR/vimp.asi" ] && [ -f "$ONLINE_DIR/ViceHook.dll" ] ||
        die "The VI:MP session is incomplete."
    # Fail closed if anything except the verified client was added before launch.
    for plugin in "$ONLINE_DIR"/*.[aA][sS][iI] "$ONLINE_DIR"/*.[dD][lL][lL]; do
        case "$plugin" in
            "$ONLINE_DIR/vimp.asi"|"$ONLINE_DIR/ViceHook.dll") [ ! -L "$plugin" ] || die "Linked online plugin." ;;
            *) die "Extra plugins are disabled online." ;;
        esac
    done
fi

[ "$USE_ETHANOL" = 1 ] && [ -z "$VODKA_SPEC" ] && [ "$SAFE_PROFILE$USE_ENGINE_ONLY$USE_M5_OPT" = 000 ] || die 'Use the built-in engine.'
[ ! -e "$VODKA_BIN/mods" ] && [ ! -L "$VODKA_BIN/mods" ] || die 'The built-in engine contains unexpected mods.'
FREE_WINE_DIR="${GTA6_FREE_WINE_DIR:-$STATE_ROOT/free-wine}"
FREE_PREFIX="${GTA6_FREE_PREFIX:-$STATE_ROOT/free-prefix}"
RUNNER_KIND="free-wine"
RUNNER_BIN=""
if [ -n "${GTA6_FREE_WINE_BIN:-}" ] && [ -x "${GTA6_FREE_WINE_BIN}" ]; then
    RUNNER_BIN="$GTA6_FREE_WINE_BIN"
else
    for cand in \
        "$FREE_WINE_DIR/bin/wine" \
        "$FREE_WINE_DIR/bin/wine64" \
        "$FREE_WINE_DIR/wswine.bundle/bin/wine" \
        "$FREE_WINE_DIR/wswine.bundle/bin/wine64" \
        "/Applications/Wine Stable.app/Contents/Resources/wine/bin/wine"; do
        if [ -x "$cand" ]; then
            RUNNER_BIN="$cand"
            break
        fi
    done
    if [ -z "$RUNNER_BIN" ] && [ -d "$FREE_WINE_DIR" ]; then
        RUNNER_BIN="$(find "$FREE_WINE_DIR" -maxdepth 4 \( -name wine -o -name wine64 \) -type f -perm +111 2>/dev/null | head -n 1 || true)"
    fi
fi
if [ -z "$RUNNER_BIN" ] && [ "$PRINT_ENV" -eq 1 ]; then
    RUNNER_BIN="$FREE_WINE_DIR/bin/wine"
fi
[ -n "$RUNNER_BIN" ] || die "Free open-source Wine not found in $FREE_WINE_DIR. Run: bash \"$LAYER_DIR/setup_free_runtime.sh\""
export WINEPREFIX="$FREE_PREFIX"
export WINEARCH=win64
export WINEDLLOVERRIDES="${WINEDLLOVERRIDES:-d3dcompiler_47=n}"
export SikarugirAppWine11=1
check_compiler_dll || die "Missing verified d3dcompiler_47.dll"

LAUNCH_EXE="$LAYER_DIR/build/vodka_eb_launch.exe"
SHIM_DLL="$LAYER_DIR/build/d3d12_eb_shim.dll"
[ -f "$LAUNCH_EXE" ] && [ -f "$SHIM_DLL" ] || die "Build shim first: bash $LAYER_DIR/build_shim.sh"

GAME_EXE=""
GAME_DIR=""
if [ "$MODE" != "config" ]; then
    GAME_INPUT="${GAME_INPUT:-$HOME/Games/GTA6/App}"
    if [ -d "$GAME_INPUT" ] && [ -f "$GAME_INPUT/game_scarlett_master.exe" ]; then
        GAME_INPUT="$GAME_INPUT/game_scarlett_master.exe"
    fi
    [ -f "$GAME_INPUT" ] || die "game_scarlett_master.exe not found at: $GAME_INPUT"
    GAME_EXE="$(mac_abspath "$GAME_INPUT")"
    GAME_DIR="${ETHANOL_GAME_DIR:-$(dirname -- "$GAME_EXE")}"
    [ -d "$GAME_DIR" ] || die "Reconnect the game folder in Setup."
fi

mkdir -p "$DATA_DIR" "$CACHE_DIR" "$LOG_DIR"
STAMP="$(date +%Y%m%d_%H%M%S)"
RUN_LOG="$LOG_DIR/run_${STAMP}.log"
VODKA_LOG="$LOG_DIR/vodka_${STAMP}.log"
SHIM_LOG="$LOG_DIR/eb_shim_${STAMP}.log"

export ROSETTA_ADVERTISE_AVX=1
# Auto-detect sync support for free Wine 11.0 (Sikarugir MSync/ESync vs vanilla wineserver)
FREE_WINE_LIB_DIR="$(cd -- "$(dirname -- "$RUNNER_BIN")/.." 2>/dev/null && pwd -P || true)"
if [ -n "${WINEMSYNC:-}" ] || [ -n "${WINEESYNC:-}" ]; then
    export WINEMSYNC="${WINEMSYNC:-0}"
    export WINEESYNC="${WINEESYNC:-0}"
# NOTE: grep the binary directly — `strings | grep -q` under `set -o pipefail` returns 141
# (SIGPIPE on strings) and silently disabled MSync on every earlier --free run.
elif [ -n "$FREE_WINE_LIB_DIR" ] && [ -x "$FREE_WINE_LIB_DIR/bin/wineserver" ] && grep -a -q "WINEMSYNC" "$FREE_WINE_LIB_DIR/bin/wineserver" 2>/dev/null; then
    export WINEMSYNC=1
    export WINEESYNC=0
elif [ -n "$FREE_WINE_LIB_DIR" ] && [ -x "$FREE_WINE_LIB_DIR/bin/wineserver" ] && grep -a -q "WINEESYNC" "$FREE_WINE_LIB_DIR/bin/wineserver" 2>/dev/null; then
    export WINEMSYNC=0
    export WINEESYNC=1
else
    unset WINEMSYNC WINEESYNC 2>/dev/null || true
fi
export MTL_HUD_ENABLED="${MTL_HUD_ENABLED:-$USE_MTL_HUD}"
export D3DM_ENABLE_METALFX="${D3DM_ENABLE_METALFX:-1}"
export D3DM_SUPPORT_DXR="${D3DM_SUPPORT_DXR:-$USE_DXR}"
export D3DM_SUPPORT_RGB32_TYPED_BUFFERS="${D3DM_SUPPORT_RGB32_TYPED_BUFFERS:-1}"
if [ "$USE_MTL4" -eq 1 ]; then
    export D3DM_MTL4="${D3DM_MTL4:-1}"
fi
if [ "$USE_SUN_PACK" -eq 1 ]; then
    export LARP_SUN_TILE_PACK="${LARP_SUN_TILE_PACK:-1}"
fi
export D3DM_ALLOW_HOOKING="${D3DM_ALLOW_HOOKING:-1}"
export D3DM_ENABLE_ASYNC_COMMIT="${D3DM_ENABLE_ASYNC_COMMIT:-0}"
export D3DM_BOUNDS_CHECK="${D3DM_BOUNDS_CHECK:-0}"
export D3DM_SAMPLE_NAN_TO_ZERO="${D3DM_SAMPLE_NAN_TO_ZERO:-1}"
export D3DM_RETAIN_REFERENCES="${D3DM_RETAIN_REFERENCES:-0}"
export D3DM_WAIT_ON_RESET="${D3DM_WAIT_ON_RESET:-0}"
if [ "$USE_LIT_EMPTY_TLAS" -eq 1 ]; then
    # Exposes DXR 1.1 but traces against an empty TLAS (no BVH builds), so every
    # shadow ray misses and the local-light visibility pass writes "lit".
    export LARP_RT="${LARP_RT:-off}"
fi
if [ "$USE_DXR" -eq 1 ] || [ "$D3DM_SUPPORT_DXR" = "1" ]; then
    export LARP_BVH_FENCES="${LARP_BVH_FENCES:-1}"
    if [ "${LARP_RT:-}" = "off" ]; then
        # With LARP_RT=off no TLAS is ever recorded as built, so the unbuilt guard would
        # drop CS_TraceShadowRays_Checkerboard (559d9f0184e15fe3) and 12 other ray-query
        # passes on every frame, leaving their visibility unwritten (black near lights).
        # 0 binds the empty TLAS instead. Must be explicit: the AMD vendor id defaults to 1.
        export LARP_DROP_UNBUILT_RT="${LARP_DROP_UNBUILT_RT:-0}"
    else
        # Real ray tracing: skip dispatches only until the first TLAS build is recorded.
        export LARP_DROP_UNBUILT_RT="${LARP_DROP_UNBUILT_RT:-1}"
    fi
fi
export GTA6_EB_SHIM_LOG="$(mac_to_wine_path "$SHIM_LOG")"
export GTA6_GPU_STALL_ABORT_S="${GTA6_GPU_STALL_ABORT_S:-10}"
HOST_WATCHDOG_ENABLED="${GTA6_HOST_WATCHDOG:-1}"
HOST_WATCHDOG_S="${GTA6_HOST_WATCHDOG_S:-14}"

if [ "$USE_ENGINE_ONLY" -eq 1 ]; then
    EO_DLL="$HOME/Games/GTA6/scarlett-workbench/engine_only/rage9_engine_only.dll"
    [ -f "$EO_DLL" ] || die "Missing $EO_DLL — run build_engine_only.sh first."
    EO_LOG="$LOG_DIR/rage9_engine_only_${STAMP}.log"
    export GTA6_EXTRA_DLL="$(mac_to_wine_path "$EO_DLL")"
    export GTA6_ENGINE_ONLY=1
    export GTA6_SKIP_TO_IIS="${GTA6_SKIP_TO_IIS:-1}"
    export GTA6_ENGINE_ONLY_LOG="$(mac_to_wine_path "$EO_LOG")"
fi
if [ "$USE_M5_OPT" -eq 1 ]; then
    M5_OPT_ASI="$HOME/Games/GTA6/mods-workspace/rage9-m5-optimizer/vodka/mods/rage9_m5_optimizer.asi"
    [ -f "$M5_OPT_ASI" ] || die "Missing $M5_OPT_ASI — build with rage9-sdk/build_asi.sh first."
    M5_OPT_LOG="$LOG_DIR/rage9_m5_optimizer_${STAMP}.log"
    export GTA6_EXTRA_DLL="$(mac_to_wine_path "$M5_OPT_ASI")"
    export GTA6_M5_OPT_LOG="$(mac_to_wine_path "$M5_OPT_LOG")"
fi
if [ "$USE_SMOOTH" -eq 1 ]; then
    # Verified VODKA v0.8.1 Apple M5 Smooth v3 flags (NO BARRIER_MERGE, NO SEND_AS_PREPARED!)
    # Keeps BG_ECORES=1 & WORKERS=4 to protect main thread; disables unsupported EnqueueMakeResident.
    export LARP_COPY_SLAB_REUSE="${LARP_COPY_SLAB_REUSE:-1}"
    export LARP_COPY_SLAB_BINS="${LARP_COPY_SLAB_BINS:-1}"
    export LARP_COPY_SLAB_BUDGET="${LARP_COPY_SLAB_BUDGET:-1}"
    export LARP_DSP_SIMD3="${LARP_DSP_SIMD3:-1}"
    export LARP_EARLY_DEPTH_RECOVER="${LARP_EARLY_DEPTH_RECOVER:-1}"
    export LARP_RT_COMPACT_PREBUILT="${LARP_RT_COMPACT_PREBUILT:-1}"
    export LARP_RT_SLAB_HEAPS="${LARP_RT_SLAB_HEAPS:-1}"
    export LARP_RT_TRANSIENT_POOL="${LARP_RT_TRANSIENT_POOL:-1}"
    export LARP_TEXHEAP_FAST_SEARCH="${LARP_TEXHEAP_FAST_SEARCH:-1}"
    export LARP_TEXTURE_ALLOC_INFO_CACHE="${LARP_TEXTURE_ALLOC_INFO_CACHE:-1}"
    export LARP_CBV_SCRATCH_REUSE="${LARP_CBV_SCRATCH_REUSE:-1}"
    export LARP_UPLOAD_ARENA_AHEAD="${LARP_UPLOAD_ARENA_AHEAD:-1}"
    export LARP_UPLOAD_HEAP_RETAIN="${LARP_UPLOAD_HEAP_RETAIN:-1}"
    export LARP_XMA_SIMD="${LARP_XMA_SIMD:-1}"
    export LARP_SHADOW_SLABS="${LARP_SHADOW_SLABS:-1}"
    export LARP_SHADOW_CS_RELIEF="${LARP_SHADOW_CS_RELIEF:-1}"
    export LARP_LPT_DYNAMIC_POP="${LARP_LPT_DYNAMIC_POP:-1}"
    export LARP_RT_PHASE_BOOST="${LARP_RT_PHASE_BOOST:-1}"
    export LARP_COPY_SIMPLE_FAST_WRITE="${LARP_COPY_SIMPLE_FAST_WRITE:-1}"
    export LARP_ASYNC_RESIDENT="${LARP_ASYNC_RESIDENT:-0}"
    export LARP_ASYNC_CLOSE="${LARP_ASYNC_CLOSE:-1}"
    export LARP_SUBRENDER_BOOST_PRIORITY="${LARP_SUBRENDER_BOOST_PRIORITY:-1}"
    export LARP_SHARPEN_RCAS_TILE="${LARP_SHARPEN_RCAS_TILE:-1}"
    export LARP_PIXEL_WAVE_SKIP="${LARP_PIXEL_WAVE_SKIP:-1}"
    export LARP_BG_ECORES="${LARP_BG_ECORES:-1}"
    export LARP_IN_WORLD_PIPELINE_WORKERS="${LARP_IN_WORLD_PIPELINE_WORKERS:-4}"
    export LARP_PRELOAD_THREADS="${LARP_PRELOAD_THREADS:-4}"
    export GTA6_NARROW_COPY_ALIAS="${GTA6_NARROW_COPY_ALIAS:-1}"
    export LARP_BARRIER_MERGE=0
    export LARP_SEND_AS_PREPARED=0
fi
export LARP_DATA_DIR="$(mac_to_wine_path "$DATA_DIR")"
export LARP_CACHE_DIR="$(mac_to_wine_path "$CACHE_DIR")"
export LARP_SHADER_REPLACE="$(mac_to_wine_path "${ETHANOL_SHADERS:-$SHADERS_DIR}")"
export LARP_LOG_FILE="$(mac_to_wine_path "$VODKA_LOG")"

if [ -n "$DISPLAY_MODE_CLI" ]; then
    export LARP_DISPLAY_MODE="$DISPLAY_MODE_CLI"
else
    export LARP_DISPLAY_MODE="${LARP_DISPLAY_MODE:-windowed}"
fi
if [ -n "$RES_OVERRIDE" ]; then
    export LARP_RESOLUTION="$RES_OVERRIDE"
elif [ "$PRESET" = "14inch" ]; then
    export LARP_RESOLUTION="${LARP_RESOLUTION:-1920x1080}"
elif [ "$PRESET" = "maxfps" ]; then
    export LARP_RESOLUTION="${LARP_RESOLUTION:-1920x1080}"
else
    export LARP_RESOLUTION="${LARP_RESOLUTION:-1280x720}"
fi
export LARP_FRAME_RATE="${LARP_FRAME_RATE:-$FPS_CAP}"
export LARP_VSYNC="${LARP_VSYNC:-0}"
export LARP_AMD_GLASS_PREPASS="${LARP_AMD_GLASS_PREPASS:-0}"
export LARP_PLAIN_INTS="${LARP_PLAIN_INTS:-1}"
export LARP_IN_WORLD_PIPELINE_WORKERS="${LARP_IN_WORLD_PIPELINE_WORKERS:-4}"
export LARP_BG_ECORES="${LARP_BG_ECORES:-1}"
export LARP_HOST_RAM_FLOOR_MB="${LARP_HOST_RAM_FLOOR_MB:-6144}"
export LARP_KEEP_MIN_FREE_MB="${LARP_KEEP_MIN_FREE_MB:-4096}"
export LARP_CARD_HEAP_MB="${LARP_CARD_HEAP_MB:-64}"
export LARP_DSTORAGE_CACHE_GB="${LARP_DSTORAGE_CACHE_GB:-2}"
export LARP_LOOP_SHAPE="${LARP_LOOP_SHAPE:-1}"
export LARP_SHADER_LOOP_LIMIT="${LARP_SHADER_LOOP_LIMIT:-4096}"
export LARP_LAZY_PIPELINES="${LARP_LAZY_PIPELINES:-1}"
export LARP_ONE_QUEUE="${LARP_ONE_QUEUE:-1}"
export LARP_ASYNC_COMPUTE="${LARP_ASYNC_COMPUTE:-0}"
export LARP_SEND_AS_PREPARED="${LARP_SEND_AS_PREPARED:-0}"
if [ "$USE_PERF" -eq 1 ]; then
    if [ "$PRESET" = "maxfps" ]; then
        export LARP_UPSCALER_SCALE="${LARP_UPSCALER_SCALE:-0.50}"
        export LARP_SHARPENING="${LARP_SHARPENING:-0.6}"
    else
        export LARP_UPSCALER_SCALE="${LARP_UPSCALER_SCALE:-0.58}"
        export LARP_SHARPENING="${LARP_SHARPENING:-0.5}"
    fi
    export GTA6_NARROW_COPY_ALIAS="${GTA6_NARROW_COPY_ALIAS:-1}"
fi
export LARP_WINE_NO_SPARSE="${LARP_WINE_NO_SPARSE:-1}"
export LARP_CARD_WAIT_BOUND_S="${LARP_CARD_WAIT_BOUND_S:-15}"
# Keep play and measure.sh on the same path. The driver trimmer walks Wine's
# address space looking for NVIDIA cache mappings that this Mac never has.
if [ "$USE_ETHANOL" -eq 1 ]; then
    export LARP_PERF_OVERLAY="${LARP_PERF_OVERLAY:-0}"
    export LARP_DRIVER_CACHE_TRIM="${LARP_DRIVER_CACHE_TRIM:-0}"
    export GTA6_SHIM_STATS="${GTA6_SHIM_STATS:-0}"
else
    export LARP_PERF_OVERLAY="${LARP_PERF_OVERLAY:-1}"
fi
# Only the native client supplies a replacement. Preserve CLI status output,
# startup holds, worker scheduling and the renderer's separate memory warnings.
if [ "${ETHANOL_SHADER_PANEL:-0}" = 1 ] && [ "$MODE" = play ]; then
    export LARP_HIDE_PIPELINE_BANNER=1
fi
export LARP_DISABLE_ECOQOS=0

# Stage the two local MetalFX pieces from the player's verified GPTK 3 runtime.
# Do not modify the signed application or accept a bridge location from a previous launch.
unset ETHANOL_METALFX_BRIDGE
if [ "$USE_METALFX" -eq 1 ]; then
    MFX_DLL="$FREE_WINE_LIB_DIR/lib/wine/x86_64-windows/nvngx-on-metalfx.dll"
    MFX_LIB="$FREE_WINE_LIB_DIR/lib/external/libd3dshared.dylib"
    MFX_DIR="$STATE_ROOT/metalfx"
    if [ "$USE_ETHANOL" -eq 1 ] && [ -f "$MFX_LIB" ] && [ -f "$MFX_DLL" ] &&
       [ "$(shasum -a 256 < "$MFX_DLL" | awk '{print $1}')" = d7c0df74d9bb4de5e2a3cc357b2309148fd3fdc824fe7941e4d789dbd072ff99 ] &&
       mkdir -p "$MFX_DIR/x86_64-windows" "$MFX_DIR/x86_64-unix" &&
       bridge="$(mktemp "$MFX_DIR/x86_64-windows/.bridge.XXXXXXXX")" &&
       cp "$MFX_DLL" "$bridge" && mv -f "$bridge" "$MFX_DIR/x86_64-windows/nvngx.dll" &&
       ln -sfn "$MFX_LIB" "$MFX_DIR/x86_64-unix/nvngx.so" &&
       cmp -s "$MFX_DLL" "$MFX_DIR/x86_64-windows/nvngx.dll"; then
        export ETHANOL_METALFX_BRIDGE="$(mac_to_wine_path "$MFX_DIR/x86_64-windows/nvngx.dll")"
        export WINEDLLPATH="$MFX_DIR${WINEDLLPATH:+:$WINEDLLPATH}"
        export LARP_UPSCALER="${LARP_UPSCALER:-dlss}"
    else
        info "MetalFX needs a verified GPTK 3 installation. Using FSR."
    fi
fi
if [ "$USE_FSR" -eq 1 ] && [ -f "$FSR_DIR/amd_fidelityfx_loader_dx12.dll" ]; then
    export LARP_UPSCALER="${LARP_UPSCALER:-fsr}"
    export LARP_UPSCALER_SCALE="${LARP_UPSCALER_SCALE:-0.67}"
    export LARP_FSR_PATH="${LARP_FSR_PATH:-$(mac_to_wine_path "$FSR_DIR")}"
else
    export LARP_UPSCALER="${LARP_UPSCALER:-off}"
fi

if [ "$PRESET" = "native_lit" ] || [ "$PRESET" = "native_max" ]; then
    # Verified M5 native (no-FG) preset: leave VODKA worker counts at default (beats 4 and 8),
    # never enable CROWD/TRAFFIC inline hooks, never enable FG.
    unset LARP_FRAME_GENERATOR LARP_FRAME_GENERATION LARP_CROWD_DENSITY LARP_TRAFFIC_DENSITY 2>/dev/null || true
    unset LARP_SUBRENDER_WORKERS LARP_THIN_THREADS 2>/dev/null || true
    if [ "$SAFE_PROFILE" -eq 1 ]; then export LARP_CROWD_DENSITY=default LARP_TRAFFIC_DENSITY=default; fi
    export LARP_UPSCALER_SCALE="${LARP_UPSCALER_SCALE:-0.67}"
    export LARP_SHARPENING="${LARP_SHARPENING:-0.6}"
    export LARP_DRAW_SCALE="${LARP_DRAW_SCALE:-40%}"
    export LARP_LIGHTING_SPLIT="${LARP_LIGHTING_SPLIT:-1}"
    export LARP_LIGHTING_BOOST="${LARP_LIGHTING_BOOST:-1}"
    export LARP_SUBMIT_AHEAD="${LARP_SUBMIT_AHEAD:-1}"
    export LARP_COALESCE_SENDS="${LARP_COALESCE_SENDS:-1}"
fi
if [ "$USE_FG" -eq 1 ] && [ -f "$FSR_DIR/amd_fidelityfx_framegeneration_dx12.dll" ] && [ "${LARP_UPSCALER:-off}" != "off" ]; then
    export LARP_FRAME_GENERATOR="${LARP_FRAME_GENERATOR:-fsr}"
    export LARP_FRAME_GENERATION="${LARP_FRAME_GENERATION:-2x}"
fi
# vodka holds finished frames back to space them evenly. Here that only costs frames. With frame generation on it never holds any.
if [ "$USE_ETHANOL" -eq 1 ] && [ -z "${LARP_FRAME_GENERATOR:-}" ]; then
    export LARP_FRAME_PACING="${LARP_FRAME_PACING:-0}"
    # Measured on the M5, 720p MetalFX. Keep the queue bounded for this path.
    # An explicit zero restores the unbounded queue.
    if [ "$LARP_RESOLUTION" = 1280x720 ] && [ "$LARP_UPSCALER" = dlss ] && [ "${LARP_UPSCALER_SCALE:-}" = 0.67 ]; then
        export LARP_PRESENT_MAX_INFLIGHT="${LARP_PRESENT_MAX_INFLIGHT:-2}"
    fi
fi

if [ "$ONLINE_FASTER" -eq 1 ]; then
    export LARP_NO_MODS=0
    export LARP_MODS_DIR="$(mac_to_wine_path "$ONLINE_DIR")"
    export LARP_MODS="$LARP_MODS_DIR"
    export VICEHOOK_ALWAYS_SHOW=0
elif [ "$ONLINE_VIMP" -eq 1 ]; then
    # The loader is required by VI:MP itself. Never consult a single-player directory here.
    export LARP_NO_MODS=0
    export LARP_MODS_DIR="$(mac_to_wine_path "$ONLINE_DIR")"
    export VICEHOOK_ALWAYS_SHOW=0
elif [ "$USE_MODS" -eq 1 ]; then
    export LARP_NO_MODS=0
    MODS_SRC="$MODS_AVAIL"
    if [ -f "$STATE_ROOT/mods/FunnyMenuV6.asi" ]; then
        MODS_SRC="$STATE_ROOT/mods"
    fi
    export VICEHOOK_ALWAYS_SHOW=1
    # Ethanol's own menu: Ethanol.app draws it, so ViceHook's overlay stays hidden.
    if [ "$USE_MENU" -eq 1 ]; then
        MODS_SRC="${ETHANOL_MENU:-$LAYER_DIR/ethanol/menu/mods}"
        [ -f "$MODS_SRC/EthanolMenu.asi" ] || die "The menu is missing. Build it: bash ethanol/menu/source/build.sh"
        export VICEHOOK_ALWAYS_SHOW=0
    fi
    export LARP_MODS_DIR="${LARP_MODS_DIR:-$(mac_to_wine_path "$MODS_SRC")}"
else
    export LARP_NO_MODS=1
fi

LAUNCH_WIN="$(mac_to_wine_path "$LAUNCH_EXE")"
VODKA_WIN="$(mac_to_wine_path "$VODKA_BIN/vodka.exe")"
if [ "$ONLINE_VIMP$ONLINE_FASTER" = 00 ] && [ -n "${ETHANOL_STORY_HOLD:-}" ]; then
    export ETHANOL_RESUME_EVENT="$(mac_to_wine_path "$ETHANOL_STORY_HOLD.wake")"
else
    unset ETHANOL_STORY_HOLD ETHANOL_RESUME_EVENT
fi
VODKA_ARGS=()
case "$MODE" in
    config) VODKA_ARGS=("config") ;;
    prepare)
        export LARP_GAME_DIR="$(mac_to_wine_path "$GAME_DIR")"
        VODKA_ARGS=("prepare-shaders" "$LARP_GAME_DIR" "--prepare-mode" "fast")
        ;;
    dry-run)
        export LARP_GAME_DIR="$(mac_to_wine_path "$GAME_DIR")"
        VODKA_ARGS=("run" "$(mac_to_wine_path "$GAME_EXE")" "--console" "series-s")
        ;;
    play)
        export LARP_GAME_DIR="$(mac_to_wine_path "$GAME_DIR")"
        CARD_BUDGET_MB="${GTA6_CARD_BUDGET_MB:-14336}"
        STREAM_BUDGET_MB="${GTA6_STREAM_BUDGET_MB:-2800}"
        VODKA_ARGS=("run" "$(mac_to_wine_path "$GAME_EXE")" "--execute" "--console" "series-s" "--card-budget" "$CARD_BUDGET_MB" "--stream-budget" "$STREAM_BUDGET_MB")
        ;;
esac
if [ "${#EXTRA_ARGS[@]}" -gt 0 ]; then
    for a in "${EXTRA_ARGS[@]}"; do VODKA_ARGS+=("$a"); done
fi

CMD=("$RUNNER_BIN" "$LAUNCH_WIN" "$VODKA_WIN")
for a in "${VODKA_ARGS[@]}"; do CMD+=("$a"); done

# Ethanol: macOS runs wineserver and Rosetta's fault-delivery thread below every game thread, so each
# Wine server call and page fault waits for a free core. This helper raises both (ETHANOL_BOOST=0: off).
INSERT_DYLIBS=""
ETHANOL_DYLIB="${ETHANOL_DYLIB:-$LAYER_DIR/ethanol/native/ethanol_boost.dylib}"
if [ "$USE_ETHANOL" -eq 1 ] && [ "${ETHANOL_BOOST:-1}" != 0 ] && [ -f "$ETHANOL_DYLIB" ]; then
    INSERT_DYLIBS="$ETHANOL_DYLIB"
fi
# Wine keeps the sound output it saw at its start. When that one goes away (a Bluetooth headset), the game would stay
# silent; this helper plays on the Mac's current output and follows changes (ETHANOL_SOUND=0: off).
ETHANOL_SOUND_DYLIB="${ETHANOL_SOUND_DYLIB:-$LAYER_DIR/ethanol/native/ethanol_sound.dylib}"
if [ "${ETHANOL_SOUND:-1}" != 0 ] && [ -f "$ETHANOL_SOUND_DYLIB" ]; then
    INSERT_DYLIBS="${INSERT_DYLIBS:+$INSERT_DYLIBS:}$ETHANOL_SOUND_DYLIB"
fi
# The renderer owns the game window. Keep its Mac title stable and forward
# short FPS samples to the launcher independently from the diagnostic caption.
WINDOW_HELPER="$LAYER_DIR/ethanol/native/ethanol_window.dylib"
if [ "$MODE" = play ] && { [ "$USE_ETHANOL" -eq 1 ] || [ "$SAFE_PROFILE" -eq 1 ]; } && [ -f "$WINDOW_HELPER" ]; then
    INSERT_DYLIBS="${INSERT_DYLIBS:+$INSERT_DYLIBS:}$WINDOW_HELPER"
fi
if [ -n "${ETHANOL_PORTABLE_HOME:-}" ]; then
    CMD=(/usr/bin/env "DYLD_FALLBACK_LIBRARY_PATH=$FREE_WINE_LIB_DIR/lib" "DYLD_INSERT_LIBRARIES=$INSERT_DYLIBS" "${CMD[@]}")
elif [ -n "$INSERT_DYLIBS" ]; then
    CMD=(/usr/bin/env "DYLD_INSERT_LIBRARIES=$INSERT_DYLIBS" "${CMD[@]}")
fi

info "================================================================="
info "Ethanol · GTA VI for Mac | Mode: $MODE ($PRESET)"
info "Runner     : $RUNNER_KIND ($RUNNER_BIN) | Prefix: $WINEPREFIX"
info "Display    : $LARP_RESOLUTION ($LARP_DISPLAY_MODE, cap ${FPS_CAP}fps) | Upscaler: $LARP_UPSCALER (${LARP_UPSCALER_SCALE:-default}) | FG: ${LARP_FRAME_GENERATOR:-off}/${LARP_FRAME_GENERATION:-off} | DXR: $D3DM_SUPPORT_DXR | MTL4: ${D3DM_MTL4:-0} | Mods: $( [ "$USE_MODS" -eq 1 ] && echo ON || echo OFF ) | HUD: $MTL_HUD_ENABLED"
info "Tuning     : AsyncCommit=$D3DM_ENABLE_ASYNC_COMMIT | SunTilePack=${LARP_SUN_TILE_PACK:-0} | RGB32Typed=$D3DM_SUPPORT_RGB32_TYPED_BUFFERS | ClassifierUint=${LARP_CLASSIFIER_UINT:-default} | CoherentViews=${LARP_COHERENT_VIEWS:-default} | AllowHooking=$D3DM_ALLOW_HOOKING"
info "Safety     : BoundsCheck=$D3DM_BOUNDS_CHECK | NanToZero=$D3DM_SAMPLE_NAN_TO_ZERO | RetainRefs=$D3DM_RETAIN_REFERENCES | WaitOnReset=$D3DM_WAIT_ON_RESET | CardWait=${LARP_CARD_WAIT_BOUND_S}s | ShimAbort=${GTA6_GPU_STALL_ABORT_S}s | HostWatchdog=${HOST_WATCHDOG_ENABLED}(${HOST_WATCHDOG_S}s)"
info "TerminalLog: $RUN_LOG"
info "Renderer   : $VODKA_LOG"
info "EB Shim Log: $SHIM_LOG"
info "================================================================="

if [ "$PRINT_ENV" -eq 1 ]; then
    printf 'RUNNER_KIND=%s\n' "$RUNNER_KIND"
    printf 'WINEPREFIX=%s\n' "${WINEPREFIX:-}"
    printf 'WINEDLLOVERRIDES=%s\n' "${WINEDLLOVERRIDES:-}"
    printf 'GTA6_SHIM_STATS=%s\n' "${GTA6_SHIM_STATS:-1}"
    printf 'LARP_PERF_OVERLAY=%s\n' "$LARP_PERF_OVERLAY"
    printf 'LARP_DRIVER_CACHE_TRIM=%s\n' "${LARP_DRIVER_CACHE_TRIM:-default}"
    printf 'LARP_FRAME_PACING=%s\n' "${LARP_FRAME_PACING:-default}"
    printf 'LARP_PRESENT_MAX_INFLIGHT=%s\n' "${LARP_PRESENT_MAX_INFLIGHT:-0}"
    printf 'LARP_DISPLAY_MODE=%s\n' "$LARP_DISPLAY_MODE"
    printf 'LARP_RESOLUTION=%s\n' "$LARP_RESOLUTION"
    printf 'LARP_UPSCALER=%s\n' "$LARP_UPSCALER"
    printf 'WINEDLLPATH=%s\n' "${WINEDLLPATH:-}"
    printf 'LARP_UPSCALER_SCALE=%s\n' "${LARP_UPSCALER_SCALE:-}"
    printf 'LARP_SHARPENING=%s\n' "${LARP_SHARPENING:-}"
    printf 'LARP_FSR_PATH=%s\n' "${LARP_FSR_PATH:-}"
    printf 'LARP_FRAME_GENERATOR=%s\n' "${LARP_FRAME_GENERATOR:-}"
    printf 'LARP_FRAME_GENERATION=%s\n' "${LARP_FRAME_GENERATION:-}"
    printf 'LARP_SEND_AS_PREPARED=%s\n' "${LARP_SEND_AS_PREPARED:-0}"
    printf 'LARP_BARRIER_MERGE=%s\n' "${LARP_BARRIER_MERGE:-}"
    printf 'LARP_COALESCE_LIST_BARRIERS=%s\n' "${LARP_COALESCE_LIST_BARRIERS:-}"
    printf 'LARP_RT=%s\n' "${LARP_RT:-}"
    printf 'LARP_DROP_UNBUILT_RT=%s\n' "${LARP_DROP_UNBUILT_RT:-}"
    printf 'D3DM_SUPPORT_DXR=%s\n' "$D3DM_SUPPORT_DXR"
    printf 'LARP_DRAW_SCALE=%s\n' "${LARP_DRAW_SCALE:-}"
    printf 'LARP_LIGHTING_SPLIT=%s\n' "${LARP_LIGHTING_SPLIT:-}"
    printf 'LARP_LIGHTING_BOOST=%s\n' "${LARP_LIGHTING_BOOST:-}"
    printf 'LARP_SUN_TILE_PACK=%s\n' "${LARP_SUN_TILE_PACK:-}"
    printf 'LARP_CLASSIFIER_UINT=%s\n' "${LARP_CLASSIFIER_UINT:-}"
    printf 'LARP_COHERENT_VIEWS=%s\n' "${LARP_COHERENT_VIEWS:-}"
    printf 'LARP_NO_MODS=%s\n' "$LARP_NO_MODS"
    printf 'LARP_MODS_DIR=%s\n' "${LARP_MODS_DIR:-}"
    printf 'LARP_CARD_WAIT_BOUND_S=%s\n' "$LARP_CARD_WAIT_BOUND_S"
    printf 'LARP_SHADER_LOOP_LIMIT=%s\n' "$LARP_SHADER_LOOP_LIMIT"
    printf 'D3DM_MTL4=%s\n' "${D3DM_MTL4:-0}"
    printf 'GTA6_NARROW_COPY_ALIAS=%s\n' "${GTA6_NARROW_COPY_ALIAS:-0}"
    printf 'WINEMSYNC=%s\n' "${WINEMSYNC:-}"
    printf 'WINEESYNC=%s\n' "${WINEESYNC:-}"
    printf 'D3DM_SUPPORT_RGB32_TYPED_BUFFERS=%s\n' "$D3DM_SUPPORT_RGB32_TYPED_BUFFERS"
    printf 'D3DM_ALLOW_HOOKING=%s\n' "$D3DM_ALLOW_HOOKING"
    printf 'D3DM_ENABLE_ASYNC_COMMIT=%s\n' "$D3DM_ENABLE_ASYNC_COMMIT"
    printf 'D3DM_BOUNDS_CHECK=%s\n' "$D3DM_BOUNDS_CHECK"
    printf 'D3DM_SAMPLE_NAN_TO_ZERO=%s\n' "$D3DM_SAMPLE_NAN_TO_ZERO"
    printf 'D3DM_RETAIN_REFERENCES=%s\n' "$D3DM_RETAIN_REFERENCES"
    printf 'D3DM_WAIT_ON_RESET=%s\n' "$D3DM_WAIT_ON_RESET"
    printf 'VODKA_BIN=%s\n' "$VODKA_BIN"
    printf 'SHADERS_DIR=%s\n' "$SHADERS_DIR"
    printf 'GTA6_GPU_STALL_ABORT_S=%s\n' "$GTA6_GPU_STALL_ABORT_S"
    printf 'GTA6_HOST_WATCHDOG=%s (limit=%ss)\n' "$HOST_WATCHDOG_ENABLED" "$HOST_WATCHDOG_S"
    printf 'Command: '
    printf '%q ' "${CMD[@]}"
    printf '\n'
    exit 0
fi

# Only terminate game descendants of the invoking shell, even in a shared Wine setup.
stop_owned_game() {
    ps -axo pid=,ppid=,comm= | awk -v owner="$$" '
        { parent[$1]=$2; if (tolower($0) ~ /vodka(_eb_launch)?[.]exe$/) game[$1]=1 }
        END {
            for (p in game) {
                for (i=p; i>1 && i in parent; i=parent[i]) {
                    if (parent[i]==owner) { print p; break }
                }
            }
        }
    ' | while read -r pid; do kill -KILL "$pid" 2>/dev/null || true; done
}
WATCHDOG_PID=""
cleanup_watchdog() {
    if [ -n "${WATCHDOG_PID:-}" ]; then
        kill "$WATCHDOG_PID" 2>/dev/null || true
        wait "$WATCHDOG_PID" 2>/dev/null || true
        WATCHDOG_PID=""
    fi
}
trap cleanup_watchdog EXIT INT TERM

if [ "$MODE" = "play" ] && [ "$HOST_WATCHDOG_ENABLED" = "1" ] && [ "$HOST_WATCHDOG_S" -gt 0 ] 2>/dev/null; then
    (
        last_ecl=""
        last_change_ts=0
        abort_seen_ts=0
        while sleep 2; do
            [ -f "$SHIM_LOG" ] || continue
            now_ts="$(date +%s)"
            if grep -q "ABORT-GUARD:" "$SHIM_LOG" 2>/dev/null; then
                if [ "$abort_seen_ts" -eq 0 ]; then
                    abort_seen_ts="$now_ts"
                elif [ $((now_ts - abort_seen_ts)) -ge 2 ]; then
                    msg="[GTA6-M5][HOST-WATCHDOG] ABORT-GUARD fired >2s ago and vodka.exe still alive — sending SIGKILL!"
                    printf '%s\n' "$msg" >&2
                    printf '%s\n' "$msg" >> "$RUN_LOG" 2>/dev/null || true
                    stop_owned_game
                    exit 0
                fi
                continue
            fi
            # Only exempt this Story renderer while the OS confirms that it's stopped.
            if [ -n "${ETHANOL_STORY_HOLD:-}" ] && [ -f "$ETHANOL_STORY_HOLD" ] && read -r held boss serial < "$ETHANOL_STORY_HOLD" &&
               [[ "$held" =~ ^[1-9][0-9]+$ && "$boss" =~ ^[1-9][0-9]+$ ]] &&
               [ "$(ps -ww -p "$held" -o comm= 2>/dev/null || true)" = "$VODKA_WIN" ] &&
               [[ "$(ps -p "$held" -o state= 2>/dev/null || true)" = *T* ]]; then
                last_ecl=""
                last_change_ts=0
                if ! kill -0 "$boss" 2>/dev/null; then
                    touch "$ETHANOL_STORY_HOLD.wake" || true
                    kill -CONT "$held" 2>/dev/null && rm -f "$ETHANOL_STORY_HOLD" "$ETHANOL_STORY_HOLD.hidden" || true
                    echo "[STORY-RESUME] Launcher exited. Waking Story." >> "$RUN_LOG" || true
                fi
                continue
            fi
            cur_ecl="$(awk '/HB3D:/ { for (i = 1; i <= NF; i++) if ($i ~ /^ecl=/) v = substr($i, 5) } END { print v }' "$SHIM_LOG" 2>/dev/null || true)"
            [ -n "$cur_ecl" ] || continue
            if [ "$cur_ecl" != "$last_ecl" ]; then
                last_ecl="$cur_ecl"
                last_change_ts="$now_ts"
            elif [ "$last_change_ts" -gt 0 ] && [ $((now_ts - last_change_ts)) -ge "$HOST_WATCHDOG_S" ]; then
                msg="[GTA6-M5][HOST-WATCHDOG] 3D ecl=${last_ecl} stalled for $((now_ts - last_change_ts))s (>= ${HOST_WATCHDOG_S}s limit) — force-killing vodka.exe BEFORE macOS 40s WindowServer watchdog!"
                printf '%s\n' "$msg" >&2
                printf '%s\n' "$msg" >> "$RUN_LOG" 2>/dev/null || true
                stop_owned_game
                exit 0
            fi
        done
    ) &
    WATCHDOG_PID=$!
fi

cd -- "$STATE_ROOT"
set +e
"${CMD[@]}" 2>&1 | tee "$RUN_LOG"
RC=${PIPESTATUS[0]}
set -e
cleanup_watchdog
info "Exited with code $RC."
exit "$RC"
