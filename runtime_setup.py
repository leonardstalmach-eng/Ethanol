"""Install a fresh private Wine 11 + D3DMetal 3.0 runtime on macOS.

Apple supplies Game Porting Toolkit 3.0 at developer.apple.com/download/all/.
Select that DMG and review its nested evaluation agreement in macOS. No Apple
credentials or agreements pass through this script. Eject both images afterwards.
"""
import argparse
import ctypes
import hashlib
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile


# Official Sikarugir v1.0 release assets. Reject republished or truncated builds.
WINE = ("https://github.com/Sikarugir-App/Engines/releases/download/v1.0/WS12WineSikarugir11.0_1.tar.xz",
        167322744, "67e29fb3d74f363af39c69ba11f9b13a79812c5db07cf4748672658e4a200a0e")
TEMPLATE = ("https://github.com/Sikarugir-App/Template/releases/download/v1.0/Template-1.0.31.tar.xz",
            103184164, "39f8d3ee1bfbb6f106cddef7a6106159b49d4ac5427e7f138f1284e7091a81f5")
# SHA-512 from the NuGet catalog entry for Microsoft.Windows.SDK.CPP.
SDK = ("https://api.nuget.org/v3-flatcontainer/microsoft.windows.sdk.cpp/10.0.28000.2705/"
       "microsoft.windows.sdk.cpp.10.0.28000.2705.nupkg", 160512379,
       "f07be1be07c489b901fe957d20331c11b05abd3a3743d1bed71bf6d6ab2015d2"
       "2903a0f40de8ff4f5e3b9f25933d1ab2f880e040f727632e04c62100049dc667")
COMPILER = "d3dcompiler_47.dll"
COMPILER_SIZE = 4753904
COMPILER_HASH = "3e56c1a0867aa04cbca948b3664fcac5d51275865cd044a45a3fd6ce636ee914"
TOOLKIT = "ac8f6eeb2b9e5244d4c8eeb5b69b5cec099b560b143a7e5ef413945fc48b0f8f"
EVALUATION = "d49395fb07e536804d1da0858590e53f6aa6fab12512e18fd80a74c87f9f063c"
MODULES = {
    "atidxx64": "bd004dd9e41415b0e1395d51a2ded762a02c7731491e74ed6076f3648ae9ea7f",
    "d3d10": "d316848cc78301829e6031b60c6f558716cdc74c440df72935968160253c03a5",
    "d3d11": "05fa6f700fb5ee5561dc3a46d98f0aed845d4fa8ab274bff1dc604b0b3f6edd1",
    "d3d12": "27dcf69bedb20ed557a83953e356ab2477b688c2a2c631f880b7583f30ff0705",
    "dxgi": "249711d3d786a9b0bb7c3558f36e472ab07ee21b8dbf118e34c975046832f9a2",
    "nvapi64": "8e1e6cde85551360d7a061a09445500f3c38805651502f3be65049d937c6960c",
    "nvngx-on-metalfx": "d7c0df74d9bb4de5e2a3cc357b2309148fd3fdc824fe7941e4d789dbd072ff99",
}


def report(message):
    print(message, flush=True)


def digest(path, algorithm="sha256"):
    if not path.is_file() or path.is_symlink() or path.stat().st_size > 256 * 1024**2:
        raise ValueError(f"Expected a regular file under 256 MB for {path.name}.")
    checksum = hashlib.new(algorithm)
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024**2), b""):
            checksum.update(chunk)
    return checksum.hexdigest()


def fetch(work, asset):
    url, size, expected = asset
    path = work / url.rsplit("/", 1)[1]
    report(f"Downloading {path.name} ({size // 1_000_000} MB)")
    subprocess.run(["/usr/bin/curl", "--disable", "--fail", "--silent", "--show-error",
                    "--location", "--proto", "=https", "--proto-redir", "=https",
                    "--max-filesize", str(size), "--retry", "2", "--connect-timeout", "20",
                    "--max-time", "300", "--output", str(path), url],
                   check=True, timeout=960, stdin=subprocess.DEVNULL)
    if path.stat().st_size != size or digest(path, "sha512" if len(expected) == 128 else "sha256") != expected:
        raise ValueError(f"{path.name} did not match the official release.")
    return path


