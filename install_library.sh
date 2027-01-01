#!/usr/bin/env bash

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

DEP_DIR="$SCRIPT_DIR/third_party"
INSTALL_FOLDER="$DEP_DIR/install"
CUDA_HOME="${CUDA_HOME:-/usr/local/cuda-12.6}"
JOBS="${JOBS:-2}"

APT_UPDATED=0

run_as_root() {
    if [[ "$EUID" -eq 0 ]]; then
        "$@"
    else
        sudo "$@"
    fi
}

update_apt_if_needed() {
    if [[ "$APT_UPDATED" -eq 0 ]]; then
        run_as_root apt-get update
        APT_UPDATED=1
    fi
}

check_package() {
    [[ "$(dpkg-query -W -f='${Status}' "$1" 2>/dev/null)" == "install ok installed" ]]
}

install_if_missing() {
    local pkg="$1"

    if check_package "$pkg"; then
        echo "[✔] $pkg is already installed."
        return
    fi

    echo "[✘] $pkg not found. Installing..."
    update_apt_if_needed
    run_as_root apt-get install -y "$pkg"
}

install_dependency_packages() {
    install_if_missing build-essential
    install_if_missing git
    install_if_missing curl
    install_if_missing ca-certificates
    install_if_missing gcc-14
    install_if_missing g++-14
    install_if_missing gcc-12
    install_if_missing g++-12
    install_if_missing libopencv-dev
    install_if_missing libspdlog-dev
    install_if_missing libfmt-dev
    install_if_missing ffmpeg

    if command -v cmake >/dev/null 2>&1; then
        echo "[✔] $(cmake --version | sed -n '1p')"
    else
        install_if_missing cmake
    fi
}

# WSL2: install the CUDA Toolkit only, never a Linux NVIDIA driver.
install_cuda_if_missing() {
    if [[ -x "$CUDA_HOME/bin/nvcc" ]]; then
        echo "[✔] CUDA Toolkit found at $CUDA_HOME."
        return
    fi

    echo "[Installing] CUDA Toolkit 12.6"

    if ! apt-cache show cuda-toolkit-12-6 >/dev/null 2>&1; then
        (
            keyring="$(mktemp --suffix=.deb)"
            trap 'rm -f "$keyring"' EXIT

            curl -fsSL --retry 3 \
                https://developer.download.nvidia.com/compute/cuda/repos/wsl-ubuntu/x86_64/cuda-keyring_1.1-1_all.deb \
                -o "$keyring"

            run_as_root dpkg -i "$keyring"
        )

        # The repository changed; refresh apt's package index.
        APT_UPDATED=0
    fi

    update_apt_if_needed
    run_as_root apt-get install -y cuda-toolkit-12-6
    CUDA_HOME="/usr/local/cuda-12.6"

    if [[ ! -x "$CUDA_HOME/bin/nvcc" ]]; then
        echo "ERROR: nvcc not found at $CUDA_HOME/bin/nvcc" >&2
        exit 1
    fi
}

# Official Linux standalone executable: no separate Python installation needed.
check_yt_dlp() {
    command -v yt-dlp >/dev/null 2>&1 &&
        yt-dlp --version >/dev/null 2>&1 &&
        yt-dlp --help 2>/dev/null | grep -F -- '--js-runtimes' >/dev/null
}

install_yt_dlp_if_missing() {
    if check_yt_dlp; then
        echo "[✔] yt-dlp $(yt-dlp --version) is already installed."
        return
    fi

    echo "[Installing] yt-dlp (missing or incompatible with --js-runtimes)"

    (
        local tmp_dir
        tmp_dir="$(mktemp -d)"
        trap 'rm -rf "$tmp_dir"' EXIT

        local base_url="https://github.com/yt-dlp/yt-dlp/releases/latest/download"

        curl -fsSL --retry 3 "$base_url/yt-dlp_linux" -o "$tmp_dir/yt-dlp_linux"
        curl -fsSL --retry 3 "$base_url/SHA2-256SUMS" -o "$tmp_dir/SHA2-256SUMS"

        cd "$tmp_dir"
        grep -E '^[[:xdigit:]]{64}[[:space:]]+\*?yt-dlp_linux$' SHA2-256SUMS | sha256sum -c -
        chmod +x yt-dlp_linux
        ./yt-dlp_linux --version
        run_as_root install -m 0755 yt-dlp_linux /usr/local/bin/yt-dlp
    )

    if ! check_yt_dlp; then
        echo "ERROR: A missing or incompatible yt-dlp is still first in PATH." >&2
        echo "Check: command -v yt-dlp" >&2
        exit 1
    fi
}

# The C++ downloader enables Node.js; yt-dlp also enables Deno by default.
check_node() {
    local version
    version="$(node --version 2>/dev/null)" || return 1
    [[ "$version" =~ ^v([0-9]+)\. ]] || return 1
    (( BASH_REMATCH[1] >= 22 ))
}

check_deno() {
    local version
    version="$(deno --version 2>/dev/null)" || return 1
    [[ "$version" =~ ^deno[[:space:]]+([0-9]+)\.([0-9]+)\. ]] || return 1
    (( BASH_REMATCH[1] > 2 || (BASH_REMATCH[1] == 2 && BASH_REMATCH[2] >= 3) ))
}

