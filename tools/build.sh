#!/usr/bin/env bash
# Builds, tests and packages one version: tools/build.sh rocky|windows|mac
# Everything it needs is downloaded into build/tools once. Results go to build/out.
#   rocky     on Linux. Also needs rpmbuild, bsdtar, unzip, zstd, git, python3 and OpenCL headers.
#             The first time takes an hour or more, see get_linux_runtime.sh.
#   windows   on Linux. Needs g++-mingw-w64-x86-64-posix, libz-mingw-w64-dev, nsis, unzip, zstd and OpenCL headers.
#   mac       on an Apple Silicon Mac with Xcode (its python3 too) and cmake.
# For the Premiere version as well (windows and mac), get the After Effects SDK and
# the Premiere Pro C++ SDK from Adobe and set AE_SDK and PREMIERE_SDK to their
# unpacked folders. Adobe does not allow its files in this repository.
set -euo pipefail
cd "$(dirname "$0")/.."
what=${1:?usage: build.sh rocky|windows|mac}
t=$PWD/build/tools
b=$PWD/build/$what
out=$PWD/build/out
mkdir -p "$t" "$out"
tools/get_depth.sh "$t/depth"
args=(-DDEPTH_FILE="$t/depth/depth.onnx")
if [ "$what" != mac ]; then
    [ -d "$t/cuda" ] || tools/get_cuda_compiler.sh "$t/cuda" || { rm -rf "$t/cuda"; echo "could not get the CUDA compiler (needs unzip and zstd)" >&2; exit 1; }
    args+=(-DNVCC="$(find "$t/cuda" -path '*bin/nvcc' | head -1)" -DCUDA_INCLUDE="$(dirname "$(find "$t/cuda" -name cuda_runtime.h | head -1)")")
fi
case $what in
    rocky)
        tools/get_linux_compiler.sh "$t/gcc"
        tools/get_linux_runtime.sh "$t/gcc" "$t/depth/linux"
        export ROCKY_TOOLS=$t/gcc
        args+=(-DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/rocky8.cmake" -DORT_DIR="$t/depth/linux") ;;
    windows) args+=(-DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/windows.cmake" -DORT_DIR="$t/depth/windows") ;;
    mac) args+=(-DCMAKE_OSX_ARCHITECTURES=arm64 -DORT_DIR="$t/depth/mac") ;;
    *) echo "unknown version: $what" >&2; exit 2 ;;
esac
lib=$t/depth/${what/rocky/linux}/lib
# the last one is the mark that makes Windows pass events on to Microsoft
if LC_ALL=C grep -raqE 'events\.data\.microsoft|OneCollector|telemetry_1ds' "$lib" ||
    { [ "$what" = windows ] && LC_ALL=C grep -raqP '\x1a\x73\x50\x4f\xcf\x89\x82\x47\xb3\xe0\xdc\xe8\xc9\x04\x76\xba' "$lib"; }; then
    echo "the ONNX Runtime in $lib can report to Microsoft: get one that cannot" >&2; exit 1
fi
premiere=
if [ "$what" != rocky ] && [ -n "${AE_SDK:-}" ] && [ -n "${PREMIERE_SDK:-}" ]; then
    premiere=yes
    args+=(-DAE_SDK="$AE_SDK" -DPREMIERE_SDK="$PREMIERE_SDK")
fi
cmake -S . -B "$b" "${args[@]}"
cmake --build "$b" --parallel
plugin=$(find "$b" -path '*.ofx.bundle/Contents/*' -name '*.ofx')
if [ "$what" != windows ]; then
    "$b/photo_tests" files
    "$b/photo_tests" sizes
    "$b/engine_tests" data/lenses.txt data/filters.txt
    "$b/track_tests"
    "$b/host_tests" "$plugin" depth
    [ "$what" = mac ] || "$b/crowded_host" "$plugin"
    "$b/premiere/premiere_tests"
    "$b/premiere/no_depth_tests"
    [ -z "$premiere" ] || "$b/premiere/premiere_host_tests" "$b"/premiere/*.plugin/Contents/MacOS/* depth
else
    echo "Windows tests: run engine_tests.exe, photo_tests.exe (with files, then with sizes), track_tests.exe, host_tests.exe and those in premiere from $b on Windows or in Wine"
fi
[ "$what" = rocky ] && what=linux
packaging/$what/package.sh "$b" "$out"
[ -z "$premiere" ] || packaging/$what/package.sh "$b" "$out" premiere
[ "$what" = linux ] || for p in lightroom captureone; do packaging/$what/package.sh "$b" "$out" $p; done
