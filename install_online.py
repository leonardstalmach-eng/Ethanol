"""Install the supported VI:MP clients and Mac menu helper from the publisher."""

import argparse
from contextlib import closing
import hashlib
import http.client
import io
import os
from pathlib import Path
import stat
import sys
import tempfile
import time
import zipfile

# The app runs this script with -IB. Load only the adjacent, bundled client module.
sys.path.insert(0, str(Path(__file__).resolve().parent))
import community


# ZIP byte lengths and SHA-256 from the official release archives and
# https://updates.vimp.app/download/v<version>/SHA256SUMS.txt. Never take
# versions, URLs, filenames or hashes from the multiplayer directory.
ARCHIVES = {
    "0.4.0": (14705744, "8c4dc044d32d2287c8d9612e0833e7ac7df305910f889efc25fe83b3dd2087a3"),
    "0.4.1-beta.2": (15297345, "56f4feece6525573cf29a9f8849b45704c199b2a7e7bb75204b57b98199a7a21"),
}
HOST = "updates.vimp.app"
HELPER = "vimp-nui-host"
MAC_ROUTE = "/download/v0.4.0/VI-MP-Launcher-v0.4.0-macos-universal-preview.zip"
MAC_ARCHIVE = (1482929, "ab0ddf810a1bb94dacffc2a37c69404285ede32a4c1046844bdb152dc8aaae7c")
MAC_ROOT = "VI-MP.app/Contents/Resources/nui"


def _download(version, report):
    route = f"/download/v{version}/VI-MP-v{version}-windows-x64.zip"
    return _download_archive(version, route, ARCHIVES[version], report)


def _download_archive(version, route, pin, report):
    size, digest = pin
    data = bytearray()
    deadline = time.monotonic() + 180
    milestone = 25
    with closing(http.client.HTTPSConnection(HOST, timeout=30)) as connection:
        connection.request("GET", route, headers={"User-Agent": "Ethanol/Online"})
        with connection.getresponse() as response:
            if response.status != 200:  # Never follow a redirect.
                raise ValueError(f"VI:MP {version} download failed (HTTP {response.status}).")
            if response.getheader("Content-Length") not in (None, str(size)):
                raise ValueError(f"Unexpected VI:MP {version} download size.")
            while len(data) <= size:
                if time.monotonic() > deadline:
                    raise TimeoutError
                chunk = response.read1(min(256 * 1024, size + 1 - len(data)))
                if not chunk:
                    break
                data.extend(chunk)
                while milestone < 100 and len(data) * 100 >= size * milestone:
                    report(f"Downloading VI:MP {version} · {milestone}%")
                    milestone += 25
    if len(data) != size or hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"VI:MP {version} archive verification failed.")
    return data


def _files(version, data):
    return _members(version, data, f"VI-MP-v{version}-windows-x64", community.CLIENTS[version])


def _members(version, data, root, pins):
    """Read only pinned regular files. No ZIP-supplied path reaches the filesystem."""
    files = {}
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        names = archive.namelist()
        for name, digest in pins.items():
            member = f"{root}/{name}"
            if names.count(member) != 1:
                raise ValueError(f"Missing or duplicate VI:MP {version} file.")
            info = archive.getinfo(member)
            if (info.orig_filename != member or info.is_dir() or info.flag_bits & 1
                    or stat.S_IFMT(info.external_attr >> 16) not in (0, stat.S_IFREG)
                    or not 0 < info.file_size <= 16 * 1024**2):
                raise ValueError(f"Invalid VI:MP {version} archive entry.")
            raw = archive.read(info)
            if hashlib.sha256(raw).hexdigest() != digest:
                raise ValueError(f"VI:MP {version} file verification failed.")
            files[name] = raw
    return files


def _missing(directory, pins):
    missing = []
    for name, digest in pins.items():
        path = directory / name
        if path.resolve() != path or not path.is_relative_to(directory):
            raise ValueError("Online setup requires regular files and folders without links.")
        if path.parent.exists() and not path.parent.is_dir():
            raise ValueError("A file is in the way of an Online folder. It was left in place.")
        if not path.exists():
            missing.append(name)
            continue
        try:
            next(community.verified_files(directory, {name: digest}))
        except ValueError:
            raise ValueError(f"Existing {name} failed verification. It was left in place.") from None
    return missing


def _publish(path, data):
    """A crash can leave missing files, never a half-written file at a client path."""
    if path.resolve() != path:
        raise ValueError("Online setup cannot install through a link.")
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, prefix=".online-") as stage:
        stage.write(data)
        stage.flush()
        if path.name == HELPER:
            os.fchmod(stage.fileno(), 0o700)
        # A same-volume hard link publishes an entire file atomically and fails
        # if a second installer got there first. Never replace an existing file.
        os.link(stage.name, path)


def install(dest, pages=None, report=print):
    report("Checking Online files")
    if set(ARCHIVES) != set(community.CLIENTS):
        raise ValueError("Client and installer versions do not match.")
    if dest.is_symlink() or (pages is not None and pages.is_symlink()):
        raise ValueError("Online setup needs unlinked folders.")
    dest = dest.resolve()
    helpers = dest / community.PAGES.relative_to(community.HOME)
    clients = {v: dest / v / "windows" for v in ARCHIVES}
    # Check all existing files before making a network request or writing anything.
    missing = {v: _missing(folder, community.CLIENTS[v]) for v, folder in clients.items()}
    pins, needed = community.verify_pages(helpers, allow_missing=True, prefer_local=pages is not None)
    if pages is not None:
        supplied = dict(community.verified_files(pages.resolve(), community.PAGE_PIN))
        source_pins = community.PAGE_PIN
    else:
        source_pins = community.OFFICIAL_PAGE_PIN
    if any(pins[name] != source_pins[name] for name in needed):
        raise ValueError("Incomplete Mac menu helper. Supply the matching local build with --pages "
                         "or omit --pages for the official release. Existing files were left in place.")
    # Finish each verified version separately. If the second transfer fails, a
    # retry can finish it without downloading the first archive again.
    for version, names in missing.items():
        if names:
            report(f"Downloading VI:MP {version}")
            data = _download(version, report)
            report(f"Verifying VI:MP {version}")
            verified = _files(version, data)
            for name in names:
                _publish(clients[version] / name, verified[name])
    if needed:
        if pages is None:
            label = "Mac menu helper 0.4.0"
            report(f"Downloading VI:MP {label}")
            data = _download_archive(label, MAC_ROUTE, MAC_ARCHIVE, report)
            supplied = _members(label, data, MAC_ROOT, community.OFFICIAL_PAGE_PIN)
        report("Installing the Mac menu helper")
        for name in needed:
            _publish(helpers / name, supplied[name])
    community.verify_pages(helpers)
    if any(_missing(clients[v], community.CLIENTS[v]) for v in clients):
        raise ValueError("Online setup is incomplete. Run setup again.")
    report("Online files verified")


def main():
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dest", type=Path, required=True)
    parser.add_argument("--pages", type=Path, help="Optional directory containing the pinned local helper build")
    args = parser.parse_args()
    try:
        install(args.dest, args.pages, lambda message: print(message, flush=True))
        return 0
    except (TimeoutError, ConnectionError, http.client.HTTPException):
        reason = "The VI:MP download was interrupted. Check your connection and try again."
    except (OSError, RuntimeError, ValueError, zipfile.BadZipFile) as exc:
        reason = str(exc)
    print("[Ethanol] ERROR: " + reason, file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
