"""Refuse unexpected files in a client build before distribution or smoke tests."""

import hashlib
from pathlib import Path
import sys


# The integrated release includes only these engine files.
ENGINE_FILES = Path(__file__).with_name("engine-inventory.txt").read_text().splitlines()
CLIENT = {
    *("Contents/Resources/Engine/" + name for name in ENGINE_FILES),
    "Contents/Resources/opening.py", "Contents/Resources/faster.py", "Contents/Resources/install_faster.py",
    "Contents/Info.plist", "Contents/_CodeSignature/CodeResources", "Contents/MacOS/Ethanol",
    *("Contents/Resources/" + name for name in (
        "missions_catalog.json", "Replay/LICENSE", "Replay/NOTICE.md", "Replay/EthanolReplay.asi", "Replay/EthanolCamera.asi",
        "AppIcon.icns", "LICENSE", "THIRD_PARTY.md", "presets.json", "lists.json",
        "community.py", "install_online.py", "runtime_setup.py",
        "licenses/VICEHOOK_LICENSE", "licenses/LICENSE-nativedb",
        "rpf9-studio/rpf9/portable.py", "rpf9-studio/rpf9/disk_inventory.py",
        "rpf9-studio/rpf9/ui/portable.html",
    )),
}
PYTHON = "Contents/Resources/Python/"
# The approved 3.12.14 subset's sorted relative filenames. Audit changes alongside bundle-python.sh.
PYTHON_LAYOUT = "36c9655003bce680dcdfaf49b6c87ac776a5aeae5702c89f232b548938380cfc"


def verify(app):
    files, runtime = set(), []
    if app.is_symlink() or not app.is_dir():
        raise ValueError("Check a complete app directory.")
    for path in app.rglob("*"):
        if path.is_symlink() or not (path.is_dir() or path.is_file()):
            raise ValueError("Unexpected link or special file in app.")
        if path.is_dir():
            continue
        name = path.relative_to(app).as_posix()
        if name.startswith(PYTHON):
            runtime.append(name[len(PYTHON):])
        else:
            files.add(name)
    if files != CLIENT:
        raise ValueError("Unexpected or missing client files. Check the build in a private location.")
    if runtime and hashlib.sha256("\n".join(sorted(runtime)).encode()).hexdigest() != PYTHON_LAYOUT:
        raise ValueError("Unexpected or missing files in the Python runtime.")
    return len(files), len(runtime)


if __name__ == "__main__":
    try:
        count, python_count = verify(Path(sys.argv[1]))
    except ValueError as error:
        sys.exit(str(error))
    print(f"Package inventory verified ({count} client files, {python_count} Python files).")