def compiler_bytes(work, compiler, sdk_license_accepted):
    if compiler is not None:
        if digest(compiler) != COMPILER_HASH:
            raise ValueError("Select the x64 Microsoft SDK 10.0.28000.2705 compiler DLL.")
        data = compiler.read_bytes()
    elif sdk_license_accepted:
        with zipfile.ZipFile(fetch(work, SDK)) as package:
            member = package.getinfo("c/Redist/D3D/x64/" + COMPILER)
            if member.file_size != COMPILER_SIZE:
                raise ValueError("Unexpected SDK compiler size.")
            data = package.read(member)
    else:
        raise ValueError("The Microsoft Windows SDK requires explicit license acceptance.")
    if len(data) != COMPILER_SIZE or hashlib.sha256(data).hexdigest() != COMPILER_HASH:
        raise ValueError("Microsoft compiler verification failed.")
    return data


def unpack(archive, subtree, root):
    """Stream regular files only, then make checked relative framework links."""
    root.mkdir(exist_ok=True, parents=True)
    links = []
    remaining = 1200 * 1024**2
    with tarfile.open(archive, "r|xz", bufsize=1024**2) as package:
        for item in package:
            name = Path(item.name)
            if ".." in name.parts or name.is_absolute():
                raise ValueError("Unsafe path in Wine package.")
            if not name.is_relative_to(subtree):
                continue
            target = root / name.relative_to(subtree)
            if not target.resolve().is_relative_to(root):
                raise ValueError("Wine package path escapes installation.")
            if item.isdir():
                target.mkdir(exist_ok=True, parents=True)
                continue
            target.parent.mkdir(exist_ok=True, parents=True)
            if item.issym():
                links.append((target, item.linkname))
                continue
            remaining -= item.size
            if not item.isfile() or item.size < 0 or remaining < 0:
                raise ValueError("Unsupported Wine package entry.")
            with package.extractfile(item) as source, target.open("xb") as out:
                shutil.copyfileobj(source, out, 1024**2)
            target.chmod(0o755 if item.mode & 0o111 else 0o644)
    for target, link in links:
        if Path(link).is_absolute() or not (target.parent / link).resolve().is_relative_to(root):
            raise ValueError("Unsafe framework link.")
        target.symlink_to(link)
    for target, _ in links:
        if not target.resolve().is_relative_to(root):
            raise ValueError("Framework link escapes installation.")


def install_wine(work, bundle):
    report("Preparing Wine 11")
    unpack(fetch(work, WINE), "wswine.bundle", bundle)
    report("Preparing Sikarugir frameworks")
    unpack(fetch(work, TEMPLATE), "Template-1.0.31.app/Contents/Frameworks", bundle / "lib")
    for item in ["bin/wine", "bin/wineserver", "lib/SikarugirSdk.framework", "lib/GStreamer.framework"]:
        if not os.access(bundle / item, os.X_OK):
            raise ValueError(f"Wine installation is missing {item}.")


def mounted(image):
    data = subprocess.check_output(["/usr/bin/hdiutil", "info", "-plist"], timeout=15)
    for disk in plistlib.loads(data).get("images", []):
        if disk.get("image-path") and Path(disk["image-path"]).resolve() == image:
            for entity in disk.get("system-entities", []):
                if entity.get("mount-point"):
                    mount = Path(entity["mount-point"])
                    if mount.is_dir():
                        return mount
    return None


def open_image(image):
    mount = mounted(image)
    if mount is None:
        report(f"Opening {image.name} in Finder. Review any macOS license prompt.")
        subprocess.run(["/usr/bin/open", "-b", "com.apple.DiskImageMounter", str(image)],
                       check=True, timeout=30, stdin=subprocess.DEVNULL)
        deadline = time.monotonic() + 240
        while mount is None and time.monotonic() < deadline:
            time.sleep(1)
            mount = mounted(image)
    if mount is None:
        raise ValueError(f"{image.name} was not mounted. Open it in Finder and retry.")
    return mount


def apple_source(image):
    report("Checking Apple Game Porting Toolkit 3.0")
    checksum = digest(image)
    if checksum == TOOLKIT:
        image = open_image(image) / "Evaluation environment for Windows games 3.0.dmg"
        checksum = digest(image)
    if checksum != EVALUATION:
        raise ValueError("Select Apple's Game Porting Toolkit 3.0 DMG or its 3.0 evaluation image.")
    mount = open_image(image.resolve())
    for lib in (mount / "redist/lib", mount / "lib"):
        if (lib / "external/D3DMetal.framework").is_dir():
            return lib
    raise ValueError("D3DMetal was not found on the mounted Apple image.")


