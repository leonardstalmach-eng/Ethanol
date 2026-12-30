"""Install the pinned FasterMP player DLLs without launching any downloaded code."""

import argparse
from contextlib import closing, contextmanager
import hashlib
import http.client
import io
import os
from pathlib import Path
import secrets
import stat
import sys
import time
import zipfile


# https://fastermp.app/download (Manual Windows install, checked 2026-12-30)
# /downloads/SHA256SUMS.txt pins the ZIP. Both DLL hashes also match update.json
# verified at packaging against update.sig and the upstream Ed25519 RELEASE_KEY
# in FasterMP/FasterMP:crates/larp-net/src/update.rs. Keep this release fixed.
BUILD = 215
PROTOCOL = 11
HOST = "fastermp.app"
ROUTE = "/downloads/sixm-mod-p11.zip"
SIZE = 20961392
ARCHIVE = "022404afe5e40f6d772d8fde51262dd84f267c559ed7a7ffe51bf03e9db663d6"
DLLS = {
    "sixm.dll": (49312256, "c537232436688c358c5d05531b36d20e302765654b63ce9a02f4a53b6cd3f7fd"),
    "sixm_host.dll": (1191936, "430a51f463d30af66ffbeed43a80d21a75ca9cd9dd93e0b9a642973ef47cd188"),
}
FILES = {
    **DLLS,
    "LICENSE.txt": (35823, "230184f60bae2feaf244f10a8bac053c8ff33a183bcc365b4d8b876d2b7f4809"),
    "RNNOISE-LICENSE.txt": (12665, "f92d3c787d6052d229b5c648606924f9aed025f44c69bafd32fa8aed48b898e3"),
}
MEMBERS = set(FILES) | {"README.txt", "host-source.json"}


def _download(report):
    data = bytearray()
    deadline = time.monotonic() + 180
    milestone = 25
    with closing(http.client.HTTPSConnection(HOST, timeout=30)) as connection:
        connection.request("GET", ROUTE, headers={"User-Agent": "Ethanol/FasterMP"})
        with connection.getresponse() as response:
            if response.status != 200:  # Never follow redirects, even to another release.
                raise ValueError(f"FasterMP download failed (HTTP {response.status}).")
            if response.getheader("Content-Length") not in (None, str(SIZE)):
                raise ValueError("The published FasterMP build has changed. Check for an Ethanol update.")
            while len(data) <= SIZE:
                if time.monotonic() > deadline:
                    raise TimeoutError
                block = response.read1(min(SIZE + 1 - len(data), 256 * 1024))
                if not block:
                    break
                data.extend(block)
                if milestone < 100 and len(data) * 100 >= SIZE * milestone:
                    report(f"Downloading FasterMP {BUILD} · {milestone}%")
                    milestone += 25
    return data


def _check(name, raw):
    size, digest = FILES[name]
    if len(raw) != size or hashlib.sha256(raw).hexdigest() != digest:
        raise ValueError(f"FasterMP {BUILD} failed verification for {name}.")
    return raw


def _unpack(data):
    if len(data) != SIZE or hashlib.sha256(data).hexdigest() != ARCHIVE:
        raise ValueError("FasterMP archive changed. Check for an Ethanol update.")
    files = {}
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        if sorted(archive.namelist()) != sorted(MEMBERS):
            raise ValueError("Unexpected FasterMP archive layout.")
        for name, (size, _) in FILES.items():
            info = archive.getinfo(name)
            if (info.orig_filename != name or info.is_dir() or info.flag_bits & 1
                    or stat.S_IFMT(info.external_attr >> 16) not in (0, stat.S_IFREG)
                    or info.compress_type != zipfile.ZIP_DEFLATED or info.file_size != size):
                raise ValueError("Invalid FasterMP ZIP entry.")
            with archive.open(info) as member:
                files[name] = _check(name, member.read(size + 1))
    return files


@contextmanager
def _client(root, create=False):
    """Walk only real directories. Keep a handle while checking and publishing."""
    folder = Path(root).absolute() / "Client"
    if ".." in folder.parts or folder.parent == Path("/"):
        raise ValueError("Select a dedicated FasterMP directory.")
    flags = os.O_DIRECTORY | os.O_RDONLY | os.O_NOFOLLOW
    fd = os.open("/", flags)
    try:
        for part in folder.parts[1:]:
            if create:
                try:
                    os.mkdir(part, 0o700, dir_fd=fd)
                except FileExistsError:
                    pass
            child = os.open(part, flags, dir_fd=fd)
            os.close(fd)
            fd = child
        info = os.fstat(fd)
        if info.st_uid != os.geteuid() or info.st_mode & 0o022:
            raise ValueError("The FasterMP client folder must be private.")
        if set(os.listdir(fd)) - FILES.keys() - {".DS_Store"}:
            raise ValueError("Unexpected files in the FasterMP client folder. Existing files were left in place.")
        yield fd
    finally:
        os.close(fd)


def _read(fd, name):
    handle = os.open(name, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=fd)
    with os.fdopen(handle, "rb") as stream:
        info = os.fstat(handle)
        if (not stat.S_ISREG(info.st_mode) or info.st_nlink != 1
                or info.st_uid != os.geteuid() or info.st_size != FILES[name][0]):
            raise ValueError(f"Invalid FasterMP file {name}.")
        return _check(name, stream.read(info.st_size + 1))


def verified(root):
    """Return checked bytes to copy into a fresh mod folder. Never load from Client."""
    with _client(root) as fd:
        return {name: _read(fd, name) for name in DLLS}


def _publish(fd, name, data):
    temporary = ".install-" + secrets.token_hex(16)
    handle = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600, dir_fd=fd)
    try:
        with os.fdopen(handle, "wb") as stream:
            stream.write(data)
        # A concurrent installer cannot silently replace an existing file.
        os.link(temporary, name, src_dir_fd=fd, dst_dir_fd=fd, follow_symlinks=False)
    finally:
        os.unlink(temporary, dir_fd=fd)


def install(root, report=print):
    report(f"Checking FasterMP {BUILD}")
    with _client(root, create=True) as fd:
        missing = []
        for name in FILES:
            try:
                _read(fd, name)
            except FileNotFoundError:
                missing.append(name)
        if missing:
            report(f"Downloading FasterMP {BUILD}")
            files = _unpack(_download(report))
            for name in missing:
                _publish(fd, name, files[name])
    verified(root)
    report(f"FasterMP {BUILD} verified")


def main():
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dest", type=Path, required=True)
    args = parser.parse_args()
    try:
        install(args.dest)
    except ValueError as exc:
        print(str(exc), file=sys.stderr)
        return 1
    except (TimeoutError, http.client.HTTPException, ConnectionError):
        print("FasterMP download interrupted. Check the connection and try again.", file=sys.stderr)
        return 1
    except (OSError, zipfile.BadZipFile):
        print("Could not verify or install FasterMP. Check the connection and use a private folder without links.", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
