"""Start the published VI:MP client using Ethanol's ordinary optional-mod launch path."""
from pathlib import Path
from contextlib import contextmanager
import argparse
import fcntl
import hashlib
import ipaddress
import json
import os
import re
import secrets
import select
import signal
import subprocess
import sys
import time

SUPPORT = Path.home() / "Library/Application Support"
HOME = SUPPORT / "Ethanol/VI-MP"
STABLE = "0.4.0"
BETA = "0.4.1-beta.2"
# Both supported clients use the same Mac menu bridge. Keep the existing
# directory name so an already installed, verified bridge remains usable.
PAGES = HOME / STABLE / "nui-local"
# Local build of VI-MP/VI-MP 20f8e410826e1e9a85990f3d9f6d190247a7b68b, launcher/macos/nui.
PAGE_PIN = {
    "page.js": "e463bebcfdde8c903fc6cadea6f66ee104440b04e585259200932f699f15a488",
    "vimp-nui-host": "29ec47c2e1d9c12ed0fe32d617d12a094f78ab58579b689a7cff3c54387c5bf0",
    "vimp-nui-mac.exe": "69de8cf082047fa1cc6c9397370708bed139df153967b331e542a242d813e9c0",
}
# Official VI-MP-Launcher-v0.4.0-macos-universal-preview.zip, Contents/Resources/nui.
OFFICIAL_PAGE_PIN = {
    "page.js": "e463bebcfdde8c903fc6cadea6f66ee104440b04e585259200932f699f15a488",
    "vimp-nui-host": "23ce3aa6c8d266a3bd4facd393c885033be18851cf147ceb3a8e747e68b6229c",
    "vimp-nui-mac.exe": "6408636b19a14584d2d35fe50d45f594d0fc9f397618f5b75b8dc21544fc440e",
}
# Official v0.4.0 Windows game client and its optional web UI resources.
# Source packages verified against https://updates.vimp.app/download/v0.4.0/SHA256SUMS.txt.
STABLE_PIN = {
    "ViceHook.dll": "7e50cdd4c1ca199b91862d337a9820691e28a315f6974b9da628553deb0e06f9",
    "vimp.asi": "cc27b23ad3d3493477770e1b48a37b4687c64c330fc3e5219c4dea6a38d5736b",
    "vimp.exe": "dfb3aa0145f357f924c64957709e8c87cbba52e92f7f28411eb67ebe38f1e8b0",
    "nui-cef/chromium.txt": "693bd644fe7e79d74a19835a4b207bfbf885eae739cc1369b7d18658570eea26",
    "nui-cef/vimp_nui_backend.dll": "ccdae3f283bb555825ec6589caab65867584824c73980c6e7560be5081620d1f",
    "nui-cef/vimp_nui_game.dll": "7a680070524a0e620af78cb461c502ce1019c2823573a5485d4dd9989f965395",
}

# https://updates.vimp.app/download/v0.4.1-beta.2/SHA256SUMS.txt
BETA_PIN = {
    "ViceHook.dll": "8221f72cf025eb97cd9b16578f60e440e5182278355a223c9dec2c27ca141a18",
    "vimp.asi": "c2e712d074a760cb61b9761f730c7fd609de2fd2be2e98afa929bc70f7368088",
    "vimp.exe": "d83c8f9fbdbdab9a80d4adc7fa07f811810664f511299ba91b8caec76432958d",
    "nui-cef/chromium.txt": "315c2db1715d81c5dcc26fcee703f76ce2c2d4a169c43f7e01fbec1867f8dba7",
    "nui-cef/vimp_nui_backend.dll": "26d7723527f053ec159202d5e4aad60c95affe45a23300279f16ee80dfb2ff4d",
    "nui-cef/vimp_nui_game.dll": "07abcfc91c260d5bd3e5b2766d7f420a110a541f6c1dd258cfbba7c1806ef071",
}
CLIENTS = {STABLE: STABLE_PIN, BETA: BETA_PIN}


def wine(path):
    return "Z:" + str(path.resolve()).replace("/", "\\")


