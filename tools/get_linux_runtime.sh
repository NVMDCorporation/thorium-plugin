#!/usr/bin/env bash
# Builds ONNX Runtime for Linux with the C++ library inside it and hidden. The
# ready-made one uses the system's libstdc++, and Resolve's program file exports an
# old copy of that. The two mix, and Resolve crashes when the depth map starts.
# Takes an hour or so on 4 cores, once.
# usage: get_linux_runtime.sh COMPILER_DIR RUNTIME_DIR   (the folders from
# get_linux_compiler.sh and get_depth.sh). Needs git, python3 and cmake 3.28.
set -euo pipefail
gcc=$(cd "${1:?usage: get_linux_runtime.sh COMPILER_DIR RUNTIME_DIR}" && pwd)/bin/x86_64-conda-linux-gnu
dir=$(cd "${2:?usage: get_linux_runtime.sh COMPILER_DIR RUNTIME_DIR}" && pwd)
version=1.32.0
[ "$(cat "$dir/own-build" 2>/dev/null)" = "$version" ] && exit 0
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
git clone -q --depth 1 -b "v$version" https://github.com/microsoft/onnxruntime "$tmp/src"
hide="-static-libstdc++ -static-libgcc"
cmake -S "$tmp/src/cmake" -B "$tmp/b" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER="$gcc-gcc" -DCMAKE_CXX_COMPILER="$gcc-g++" \
    -DCMAKE_AR="$gcc-gcc-ar" -DCMAKE_RANLIB="$gcc-gcc-ranlib" \
    -Donnxruntime_BUILD_SHARED_LIB=ON -Donnxruntime_BUILD_UNIT_TESTS=OFF -Donnxruntime_DISABLE_ML_OPS=ON \
    -Donnxruntime_USE_TELEMETRY=OFF \
    -DFETCHCONTENT_TRY_FIND_PACKAGE_MODE=NEVER \
    -DCMAKE_SHARED_LINKER_FLAGS="$hide -s" -DCMAKE_EXE_LINKER_FLAGS="$hide"
cmake --build "$tmp/b" --target onnxruntime --parallel
if "$gcc-readelf" -d "$tmp/b/libonnxruntime.so" | grep -E 'NEEDED.*(stdc|gcc_s)'; then
    echo "ONNX Runtime still uses the system's C++ library" >&2; exit 1
fi
# the compiler writes the folder it lives in into the library
"$(dirname "$gcc")/patchelf" --remove-rpath "$(readlink -f "$tmp/b/libonnxruntime.so")"
cp -L "$tmp/b/libonnxruntime.so" "$dir/lib/libonnxruntime.so"
cp "$tmp/src/ThirdPartyNotices.txt" "$dir/lib/ONNX_RUNTIME_NOTICES.txt"
echo "$version" > "$dir/own-build"
