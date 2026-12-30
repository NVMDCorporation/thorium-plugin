#!/usr/bin/env bash
# Fetches just the CUDA compiler (about 75 MB) into the given folder. Version 12
# is deliberate: 13 dropped the GTX 900 and 10 series.
set -euo pipefail
dir=${1:?usage: get_cuda_compiler.sh DIR}
mkdir -p "$dir"
base=https://conda.anaconda.org/conda-forge
for p in linux-64/cuda-nvcc-tools-12.8.93-he02047a_3 linux-64/cuda-nvvm-tools-12.8.93-he02047a_3 \
         linux-64/cuda-nvvm-impl-12.8.93-he02047a_3 linux-64/cuda-crt-tools-12.8.93-ha770c72_3 \
         noarch/cuda-crt-dev_linux-64-12.8.93-ha770c72_3 noarch/cuda-cudart-dev_linux-64-12.8.90-h3f2d84a_1 \
         noarch/cuda-nvvm-dev_linux-64-12.8.93-ha770c72_3; do
    f=$dir/$(basename "$p").conda
    curl -fsSL "$base/$p.conda" -o "$f"
    unzip -p "$f" 'pkg-*' | zstd -dc | tar -x -C "$dir"
    rm "$f"
done
echo "nvcc: $(find "$dir" -name nvcc -type f -o -name nvcc -type l | head -1)"