def validate(address, name, key):
    host, _, port = address.partition(":")
    try:
        ip = ipaddress.IPv4Address(host)
    except ipaddress.AddressValueError:
        # ipaddress includes the supplied host in its default error.
        raise ValueError("Choose a public server from the directory.") from None
    if not ip.is_global or ip.is_multicast or not re.fullmatch(r"[1-9][0-9]{0,4}", port) or int(port) > 65535:
        raise ValueError("Choose a public server from the directory.")
    if not re.fullmatch(r"[a-zA-Z0-9_-]{2,20}", name) or not re.fullmatch(r"[0-9a-fA-F-]{36}", key):
        raise ValueError("Invalid multiplayer profile.")


def _read_file(path):
    if not path.is_file() or path.resolve() != path or path.stat().st_size > 16 * 1024**2:
        raise ValueError("Missing or invalid VI:MP files. Check the selected client and Mac menu helper.")
    return path.read_bytes()


def verified_files(directory, hashes):
    for name, digest in hashes.items():
        raw = _read_file(directory / name)
        if hashlib.sha256(raw).hexdigest() != digest:
            raise ValueError("VI:MP client verification failed.")
        yield name, raw


def verify_pages(directory, *, allow_missing=False, prefer_local=False):
    """Require one coherent, approved helper build. Only Setup can fill gaps."""
    candidates = [OFFICIAL_PAGE_PIN, PAGE_PIN]
    if prefer_local:
        candidates.reverse()
    missing = []
    for name in OFFICIAL_PAGE_PIN:
        path = directory / name
        if allow_missing and not path.exists():
            if path.resolve() != path:
                raise ValueError("Online setup requires regular files and folders without links.")
            missing.append(name)
            continue
        digest = hashlib.sha256(_read_file(path)).hexdigest()
        candidates = [pins for pins in candidates if pins[name] == digest]
        if not candidates:
            raise ValueError("Unrecognized or mixed VI:MP Mac helper files. Existing files were left in place.")
        if name == "vimp-nui-host" and not os.access(path, os.X_OK):
            raise ValueError("The installed Mac menu helper is not executable.")
    return candidates[0], missing


def session_files(folder, client):
    # The directory never supplies a filename or download URL. Verify every file
    # before staging any, and never retry a refused join with a different build.
    if client not in CLIENTS:
        raise ValueError("Unsupported VI:MP version.")
    files = list(verified_files(HOME / client / "windows", CLIENTS[client]))
    for name, raw in files:
        file = folder / name
        file.parent.mkdir(exist_ok=True)
        with file.open("xb") as out:
            out.write(raw)


def ready_port(stream, timeout=10):
    deadline = time.monotonic() + timeout
    buf = bytearray()
    while len(buf) < 11:
        remaining = deadline - time.monotonic()
        if remaining <= 0 or not select.select([stream], [], [], remaining)[0]:
            break
        byte = os.read(stream.fileno(), 1)
        if not byte:
            break
        if byte == b"\n":
            match = re.fullmatch(rb"PORT ([1-9][0-9]{0,4})", buf)
            if match and int(match[1]) <= 65535:
                return match[1].decode("ascii")
            break
        buf.extend(byte)
    raise RuntimeError("The Mac server menu helper did not start.")


@contextmanager
def server_pages(folder, env):
    """VI:MP MacNUIHost protocol. Keep stdin alive only while this game is running."""
    mods = folder / "mods"
    with (mods / "vimp-nui-frame-trial.txt").open("xb") as marker:
        # 0.4.0 switches to the separate window only after three failed frame trials.
        # The Mac page host draws in its own WKWebView, never inside Direct3D.
        marker.write(b"VI:MP macOS draws resource pages in a native window.\r\n"
                     b"Trials in a row that did not finish: 3\r\n")
    token = secrets.token_hex(32)
    clean = {k: env[k] for k in ("HOME", "USER", "LOGNAME", "LANG", "TMPDIR") if k in env}
    clean["VIMP_NUI_MAC_TOKEN"] = token
    with (folder / "pages.log").open("xb") as log:
        proc = subprocess.Popen([str(PAGES/"vimp-nui-host")], cwd=PAGES, env=clean,
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log)
        try:
            port = ready_port(proc.stdout)
            if proc.poll() is not None:
                raise RuntimeError("The Mac server menu helper exited.")
            env.update(VIMP_NUI_MAC="0", VIMP_NUI_HOST=wine(PAGES/"vimp-nui-mac.exe"),
                       VIMP_NUI_MAC_PORT=port, VIMP_NUI_MAC_TOKEN=token,
                       VIMP_NUI_MAC_VIMP=wine(mods/"vimp.exe"))
            yield
        finally:
            proc.stdin.close()
            proc.stdout.close()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.terminate()
                try:
                    proc.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()


