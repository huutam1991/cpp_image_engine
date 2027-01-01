#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$(realpath "${BASH_SOURCE[0]}")")"

# GCC 14 uses the toolchain repository already configured on your machine.
sudo apt-get update
sudo apt-get install -y build-essential git curl ca-certificates cmake \
    gcc-14 g++-14 gcc-12 g++-12 libopencv-dev ffmpeg libspdlog-dev libfmt-dev

# WSL: install CUDA Toolkit only, never the Linux NVIDIA driver.
CUDA_HOME="${CUDA_HOME:-/usr/local/cuda-12.6}"
if [[ ! -x "$CUDA_HOME/bin/nvcc" ]]; then
    if ! apt-cache show cuda-toolkit-12-6 >/dev/null 2>&1; then
        keyring=$(mktemp --suffix=.deb)
        curl -fsSL https://developer.download.nvidia.com/compute/cuda/repos/wsl-ubuntu/x86_64/cuda-keyring_1.1-1_all.deb -o "$keyring"
        sudo dpkg -i "$keyring"
        rm -f "$keyring"
    fi
    sudo apt-get update
    sudo apt-get install -y cuda-toolkit-12-6
    CUDA_HOME=/usr/local/cuda-12.6
fi

# Native inference library; build once, share between Release and Debug.
DEP_DIR="$PWD/third_party"
SD="$DEP_DIR/stable-diffusion.cpp"
mkdir -p "$DEP_DIR"
if [[ ! -f "$SD/CMakeLists.txt" ]]; then
    git clone --recursive https://github.com/leejet/stable-diffusion.cpp.git "$SD"
fi
git -C "$SD" submodule update --init --recursive

cmake -S "$SD" -B "$SD/build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER=gcc-12 -DCMAKE_CXX_COMPILER=g++-12 \
    -DCMAKE_CUDA_HOST_COMPILER="$(command -v g++-12)" \
    -DCMAKE_CUDA_COMPILER="$CUDA_HOME/bin/nvcc" \
    -DCUDAToolkit_ROOT="$CUDA_HOME" -DCMAKE_CUDA_ARCHITECTURES=86 \
    -DSD_CUDA=ON -DSD_BUILD_SHARED_LIBS=ON -DSD_BUILD_SHARED_GGML_LIB=OFF \
    -DSD_BUILD_EXAMPLES=OFF -DSD_WEBP=OFF -DSD_WEBM=OFF \
    -DCMAKE_INSTALL_PREFIX="$DEP_DIR/install" -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_INSTALL_RPATH="$CUDA_HOME/lib64"

cmake --build "$SD/build" -j "${JOBS:-2}"
cmake --install "$SD/build"
