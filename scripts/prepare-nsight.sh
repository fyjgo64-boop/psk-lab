#!/usr/bin/env bash
# This script runs in the dedicated D:-backed WSL distro from the checkout root.
set -euo pipefail
export LC_ALL=C.UTF-8 CUDA_CACHE_DISABLE=1
export PATH=/usr/local/cuda/bin:/usr/local/bin:/usr/bin:/bin:/usr/lib/wsl/lib
view=$1
debugger=$2
[[ $PWD == /mnt/d/* && -f src/cuda_backend.cu && $view =~ ^/mnt/psklab-[A-F0-9]{10}$ ]] ||
    { echo 'Unexpected checkout or mount point.' >&2; exit 1; }
[[ -x $debugger && -x $(dirname "$debugger")/nvdisasm ]] ||
    { echo "Missing cuda-gdb or nvdisasm in $(dirname "$debugger")." >&2; exit 1; }
for tool in cmake ninja nvcc g++ nvdisasm; do
    command -v "$tool" >/dev/null || { echo "Missing $tool in WSL." >&2; exit 1; }
done

# A junction alone is insufficient. GDB resolves it back to a Unicode path,
# which some NVCC/MI versions subsequently report as literal octal escapes.
bind_view() {
    local source=$1 target=$2
    [[ ! -L "$target" ]] || { echo "Refusing symlink $target" >&2; exit 1; }
    if ! mountpoint -q "$target"; then
        mount --bind "$source" "$target"
    fi
    [[ "$source" -ef "$target" ]] || { echo "Unexpected mount at $target" >&2; exit 1; }
}
mkdir -p .vscode .local/vscode/wsl "$view"
bind_view "$PWD" "$view"
bind_view "$PWD/.local/vscode/wsl" "$view/.vscode"

# Build a Linux executable from the real project targets, never from copied kernels.
cmake -S "$view" -B "$view/build/nsight" -G Ninja -DPSKLAB_GUI=OFF -DBUILD_TESTING=OFF \
    -DPSKLAB_CUDA=ON -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CUDA_ARCHITECTURES=native \
    '-DCMAKE_CUDA_FLAGS_DEBUG=-g -G'