def carry_settings(source, destination):
    """Reuse game-created local settings, with no story slots or other save containers."""
    if not source.is_dir() or source.is_symlink() or source.resolve() != source:
        return
    for item in source.glob("*/*/*"):
        parts = item.relative_to(source)
        if not (re.fullmatch("[0-9A-Fa-f]{16}", parts.parts[0])
                and re.fullmatch("[0-9A-Fa-f-]{36}", parts.parts[1])
                and re.fullmatch(r"(?:SettingsProfileSettings|Player)~[0-9a-fA-F]{16}", item.name)):
            continue
        if not item.is_dir() or item.is_symlink() or item.resolve() != item:
            continue
        files = []
        for f in item.rglob("*"):
            if f.is_symlink() or f.resolve() != f or len(files) > 256:
                break
            if f.is_dir():
                continue
            if not f.is_file() or f.stat().st_size > 4 * 1024**2:
                break
            files.append(f)
        else:
            for f in files:
                target = destination / f.relative_to(source)
                target.parent.mkdir(parents=True, exist_ok=True)
                with target.open("xb") as out:
                    out.write(f.read_bytes())


def session_game(folder, cmd, env, layer):
    pointer = HOME / "last-profile"
    source = HOME / "Preferences"
    if pointer.is_file() and not pointer.is_symlink():
        previous = pointer.read_text().strip()
        if re.fullmatch("[a-fA-F0-9-]{36}", previous):
            source = HOME / "Sessions" / previous / "data/7952987A/saves"
    current = folder / "data/7952987A/saves"
    carry_settings(source, current)
    result = subprocess.run(cmd, env=env, cwd=layer)
    if any(current.glob("*/*/SettingsProfileSettings~*/v*/manifest")):
        pending = folder / "profile-id"
        pending.write_text(folder.name)
        os.replace(pending, pointer)
    return result.returncode


def winmac_launch(layer, game_dir, game_file, mods, env):
    """Use only the verified client in this session. Keep all Story state out."""
    profile = HOME / layer.name
    if any(path.resolve() != path for path in (profile, profile/"prefix", profile/"data", profile/"cache", mods)):
        raise ValueError("Online needs separate local folders without links.")
    profile.mkdir(mode=0o700, exist_ok=True)
    # Swift maps the same picture controls as Story. Never pass on inherited
    # mod folders, plugin flags, input automation or Wine overrides.
    for key in ("WINMAC_CONSOLE", "WINMAC_OUTPUT", "WINMAC_UPSCALER", "WINMAC_UPSCALER_MODE",
                "WINMAC_FIDELITYFX_METALFX", "WINMAC_METAL_FPS_OVERLAY", "WINMAC_APP_ICON"):
        if key in os.environ:
            env[key] = os.environ[key]
    env.update(WINEPREFIX=str(profile/"prefix"), WINMAC_DATA_DIR=wine(profile/"data"),
               WINMAC_CACHE_DIR=wine(profile/"cache"), WINMAC_SAVES_FOLDER="0",
               WINMAC_GAME_DIR=wine(Path(game_dir)), WINMAC_HOST_PADS="1", WINMAC_GPU="metal",
               WINMAC_APP="1", WINMAC_APP_NAME="Ethanol", WINMAC_KEYS="", WINMAC_PREWARM="auto",
               WINMAC_CROWD_DENSITY="1", WINMAC_TRAFFIC_DENSITY="1", WINMAC_DRAW_SCALE="1",
               WINMAC_FRAME_RATE="30", WINMAC_METALFX_FG="0",
               WINMAC_MODS="0", WINMAC_MODS_DIR=wine(mods))
    return ["/bin/bash", str(layer/"tools/macos/repro-native.sh"), game_file, "--", "-skipToIIS"]


