"""Filesystem-only inventory shared by Studio and the standalone viewer."""

from __future__ import annotations

import os
from collections import Counter
from pathlib import Path
from typing import Any, Dict


def human_size(size: int) -> str:
    if size < 1024:
        return f"{size} B"
    value = float(size)
    for unit in ("KB", "MB", "GB"):
        value /= 1024.0
        if value < 1024.0:
            return f"{value:.2f} {unit}"
    return f"{value / 1024.0:.2f} TB"


_BY_NAME = {
    "appdata0.rpf": "appdata_rpf",
    "catalog000.bin": "catalog_bin",
    "gameos.xvd": "gameos_xvd",
    "microsoft_gameconfig.bin": "gameconfig_bin",
    "navmeshes.rpf": "navmesh_rpf",
    "resources.pri": "resources_pri",
}
_BY_EXT = {
    ".alignmentchunk": "alignment_pad",
    ".config": "metadata_std",
    ".dll": "pe_dll",
    ".exe": "pe_scarlett_exe",
    ".png": "metadata_std",
    ".rpf": "rpf9_archive",
    ".ttpf": "ttpf_ttdb",
    ".xml": "metadata_std",
}
_PNG = b"\x89PNG\r\n\x1a\n"


def _row(root: Path, path: Path) -> Dict[str, Any]:
    rel = path.relative_to(root)
    ext = path.suffix.lower()
    fmt = _BY_NAME.get(path.name.lower(), _BY_EXT.get(ext, "unknown"))
    if ext == ".rpf" and path.stem.lower().endswith("_bvh4"):
        fmt = "pack_bvh4"
    size = path.stat().st_size
    return {
        "rel_path": rel.as_posix(), "name": path.name, "ext": ext,
        "top_dir": rel.parts[0] if len(rel.parts) > 1 else ".",
        "format_key": fmt, "size_bytes": size, "size_human": human_size(size),
        "opener_status": "partial" if fmt in ("unknown", "gameos_xvd") else "open",
    }


def inventory(root: Path) -> Dict[str, Any]:
    """List actual files in the selected App, without a mutable index or stale absolute paths."""
    items = []
    skipped = 0

    def unreadable(_error: OSError) -> None:
        nonlocal skipped
        skipped += 1

    for directory, folders, names in os.walk(root, followlinks=False, onerror=unreadable):
        folders[:] = [name for name in folders if not name.startswith(".")]
        local_names = set(names)
        for name in names:
            path = Path(directory) / name
            try:
                if name.startswith(".") or path.is_symlink() or not path.is_file():
                    continue
                row = _row(root, path)
            except OSError as error:
                unreadable(error)
                continue
            if row["ext"] == ".rpf" and ({name + ".part", name + ".part.json"} & local_names):
                row.update(incomplete=True, opener_status="partial")
            items.append(row)
    items.sort(key=lambda item: item["rel_path"].casefold())
    counts = Counter(item["opener_status"] for item in items)
    return {"ok": True, "total": len(items), "counts": dict(counts), "items": items, "skipped": skipped}


def resolve_file(root: Path, rel: str) -> Path:
    if not rel or "\x00" in rel:
        raise ValueError("Expected a relative file path")
    path = root
    for part in rel.split("/"):
        if not part or part.startswith(".") or "\\" in part:
            raise PermissionError("Expected a listed file inside App")
        path = path / part
        if path.is_symlink():
            raise PermissionError("Symbolic links are not inspectable")
    if not path.is_file():
        raise FileNotFoundError(rel)
    return path
