#!/usr/bin/env bash
# Makes the Windows installer (needs makensis). usage: package.sh BUILD_DIR OUT_DIR [premiere|lightroom|captureone]
set -euo pipefail
build=$(cd "$1" && pwd); mkdir -p "$2"; out=$(cd "$2" && pwd)
root=$(cd "$(dirname "$0")/../.." && pwd)
name=$(sed -n 's/^set(PRODUCT_NAME "\(.*\)")/\1/p' "$root/CMakeLists.txt")
maker=$(sed -n 's/^set(PRODUCT_MAKER "\(.*\)")/\1/p' "$root/CMakeLists.txt")
version=$(sed -n 's/^project(.* VERSION \([0-9.]*\).*/\1/p' "$root/CMakeLists.txt")
if [ "${3:-}" = premiere ]; then
    host="Premiere Pro" bundle=$build/premiere/$name binary=$name.aex setup=$name-$version-Premiere-Windows-Setup.exe
elif [ "${3:-}" = lightroom ]; then
    host="Lightroom Classic" bundle=$build/photo/$3/$name binary=$name.exe setup=$name-$version-Lightroom-Windows-Setup.exe
elif [ "${3:-}" = captureone ]; then
    host="Capture One" bundle=$build/photo/$3/$name binary=$name.exe setup=$name-$version-CaptureOne-Windows-Setup.exe
else
    host="DaVinci Resolve" bundle=$build/$name.ofx.bundle binary=Contents/Win64/$name.ofx setup=$name-$version-Windows-Setup.exe
fi
[ -n "$(find "$bundle" -name depth.onnx)" ] || { echo "the plugin has no depth map file" >&2; exit 1; }
x86_64-w64-mingw32-strip --strip-unneeded "$bundle/$binary"
makensis -V2 ${3:+-D${3^^}} -DNAME="$name" -DMAKER="$maker" -DVERSION="$version" -DHOST="$host" -DBUNDLE="$bundle" \
    -DBINARY="${binary//\//\\}" -DOUT="$out/$setup" "$root/packaging/windows/installer.nsi"
ls -l "$out"