def run_winmac(cmd, env, layer):
    """Stop the private prewarmer too, so a cancelled join cannot launch later."""
    cancelled = False

    def request_stop(*_):
        nonlocal cancelled
        cancelled = True

    previous = signal.signal(signal.SIGTERM, request_stop)
    try:
        # Keep the prewarmer and its shell in their own process group. Wine
        # sessions also have a prefix-specific stop from the native launcher.
        with subprocess.Popen(cmd, env=env, cwd=layer, start_new_session=True) as game:
            while not cancelled:
                try:
                    return game.wait(timeout=0.5)
                except subprocess.TimeoutExpired:
                    continue
            try:
                os.killpg(game.pid, signal.SIGTERM)
                return game.wait(timeout=3)
            except ProcessLookupError:
                return game.wait()
            except subprocess.TimeoutExpired:
                try:
                    os.killpg(game.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                return game.wait()
    finally:
        signal.signal(signal.SIGTERM, previous)


def play(args):
    validate(args.address, args.name, args.session)
    portable = os.environ.get("ETHANOL_PORTABLE_HOME", "")
    if not Path(portable).is_absolute():
        raise ValueError("Missing portable runtime location. Open Online from Ethanol.")
    game_dir = os.environ.get("ETHANOL_GAME_DIR", "")
    game_file = os.environ.get("ETHANOL_SCARLETT_EXE", "")
    if not Path(game_dir).is_absolute() or not Path(game_file).is_absolute():
        raise ValueError("Connect your game folder and executable in Ethanol Setup.")
    layer = Path(args.layer).resolve(strict=True)
    launcher = layer / "run_with_eb_shim.sh"
    runtime = Path(portable) / "Runtime-3/free-wine"
    prefix = HOME / "free-prefix"
    managed = getattr(args, "winmac", False)
    if managed:
        if (Path(args.layer) != layer or layer.name not in ("WinMac-0.1.22", "WinMac-0.1.22-GPTK3")
                or layer.parent != Path(portable) or Path(portable) != HOME.parent/"Library"
                or not all((layer/name).is_file() and (layer/name).resolve() == layer/name for name in (
                    "tools/macos/repro-native.sh", "target/wine-cx/bin/wine", "target/wine-cx/bin/wineserver",
                    "target/engine/x86_64-pc-windows-gnullvm/release/winmac.exe"))):
            raise ValueError("Check your WinMac installation in Setup.")
    elif not launcher.is_file() or not (prefix/"system.reg").is_file() or not (runtime/"wswine.bundle/bin/wine").is_file():
        raise ValueError("The multiplayer runtime is incomplete.")
    folder = HOME / "Sessions" / args.session
    if folder.resolve() != folder:
        raise ValueError("Online needs a local session folder without links.")
    verify_pages(PAGES)
    mods = folder / "mods"
    mods.mkdir(parents=True, exist_ok=False)
    session_files(mods, getattr(args, "client", STABLE))
    # This client reads its configuration beside the session mod.
    (mods / "vimp.ini").write_bytes(
        b"[vimp]\r\nvoice=0\r\npersonal_pages=0\r\nlog_upload=0\r\nlog_upload_previous=0\r\n")
    # Share compiled shaders between multiplayer sessions only. Never copy a story save.
    env = {k: os.environ[k] for k in ("HOME", "USER", "LOGNAME", "LANG", "TMPDIR") if k in os.environ}
    env["PATH"] = "/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/bin"
    env.update(VIMP_SERVER=args.address, VIMP_NAME=args.name, VIMP_FREEROAM="1",
               VIMP_NUI_HOST=wine(PAGES/"vimp-nui-mac.exe"))
    if managed:
        cmd = winmac_launch(layer, game_dir, game_file, mods, env)
        if args.check:
            return 0
    else:
        if os.environ.get("ETHANOL_SHADER_PANEL") == "1":
            env["ETHANOL_SHADER_PANEL"] = "1"
        if os.environ.get("ETHANOL_DOCK_ICON"):
            env["ETHANOL_DOCK_ICON"] = os.environ["ETHANOL_DOCK_ICON"]
        # The multiplayer client polls keyboard layout every frame. Avoid sending the
        # same Wine FIXME to both log files each time. Keep warnings and errors.
        env.update(WINEDEBUG="fixme-win", GTA6_M5_STATE=str(HOME), GTA6_M5_LOGS=str(folder/"logs"),
                   GTA6_FREE_PREFIX=str(prefix), GTA6_FREE_WINE_DIR=str(runtime),
                   LARP_MAC_DATA=str(folder/"data"), LARP_MAC_CACHE=str(HOME/"shader-cache"),
                   ETHANOL_ONLINE_SESSION=args.session)
        cmd = ["/bin/bash", str(launcher), "--ethanol", "--lit", "--smooth", "--no-hud", "--sun-pack",
               "--borderless" if args.borderless else "--windowed", "--res", args.size, "--fps", "30", "--no-fg", "--online-vimp"]
        env.update(GTA6_M5_KIT=str(layer / "kit"), ETHANOL_GAME_DIR=game_dir,
                   ETHANOL_PORTABLE_HOME=portable)
        cmd.append(game_file)
        if args.scale == "1":
            cmd += ["--no-fsr"]
        else:
            cmd += ["--scale", args.scale, "--metalfx" if args.metalfx else "--fsr"]
        if args.check:
            # Never start the game, contact a server or run a mod for a check.
            cmd.append("--print-env")
        cmd.extend(["--", "--", "-skipToIIS"])
        if args.check:
            return subprocess.run(cmd, env=env, cwd=layer).returncode
    # The lock also tells a reopened launcher which Wine profile owns the game.
    with (HOME / "active.lock").open("a+b") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise RuntimeError("A multiplayer session is already running.")
        with server_pages(folder, env):
            if managed:
                return run_winmac(cmd, env, layer)
            return session_game(folder, cmd, env, layer)


def read_join(stream):
    """Read one bounded UTF-8 object. Both input modes share play()'s validation."""
    def unique_fields(pairs):
        fields = dict(pairs)
        if len(pairs) != len(fields):
            raise ValueError
        return fields

    try:
        raw = stream.read(513)
        if len(raw) > 512:
            raise ValueError
        fields = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_fields)
        if (not isinstance(fields, dict) or fields.keys() != {"name", "address"}
                or not all(isinstance(v, str) for v in fields.values())):
            raise ValueError
    except (OSError, ValueError):
        raise ValueError("Invalid multiplayer join request.") from None
    return fields["address"], fields["name"]


