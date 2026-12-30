"""Install WinMac for Ethanol Story. Only fetch fixed, release-pinned URLs.

Preparing only downloads data. Installation is a separate, explicit action.
Apple files come from the user's own image, never from a release or mirror.
"""
import argparse
import atexit
import json
import os
from pathlib import Path
import platform
import shutil
import stat
import subprocess
import sys
import tempfile
import zipfile

# Also work under the launcher's isolated (-I) bundled interpreter.
if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parent))
from runtime_setup import TOOLKIT as TOOLKIT3, EVALUATION as EVALUATION3
from runtime_setup import digest, fetch, mounted, open_image as finder_mount, publish, report, target_path

VERSION = "0.1.22"
BASE = f"https://github.com/sahib453/WinMac/releases/download/v{VERSION}/"
SCRIPTS = (BASE + "WinMac-v0.1.22-macOS-arm64.zip", 9888281,
           "0bc69557dc0e1e075c1156aaff5cf500d118a31a5a7739bf5393c4b3addc6c0c")
ENGINE = (BASE + "WinMac-engine-v0.1.22.tar.xz", 52407548,
          "d66e869e83ce16726b276914edab2eedd5a62290fc684033ba821c01ea7bfcec")
TOOLKIT = "998af31c8d26e7726c8dc06d7316a21103972be4d0c9662b15462288e9c5af23"
EVALUATION = "0b823bdba3e080958ccc29b476f32045481f05fcb65a2037b0e316c31bc05127"
FILES = ("tools/macos/repro-native.sh", "tools/macos/play-main-mac.sh", "tools/macos/winmac.sh",
         "target/engine/x86_64-pc-windows-gnullvm/release/winmac.exe",
         "target/engine/release/winmac", "target/wine-cx/bin/wine", "target/wine-cx/bin/wineserver",
         "target/metal/x86_64-unix/winmac_metal.so",
         "target/metal/x86_64-windows/winmac_metal.dll", "target/metal/arm64-unix/winmac_metal.dylib",
         "target/wine-cx/lib/external/D3DMetal.framework/Versions/A/Resources/libmetalirconverter.dylib")


def prerequisites(root):
    if platform.machine() != "arm64" or int(platform.mac_ver()[0].split(".")[0]) < 15:
        raise ValueError("WinMac requires Apple silicon and macOS 15 or later.")
    if int(subprocess.check_output(["/usr/sbin/sysctl", "-n", "hw.memsize"], timeout=10)) < 16 * 1024**3:
        raise ValueError("WinMac requires at least 16 GB of memory.")
    if shutil.disk_usage(root).free < 4 * 1024**3:
        raise ValueError("Free at least 4 GB for the engine and retry.")


def cached(cache, asset):
    """Reuse only verified local bytes. Never extract or execute in the cache."""
    url, size, expected = asset
    path = cache / url.rsplit("/", 1)[1]
    if path.is_symlink() or (path.exists() and not path.is_file()):
        raise ValueError("The engine download folder contains an unexpected item.")
    if path.is_file() and path.stat().st_size == size and digest(path) == expected:
        return path
    with tempfile.TemporaryDirectory(dir=cache) as work:
        source = fetch(Path(work), asset)
        os.replace(source, path)
    return path


def eject(mount):
    # Only detach this helper's private mount, never a disk the user already had open.
    try:
        checked_run("/usr/bin/hdiutil", "detach", str(mount), timeout=30)
        mount.rmdir()
    except (OSError, subprocess.SubprocessError):
        report("Eject the remaining toolkit disk image in Finder when finished.")


def open_image(image):
    active = mounted(image)
    if active is not None:
        return active
    # Finder may reuse a different copy of the nested evaluation image. Give
    # this verified image its own read-only mount. No input or license response
    # is supplied. Hand any interactive step back to DiskImageMounter.
    mount = Path(tempfile.mkdtemp(prefix="ethanol-gptk-"))
    try:
        checked_run("/usr/bin/hdiutil", "attach", "-readonly", "-nobrowse",
                    "-mountpoint", str(mount), str(image), timeout=45)
    except (OSError, subprocess.SubprocessError):
        try:
            mount.rmdir()
        except OSError:
            pass
        return finder_mount(image)
    atexit.register(eject, mount)
    return mount


def apple_files(image, toolkit3=False):
    if image.is_symlink() or not image.is_file():
        raise ValueError("Choose the original Apple disk image.")
    image = image.resolve()
    checksum = digest(image)
    version = "3.0" if toolkit3 else "4.0 beta 4"
    if checksum == (TOOLKIT3 if toolkit3 else TOOLKIT):
        image = open_image(image) / f"Evaluation environment for Windows games {version}.dmg"
        checksum = digest(image)
    if checksum != (EVALUATION3 if toolkit3 else EVALUATION):
        raise ValueError(f"Choose Apple’s Game Porting Toolkit {version} disk image.")
    return open_image(image.resolve()) / "redist/lib"