install_js_runtime_if_missing() {
    if check_node; then
        echo "[✔] Node.js $(node --version) is already installed."
        return
    fi

    if check_deno; then
        echo "[✔] Deno is already installed."
        return
    fi

    # Install Deno only when neither supported runtime is available.
    # This leaves any existing Node.js installation untouched.
    echo "[Installing] Deno (JavaScript runtime for yt-dlp)"
    install_if_missing unzip

    (
        local tmp_dir
        tmp_dir="$(mktemp -d)"
        trap 'rm -rf "$tmp_dir"' EXIT

        curl -fsSL --retry 3 \
            https://github.com/denoland/deno/releases/latest/download/deno-x86_64-unknown-linux-gnu.zip \
            -o "$tmp_dir/deno.zip"

        unzip -q "$tmp_dir/deno.zip" -d "$tmp_dir"
        chmod +x "$tmp_dir/deno"
        "$tmp_dir/deno" --version
        run_as_root install -m 0755 "$tmp_dir/deno" /usr/local/bin/deno
    )

    if ! check_deno; then
        echo "ERROR: Deno >= 2.3 is not available in PATH." >&2
        exit 1
    fi
}

install_stable_diffusion_if_missing() {
    local sd="$DEP_DIR/stable-diffusion.cpp"

    if [[ -s "$INSTALL_FOLDER/lib/libstable-diffusion.so" &&
          -s "$INSTALL_FOLDER/include/stable-diffusion.h" ]]; then
        echo "[✔] stable-diffusion.cpp already installed -> skipping build."
        return
    fi

    echo "[Installing] stable-diffusion.cpp"
    mkdir -p "$DEP_DIR"

    if [[ ! -f "$sd/CMakeLists.txt" ]]; then
        git clone --recursive https://github.com/leejet/stable-diffusion.cpp.git "$sd"
    else
        echo "[✔] stable-diffusion.cpp source found."
    fi

    git -C "$sd" submodule update --init --recursive

    cmake -S "$sd" -B "$sd/build" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_COMPILER=gcc-12 \
        -DCMAKE_CXX_COMPILER=g++-12 \
        -DCMAKE_CUDA_HOST_COMPILER="$(command -v g++-12)" \
        -DCMAKE_CUDA_COMPILER="$CUDA_HOME/bin/nvcc" \
        -DCUDAToolkit_ROOT="$CUDA_HOME" \
        -DCMAKE_CUDA_ARCHITECTURES=86 \
        -DSD_CUDA=ON \
        -DSD_BUILD_SHARED_LIBS=ON \
        -DSD_BUILD_SHARED_GGML_LIB=OFF \
        -DSD_BUILD_EXAMPLES=OFF \
        -DSD_WEBP=OFF \
        -DSD_WEBM=OFF \
        -DCMAKE_INSTALL_PREFIX="$INSTALL_FOLDER" \
        -DCMAKE_INSTALL_LIBDIR=lib \
        -DCMAKE_INSTALL_RPATH="$CUDA_HOME/lib64"

    cmake --build "$sd/build" -j "$JOBS"
    cmake --install "$sd/build"

    if [[ ! -s "$INSTALL_FOLDER/lib/libstable-diffusion.so" ||
          ! -s "$INSTALL_FOLDER/include/stable-diffusion.h" ]]; then
        echo "ERROR: stable-diffusion.cpp installation is incomplete." >&2
        exit 1
    fi
}

# HTTP server: pinned, header-only, installed inside this project.
install_cpp_httplib_if_missing() {
    local version="0.62.0"
    local header="$INSTALL_FOLDER/include/httplib.h"
    local marker='^[[:space:]]*#[[:space:]]*define[[:space:]]+CPPHTTPLIB_VERSION[[:space:]]+"0\.62\.0"'

    if [[ -s "$header" ]] && grep -Eq "$marker" "$header"; then
        echo "[✔] cpp-httplib v$version is already installed."
        return
    fi

    echo "[Installing] cpp-httplib v$version"
    mkdir -p "$(dirname "$header")"

    (
        local tmp
        tmp="$(mktemp "$header.XXXXXX")"
        trap 'rm -f "$tmp"' EXIT

        curl -fsSL --retry 3 \
            "https://raw.githubusercontent.com/yhirose/cpp-httplib/v$version/httplib.h" \
            -o "$tmp"

        grep -Eq "$marker" "$tmp"
        chmod 0644 "$tmp"
        mv -f "$tmp" "$header"
    )
}

# JSON: official single header, verified against the release SHA-256.
install_nlohmann_json_if_missing() {
    local version="3.12.0"
    local header="$INSTALL_FOLDER/include/nlohmann/json.hpp"
    local checksum="aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63"

    if [[ -s "$header" ]] &&
        printf '%s  %s\n' "$checksum" "$header" | sha256sum -c --status -; then
        echo "[✔] nlohmann/json v$version is already installed."
        return
    fi

    echo "[Installing] nlohmann/json v$version"
    mkdir -p "$(dirname "$header")"

    (
        local tmp
        tmp="$(mktemp "$header.XXXXXX")"
        trap 'rm -f "$tmp"' EXIT

        curl -fsSL --retry 3 \
            "https://github.com/nlohmann/json/releases/download/v$version/json.hpp" \
            -o "$tmp"

        printf '%s  %s\n' "$checksum" "$tmp" | sha256sum -c -
        chmod 0644 "$tmp"
        mv -f "$tmp" "$header"
    )
}

install_dependency_packages
install_yt_dlp_if_missing
install_js_runtime_if_missing
install_cuda_if_missing
install_stable_diffusion_if_missing
install_cpp_httplib_if_missing
install_nlohmann_json_if_missing

echo
echo "All image generation, video processing and web server dependencies are ready."