class JoinParser(argparse.ArgumentParser):
    def error(self, message):
        # Default argparse errors can repeat unrecognized arguments verbatim.
        self.exit(2, "[Ethanol] Invalid multiplayer arguments. See --help.\n")


def parse_arguments(argv=None, stdin=None):
    parser = JoinParser(allow_abbrev=False)
    for arg in ("layer", "session"):
        parser.add_argument("--"+arg, required=True)
    parser.add_argument("--address")
    parser.add_argument("--name")
    parser.add_argument("--join-stdin", action="store_true",
                        help="Read name and address as one UTF-8 JSON object instead of --name and --address.")
    parser.add_argument("--client", choices=tuple(CLIENTS), default=STABLE)
    parser.add_argument("--size", choices=("1280x720", "1600x900", "1920x1080", "2560x1440"), default="1280x720")
    parser.add_argument("--scale", choices=("1", "0.67", "0.58", "0.50"), default="1")
    parser.add_argument("--metalfx", action="store_true")
    parser.add_argument("--borderless", action="store_true")
    parser.add_argument("--winmac", action="store_true")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args(argv)
    if args.join_stdin:
        if args.address is not None or args.name is not None:
            parser.error("Use a single join input mode.")
        args.address, args.name = read_join(sys.stdin.buffer if stdin is None else stdin)
    elif args.address is None or args.name is None:
        parser.error("Supply both address and name.")
    return args


if __name__ == "__main__":
    os.umask(0o077)
    try:
        sys.exit(play(parse_arguments()))
    except (OSError, RuntimeError, ValueError) as error:
        print("[Ethanol] ERROR: " + str(error), file=sys.stderr)
        sys.exit(1)