def scripts(archive, root):
    """Keep upstream scripts and their matching source, without installing a second launcher."""
    budget = 48 * 1024**2
    with zipfile.ZipFile(archive) as package:
        for member in package.infolist():
            name = Path(member.filename)
            kind = stat.S_IFMT(member.external_attr >> 16)
            if (".." in name.parts or not name.is_relative_to("WinMac") or
                    kind not in (0, stat.S_IFDIR, stat.S_IFREG)):
                raise ValueError("Unexpected entry in the WinMac release.")
            if member.is_dir() or name.is_relative_to("WinMac/WinMac.app") or name.is_relative_to("WinMac/.githooks"):
                continue
            budget -= member.file_size
            if budget < 0:
                raise ValueError("WinMac scripts exceeded the size limit.")
            out = root / name.relative_to("WinMac")
            out.parent.mkdir(parents=True, exist_ok=True)
            with package.open(member) as src, out.open("xb") as dest:
                shutil.copyfileobj(src, dest)
            out.chmod(0o700 if member.external_attr >> 16 & 0o111 else 0o600)


def checked_run(*args, cwd=None, timeout=120):
    subprocess.run(args, cwd=cwd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL, check=True, timeout=timeout)


def stage(root, client, engine, apple):
    report("Preparing Wine and the Metal engine…")
    scripts(client, root)
    # This pinned archive consists of regular files and directories only.
    # macOS bsdtar preserves execute bits and refuses absolute and parent paths.
    checked_run("/usr/bin/tar", "-xf", engine, "-C", root)
    target = root / "target"
    if json.loads((target / "engine/engine.json").read_bytes()).get("version") != VERSION:
        raise ValueError("The engine version does not match this launcher.")
    report("Checking Apple’s graphics components…")
    lib = target / "wine-cx/lib"
    checked_run("/usr/bin/ditto", apple, lib)
    for name, identifier in (("D3DMetal.framework", "com.apple.D3DMetal"),
                             ("libd3dshared.dylib", "com.apple.libd3dshared")):
        checked_run("/usr/bin/codesign", "--verify", "--strict",
                    f'-R=anchor apple and identifier "{identifier}"', lib / "external" / name)
    # Upstream treats older bridge files as source builds requiring a compiler.
    for path in target.rglob("*"):
        if path.is_file() and not path.is_symlink():
            path.touch()
    for path in (target / "metal/arm64-unix").iterdir():
        if path.is_file() and not path.is_symlink():
            path.touch()
    shutil.copyfile(root / "winmac.example.toml", root / "winmac.toml")
    if not all((root / p).is_file() and (root / p).stat().st_size for p in FILES):
        raise ValueError("The engine package is incomplete.")
    if not all(os.access(root / p, os.X_OK) for p in FILES[:3] + FILES[4:7]):
        raise ValueError("The engine needs a location that allows running applications.")


def install(dest, image=None):
    dest = target_path(dest)
    parent = dest.parent
    parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    prerequisites(parent)
    if dest.exists():
        raise ValueError("An engine already exists here. Reopen Setup to use it.")
    cache = target_path(parent / "WinMac-Downloads")
    cache.mkdir(mode=0o700, exist_ok=True)
    assets = [cached(cache, spec) for spec in (SCRIPTS, ENGINE)]
    if not image:
        report("WinMac downloaded and verified.")
        return
    if subprocess.run(["/usr/bin/arch", "-x86_64", "/usr/bin/true"], timeout=30,
                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
        raise ValueError("Install Rosetta 2 through macOS, then retry.")
    toolkit3 = dest.name == f"WinMac-{VERSION}-GPTK3"
    report("Checking Game Porting Toolkit 3.0…" if toolkit3 else "Checking Game Porting Toolkit 4.0 beta 4…")
    apple = apple_files(image, toolkit3=True) if toolkit3 else apple_files(image)
    with tempfile.TemporaryDirectory(prefix=".install-", dir=parent) as work:
        work = Path(work)
        # Recheck the exact private copies we will unpack, including on an offline retry.
        for path, spec in zip(assets, (SCRIPTS, ENGINE)):
            copy = work / path.name
            shutil.copyfile(path, copy)
            if copy.stat().st_size != spec[1] or digest(copy) != spec[2]:
                raise ValueError("Download verification failed. Please retry.")
        stage_root = work / "WinMac"
        stage_root.mkdir(mode=0o700)
        stage(stage_root, work / assets[0].name, work / assets[1].name, apple)
        publish(stage_root, dest)
    report("WinMac installed. Press Play when you’re ready.")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--dest", required=True, type=Path)
    parser.add_argument("--dmg", type=Path)
    args = parser.parse_args()
    os.umask(0o077)
    try:
        install(args.dest, args.dmg)
    except ValueError as error:
        report(str(error))
        return 1
    except (subprocess.SubprocessError, OSError, zipfile.BadZipFile):
        report("Setup stopped. Check internet access, the Apple image and free space, then retry.")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
