#!/usr/bin/env bash
# Fetches a compiler that builds against glibc 2.28, the one in Rocky Linux 8,
# which is what Resolve supports. The result also runs on newer systems.
set -euo pipefail
dir=${1:?usage: get_linux_compiler.sh DIR}
[ -x "$dir/bin/x86_64-conda-linux-gnu-g++" ] && exit 0
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
curl -fsSL https://github.com/mamba-org/micromamba-releases/releases/latest/download/micromamba-linux-64 -o "$tmp/mm"
chmod +x "$tmp/mm"
"$tmp/mm" create -y -q -r "$tmp/root" -p "$dir" -c conda-forge --override-channels 'gxx_linux-64=13' 'sysroot_linux-64=2.28' patchelf
