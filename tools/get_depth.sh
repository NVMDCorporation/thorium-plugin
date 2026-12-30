#!/usr/bin/env bash
# Fetches the depth map file and the ONNX Runtime library into a folder:
#   DIR/depth.onnx  DIR/linux  DIR/windows  DIR/mac   (each with include/ and lib/)
set -euo pipefail
dir=${1:?usage: get_depth.sh DIR}
# The last version without code that reports to Microsoft over the internet: 1.30 and
# later do that by default when downloaded ready-made. build.sh checks for it.
ort=1.28.0
file=https://huggingface.co/onnx-community/depth-anything-v2-small/resolve/4472b7362082ad9968fee890ca0f1e5aca36b93d/onnx/model.onnx
sum=afb6a5c28f3b6bf1618c6e43f02073ef9dfdc70e937502d51603e57b0a1df10c
sha() { if command -v sha256sum >/dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1; }
mkdir -p "$dir"
if [ ! -f "$dir/depth.onnx" ] || [ "$(sha "$dir/depth.onnx")" != $sum ]; then
    curl -fsSL --retry 3 "$file" -o "$dir/depth.onnx"
    [ "$(sha "$dir/depth.onnx")" = $sum ] || { echo "the depth map download is damaged" >&2; exit 1; }
fi
if [ "$(cat "$dir/version" 2>/dev/null)" != "$ort b" ]; then
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    curl -fsSL --retry 3 "https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/$ort/microsoft.ml.onnxruntime.$ort.nupkg" -o "$tmp/ort.zip"
    unzip -q "$tmp/ort.zip" -d "$tmp/x"
    put() {
        mkdir -p "$dir/$1/include" "$dir/$1/lib"
        cp "$tmp"/x/build/native/include/*.h "$dir/$1/include/"
        cp "$tmp/x/runtimes/$2/native/$3" "$dir/$1/lib/"
    }
    # our own build for Linux stays, see get_linux_runtime.sh
    [ -f "$dir/linux/own-build" ] || put linux linux-x64 libonnxruntime.so
    # Microsoft's own file for Windows marks its events for Windows to report. The one from
    # conda-forge is the same version, made without that. A Mac has no use for it.
    if [ "$(uname)" != Darwin ]; then
        put windows win-x64 onnxruntime.dll
        curl -fsSL --retry 3 "https://conda.anaconda.org/conda-forge/win-64/onnxruntime-cpp-$ort-h50ebc8d_0_cpu.conda" -o "$tmp/win.zip"
        [ "$(sha "$tmp/win.zip")" = fc6c41e397f6fd74083d6b4d08903cb0f38a6b78daf11468fbdb50cf62aaa1ca ] || { echo "the ONNX Runtime download is damaged" >&2; exit 1; }
        unzip -q "$tmp/win.zip" -d "$tmp/win"
        zstd -dcq "$tmp"/win/pkg-*.tar.zst | tar -xO Library/bin/onnxruntime_conda.dll > "$dir/windows/lib/onnxruntime.dll"
    fi
    put mac osx-arm64 libonnxruntime.dylib
    rm -f "$dir"/{windows,mac}/lib/ONNX_RUNTIME_NOTICES.txt
    [ -f "$dir/linux/own-build" ] || rm -f "$dir/linux/lib/ONNX_RUNTIME_NOTICES.txt"
    echo "$ort b" > "$dir/version"
fi
# the licenses of what is inside the library: its files go into the plugin, so do these
for system in linux windows mac; do
    [ -d "$dir/$system/lib" ] || continue
    f=$dir/$system/lib/ONNX_RUNTIME_NOTICES.txt
    [ -s "$f" ] || curl -fsSL --retry 3 "https://raw.githubusercontent.com/microsoft/onnxruntime/v$ort/ThirdPartyNotices.txt" -o "$f"
done
echo "depth files are in $dir"