def install_apple(source, bundle):
    report("Verifying and installing Apple D3DMetal 3.0")
    lib = bundle / "lib"
    external = lib / "external"
    external.mkdir(exist_ok=True)
    for name, identifier in (("D3DMetal.framework", "com.apple.D3DMetal"),
                             ("libd3dshared.dylib", "com.apple.libd3dshared")):
        dest = external / name
        subprocess.run(["/usr/bin/ditto", str(source / "external" / name), str(dest)],
                       check=True, timeout=60)
        subprocess.run(["/usr/bin/codesign", "--verify", "--strict",
                        f'-R=anchor apple and identifier "{identifier}"', str(dest)],
                       check=True, timeout=30)
    info = external / "D3DMetal.framework/Versions/A/Resources/Info.plist"
    if plistlib.loads(info.read_bytes()).get("CFBundleShortVersionString") != "3.0":
        raise ValueError("Only Apple D3DMetal 3.0 is supported.")
    win = lib / "wine/x86_64-windows"
    unix = lib / "wine/x86_64-unix"
    # D3DMetal 3.0 has no separate D3D12Core. Exclude Wine's incompatible stub.
    (win / "d3d12core.dll").unlink(missing_ok=True)
    for name, sha in MODULES.items():
        dll = win / (name + ".dll")
        shutil.copyfile(source / "wine/x86_64-windows" / dll.name, dll)
        if digest(dll) != sha:
            raise ValueError(f"Unexpected D3DMetal {name} module.")
        so = unix / (name + ".so")
        so.unlink(missing_ok=True)
        so.symlink_to("../../external/libd3dshared.dylib")


REGISTRY = r"""Windows Registry Editor Version 5.00

[HKEY_LOCAL_MACHINE\Software\Microsoft\Windows NT\CurrentVersion]
"CurrentBuild"="19045"
"CurrentBuildNumber"="19045"
"CurrentVersion"="6.3"
"ProductName"="Microsoft Windows 10"
"CurrentMajorVersionNumber"=dword:0000000a
"CurrentMinorVersionNumber"=dword:00000000

[HKEY_CURRENT_USER\Software\Wine]
"Version"="win10"

[HKEY_CURRENT_USER\Software\Wine\DllOverrides]
"d3dcompiler_47"="native,builtin"
"""


def init_prefix(bundle, prefix, compiler):
    report("Creating a private Windows 10 prefix")
    prefix.mkdir(mode=0o700)
    home = prefix / "home"
    home.mkdir()
    wine, server = bundle / "bin/wine", bundle / "bin/wineserver"
    env = dict(PATH="/usr/bin:/bin:/usr/sbin:/sbin", HOME=str(home), LANG="en_US.UTF-8",
               DYLD_FALLBACK_LIBRARY_PATH=str(bundle / "lib"),
               WINEPREFIX=str(prefix), SikarugirAppWine11="1", ROSETTA_ADVERTISE_AVX="1",
               WINEARCH="win64", WINEMSYNC="1", WINEESYNC="0", WINEDEBUG="-all",
               # No desktop associations pointing back at the staging area.
               WINEDLLOVERRIDES="mscoree,mshtml,winemenubuilder.exe=")
    reg = prefix / "ethanol.reg"
    reg.write_text(REGISTRY.replace("\n", "\r\n"), encoding="ascii")

    def invoke(*args):
        subprocess.run(args, cwd=prefix, env=env, stdin=subprocess.DEVNULL,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                       check=True, timeout=240)
    try:
        invoke(wine, "wineboot", "--init")
        report("Configuring Windows 10 and the native shader compiler")
        invoke(wine, "regedit", "/S", str(reg))
    finally:
        invoke(server, "-w")
    reg.unlink()
    if not (prefix / "system.reg").is_file() or b'"d3dcompiler_47"="native,builtin"' not in (prefix / "user.reg").read_bytes():
        raise ValueError("Wine could not initialize its private registry.")
    system = prefix / "drive_c/windows/system32"
    native = system / COMPILER
    native.unlink(missing_ok=True)
    native.write_bytes(compiler)
    for name in MODULES:
        target = system / (name + ".dll")
        target.unlink(missing_ok=True)
        shutil.copyfile(bundle / "lib/wine/x86_64-windows" / target.name, target)
    # Relocate the prefix without carrying links into the temporary setup folder.
    for folder, dirs, files in os.walk(prefix):
        for name in dirs + files:
            path = Path(folder) / name
            if path.is_symlink():
                link = Path(os.readlink(path))
                if link.is_relative_to(prefix):
                    path.unlink()
                    path.symlink_to(os.path.relpath(link, path.parent))
                elif link.is_relative_to(bundle):
                    path.unlink()
                    shutil.copy2(link, path)


