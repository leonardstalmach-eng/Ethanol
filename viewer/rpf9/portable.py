"""Ethanol's portable, read-only browser. Requires only Python's standard library."""

from __future__ import annotations

import argparse
import json
import os
import re
import stat
import struct
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

if __package__:
    from .disk_inventory import inventory, resolve_file
else:
    # Launched as an isolated script (-I), with no developer package installed.
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from disk_inventory import inventory, resolve_file


PAGE = Path(__file__).with_name("ui") / "portable.html"
TEXT = {".xml", ".config", ".txt", ".json", ".ini", ".cfg", ".csv", ".md", ".meta"}
IMAGES = {".png": "image/png", ".jpg": "image/jpeg", ".jpeg": "image/jpeg", ".gif": "image/gif", ".webp": "image/webp"}
MEDIA = {".wav": "audio/wav", ".mp3": "audio/mpeg", ".m4a": "audio/mp4", ".mp4": "video/mp4", ".mov": "video/quicktime"}
TEXT_LIMIT = 512 * 1024
IMAGE_LIMIT = 32 * 1024 * 1024


def selected_root() -> Path:
    raw = os.environ.get("ETHANOL_GAME_DIR", "")
    if not raw and os.environ.get("ETHANOL_SCARLETT_EXE"):
        raw = str(Path(os.environ["ETHANOL_SCARLETT_EXE"]).parent)
    root = Path(raw)
    if not root.is_absolute() or not root.is_dir():
        raise ValueError("Attach the folder containing your .rpf files in Ethanol.")
    root = root.resolve(strict=True)
    if not any(p.suffix.lower() == ".rpf" and not p.is_symlink() and p.is_file()
               and os.access(p, os.R_OK) for p in root.iterdir() if not p.name.startswith(".")):
        raise ValueError("Choose a folder with at least one readable .rpf file at the top level.")
    return root


def open_local(root: Path, rel: str):
    """Walk relative to directory handles so a changed symlink cannot redirect a read."""
    resolve_file(root, rel)
    parts = rel.split("/")
    flags = os.O_RDONLY | os.O_NOFOLLOW
    directory = os.open(root, flags | os.O_DIRECTORY)
    try:
        for folder in parts[:-1]:
            child = os.open(folder, flags | os.O_DIRECTORY, dir_fd=directory)
            os.close(directory)
            directory = child
        fd = os.open(parts[-1], flags | os.O_NONBLOCK, dir_fd=directory)
    finally:
        os.close(directory)
    source = os.fdopen(fd, "rb", buffering=0)
    if not stat.S_ISREG(os.fstat(fd).st_mode):
        source.close()
        raise ValueError("Select a regular file.")
    return source


def archive_header(data: bytes, size: int) -> dict:
    """Only the public identifiers and counts already shown by the Studio inspector."""
    if len(data) != 64 or data[:4] != b"9FPR":
        return {"note": "No complete RPF9 header was found. File details are available below."}
    fields = []
    for pos, label in ((0, "Format"), (4, "Payload offset"), (8, "Secondary table"),
                       (12, "Name table size"), (36, "Top-level entries")):
        raw = data[pos:pos + 4]
        value = int.from_bytes(raw, "little") if pos else "9FPR"
        if pos in (4, 8, 12) and value > size:
            return {"note": "A table extends beyond this file. Check that the copy is complete."}
        fields.append({"offset": pos, "label": label, "value": value,
                       "hex": raw.hex(" ").upper(),
                       "ascii": "".join(chr(b) if 32 <= b < 127 else "·" for b in raw)})
    return {"fields": fields, "note": "These values come from the public RPF9 header. Entry counts exclude nested files."}


def inspect(root: Path, rel: str) -> dict:
    ext = Path(rel).suffix.lower()
    with open_local(root, rel) as source:
        info = os.fstat(source.fileno())
        result = {"size": info.st_size, "modified": info.st_mtime}
        if ext == ".rpf":
            if any((root / (rel + suffix)).exists() for suffix in (".part", ".part.json")):
                return dict(result, note="This archive is still downloading. Refresh after it finishes.")
            result.update(archive_header(source.read(64), info.st_size))
        elif ext in TEXT:
            data = source.read(TEXT_LIMIT)
            encoding = "utf-16" if data.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig"
            text = data.decode(encoding, "replace")
            if "\x00" in text:
                return dict(result, note="This file contains binary data. Only file details are available.")
            result.update(text=text, encoding=encoding)
            if info.st_size > TEXT_LIMIT:
                result["note"] = "Showing the first 512 KiB."
        elif ext in IMAGES:
            if info.st_size > IMAGE_LIMIT:
                return dict(result, note="Images larger than 32 MiB show file details only.")
            if ext == ".png":
                head = source.read(24)
                if len(head) != 24 or head[:8] != b"\x89PNG\r\n\x1a\n" or head[12:16] != b"IHDR":
                    return dict(result, note="This PNG has an invalid or incomplete header.")
                width, height = struct.unpack_from(">II", head, 16)
                if not width or not height or width * height > 64_000_000:
                    return dict(result, note="PNG dimensions are outside the preview limit.")
                result.update(width=width, height=height)
            result["media"] = "image"
        elif ext in MEDIA:
            result["media"] = MEDIA[ext].split("/")[0]
        else:
            result["note"] = "This format supports file details only."
        return result


