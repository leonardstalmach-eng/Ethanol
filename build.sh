#!/bin/bash
# Build the client in a new directory. The default build is offline and leaves installed apps in place.
set -euo pipefail
cd "$(dirname "$0")"
umask 022
target="${1:-$PWD/build}"
mkdir -p "$target"
target="$(cd "$target" && pwd -P)"
app="$target/Ethanol.app"
if [[ -e "$app" || -L "$app" ]]; then
    echo "An app already exists here. Pass a new output directory to build.sh." >&2
    exit 1
fi
work="$(mktemp -d "$target/.ethanol-icon.XXXXXXXX")"
trap 'rm -rf "$work"' EXIT
mkdir "$app"
res="$app/Contents/Resources"
mkdir -p "$app/Contents/MacOS" "$res/rpf9-studio/rpf9/ui" "$res/licenses"
bin="$app/Contents/MacOS/Ethanol"
xcrun swiftc -O -swift-version 5 -target arm64-apple-macos14.0 Sources/*.swift \
    -framework AppKit -framework SwiftUI -framework AVFoundation \
    -framework AVKit -framework CoreVideo -framework WebKit -o "$bin"
cp lists.json presets.json community.py install_online.py runtime_setup.py engine_setup.py "$res/"
cp viewer/rpf9/{portable,disk_inventory}.py "$res/rpf9-studio/rpf9/"
cp viewer/rpf9/ui/portable.html "$res/rpf9-studio/rpf9/ui/"
cp LICENSE THIRD_PARTY.md "$res/"
cp licenses/{LICENSE-nativedb,VICEHOOK_LICENSE} "$res/licenses/"
"$bin" --icon "$work/icon.png"
mkdir "$work/icon.iconset"
for s in 16 32 128 256 512; do
    sips -z "$s" "$s" "$work/icon.png" --out "$work/icon.iconset/icon_${s}x$s.png" >/dev/null
    sips -z "$((s*2))" "$((s*2))" "$work/icon.png" --out "$work/icon.iconset/icon_${s}x$s@2x.png" >/dev/null
done
iconutil -c icns "$work/icon.iconset" -o "$res/AppIcon.icns"
cp Info.plist "$app/Contents/"
plutil -lint "$app/Contents/Info.plist"
if [[ "${ETHANOL_BUNDLE_PYTHON:-0}" == 1 ]]; then
    bash bundle-python.sh "$app"
fi
codesign --force -s - "$app"
codesign --verify --deep --strict "$app"
echo "Built $app"