def publish(staged, destination):
    """Atomic and exclusive even if a second setup finishes during download."""
    rename = ctypes.CDLL(None, use_errno=True).renamex_np
    rename.argtypes = (ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint)
    rename.restype = ctypes.c_int
    if rename(os.fsencode(staged), os.fsencode(destination), 0x4):  # RENAME_EXCL
        err = ctypes.get_errno()
        raise OSError(err, os.strerror(err), destination)


def target_path(path):
    path = path.expanduser().absolute()
    if path != path.resolve() or path.is_symlink():
        raise ValueError(f"Choose a location without symbolic links for {path.name}.")
    return path


def install(dest, dmg, compiler=None, sdk_license_accepted=False, online_prefix=None):
    dest = target_path(dest)
    if dest.exists():
        raise ValueError("The runtime folder already exists. Select a new version folder.")
    online = target_path(online_prefix) if online_prefix else None
    if online == dest or (online and dest.is_relative_to(online)):
        raise ValueError("Use separate runtime and Online folders.")
    if online and online.exists():
        if not online.is_dir():
            raise ValueError("The Online path is occupied by a file.")
        report("Keeping the existing Online prefix")
        online = None
    if online and online.is_relative_to(dest) and online.relative_to(dest).parts[0] in ("free-prefix", "free-wine"):
        raise ValueError("The Online prefix needs a separate folder.")
    dest.parent.mkdir(parents=True, exist_ok=True)
    if shutil.disk_usage(dest.parent).free < 3 * 1024**3:
        raise ValueError("Free at least 3 GB before installing the runtime.")
    source = apple_source(dmg.expanduser().resolve())
    with tempfile.TemporaryDirectory(prefix=".ethanol-", dir=dest.parent) as temp:
        work = Path(temp)
        stage = work / "runtime"
        stage.mkdir(mode=0o700)
        bundle = stage / "free-wine/wswine.bundle"
        dll = compiler_bytes(work, compiler, sdk_license_accepted)
        install_wine(work, bundle)
        install_apple(source, bundle)
        prefix = stage / "free-prefix"
        init_prefix(bundle, prefix, dll)
        # Copy only this clean, stopped prefix. No existing settings or saves.
        if online:
            report("Preparing a separate Online prefix")
            if online.is_relative_to(dest):
                shutil.copytree(prefix, stage / online.relative_to(dest), symlinks=True)
            else:
                online.parent.mkdir(parents=True, exist_ok=True)
                with tempfile.TemporaryDirectory(prefix=".ethanol-online-", dir=online.parent) as other:
                    copy = shutil.copytree(prefix, Path(other) / "prefix", symlinks=True)
                    publish(copy, online)
        publish(stage, dest)
    report("Wine 11 and D3DMetal 3.0 installed. You can eject the Apple disk images.")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dest", type=Path, required=True, help="New runtime version folder")
    parser.add_argument("--dmg", type=Path, required=True, help="Official Apple Game Porting Toolkit 3.0 disk image")
    parser.add_argument("--online-prefix", type=Path, help="Create a clean Online prefix only if absent")
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--compiler", type=Path, help="Your x64 SDK 10.0.28000.2705 d3dcompiler_47.dll")
    source.add_argument("--sdk-license-accepted", action="store_true",
                        help="Download the SDK only after you have accepted https://aka.ms/WinSDKLicenseURL")
    args = parser.parse_args(argv)
    try:
        install(**vars(args))
    except (OSError, RuntimeError, ValueError, KeyError, subprocess.SubprocessError,
            tarfile.TarError, zipfile.BadZipFile, plistlib.InvalidFileException) as exc:
        print(f"Runtime setup failed. {exc}", file=sys.stderr, flush=True)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