def make_server(root: Path, port: int, session: str):
    if not re.fullmatch(r"[a-zA-Z0-9-]{32,64}", session):
        raise ValueError("Missing Ethanol viewer session.")
    prefix = f"/{session}/"

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass  # Do not log paths or the private session URL.

        def headers_for(self, mime, size, code=200, **extra):
            self.send_response(code)
            self.send_header("Content-Type", mime)
            self.send_header("Content-Length", str(size))
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            self.send_header("Referrer-Policy", "no-referrer")
            self.send_header("Content-Security-Policy",
                             "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
                             "connect-src 'self'; img-src 'self'; media-src 'self'; frame-ancestors 'none'; base-uri 'none'")
            for key, value in extra.items():
                self.send_header(key, value)
            self.end_headers()

        def send_data(self, data, code=200):
            if isinstance(data, bytes):
                mime = "text/html; charset=utf-8"
            else:
                mime = "application/json"
                data = json.dumps(data, separators=(",", ":")).encode()
            self.headers_for(mime, len(data), code)
            if self.command != "HEAD":
                self.wfile.write(data)

        def send_media(self, rel):
            ext = Path(rel).suffix.lower()
            mime = IMAGES.get(ext) or MEDIA.get(ext)
            if not mime:
                raise ValueError("Unsupported media type.")
            with open_local(root, rel) as source:
                size = os.fstat(source.fileno()).st_size
                if ext in IMAGES and size > IMAGE_LIMIT:
                    raise ValueError("Image too large.")
                start, end = 0, size - 1
                extra = {"Accept-Ranges": "bytes"}
                if "Range" in self.headers:
                    match = re.fullmatch(r"bytes=(\d*)-(\d*)", self.headers["Range"])
                    if match and any(match.groups()):
                        left, right = match.groups()
                        start = int(left) if left else max(0, size - int(right))
                        end = min(end, int(right)) if left and right else end
                    else:
                        start = size
                    if start > end:
                        self.headers_for(mime, 0, 416, **{"Content-Range": f"bytes */{size}"})
                        return
                    extra["Content-Range"] = f"bytes {start}-{end}/{size}"
                count = end - start + 1
                self.headers_for(mime, count, 206 if "Range" in self.headers else 200, **extra)
                if self.command == "HEAD":
                    return
                source.seek(start)
                while count:
                    data = source.read(min(count, 128 * 1024))
                    if not data:
                        break
                    self.wfile.write(data)
                    count -= len(data)

        def do_GET(self):
            try:
                request = urlsplit(self.path)
                if self.headers.get("Host") != f"127.0.0.1:{self.server.server_port}" or not request.path.startswith(prefix):
                    return self.send_data({"error": "Unknown session."}, 404)
                route = request.path[len(prefix):]
                if route == "":
                    return self.send_data(PAGE.read_bytes())
                if route == "api/info":
                    return self.send_data({"portable": True})
                if route == "api/files":
                    if not root.is_dir():
                        raise FileNotFoundError()
                    return self.send_data(dict(inventory(root), root=root.name or "Game files"))
                rel = parse_qs(request.query, max_num_fields=4).get("path", [""])[0]
                if route == "api/files/inspect":
                    return self.send_data(inspect(root, rel))
                if route == "api/files/media":
                    return self.send_media(rel)
                self.send_data({"error": "Unknown route."}, 404)
            except (BrokenPipeError, ConnectionResetError):
                pass
            except FileNotFoundError:
                self.send_data({"error": "File or folder unavailable. Reconnect the drive or refresh."}, 404)
            except OSError:
                self.send_data({"error": "Unable to read this item. Check folder access."}, 403)
            except ValueError:
                self.send_data({"error": "Select a supported file from the list."}, 400)

        do_HEAD = do_GET

    return ThreadingHTTPServer(("127.0.0.1", port), Handler)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--parent-pid", type=int, required=True)
    args = parser.parse_args()
    with make_server(selected_root(), args.port, os.environ.get("ETHANOL_FILE_SESSION", "")) as server:
        def watch_parent():
            while os.getppid() == args.parent_pid:
                time.sleep(1.5)
            server.shutdown()

        threading.Thread(target=watch_parent, daemon=True).start()
        server.serve_forever()


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError):
        raise SystemExit("Unable to start the viewer. Check the attached folder.") from None
