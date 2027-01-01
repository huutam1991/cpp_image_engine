#!/usr/bin/env bash

# Run cmd to download model to D disk: MODEL_DIR=/mnt/d/ai_models bash download_models.sh

set -euo pipefail
cd "$(dirname "$(realpath "${BASH_SOURCE[0]}")")"

MODEL_DIR="${MODEL_DIR:-$PWD/models}"
mkdir -p "$MODEL_DIR"/{diffusion_models,text_encoders,vae}

download() {
    local repo="$1" filename="$2" dest="$3"
    shift 3

    if [[ -s "$dest" ]]; then
        echo "[Cached] $dest"
        return
    fi

    echo "[Downloading] $filename"
    curl --fail --location --retry 3 --continue-at - \
        --output "$dest.part" "$@" \
        "https://huggingface.co/$repo/resolve/main/$filename"
    [[ -s "$dest.part" ]]
    mv "$dest.part" "$dest"
}

# FLUX 3 Image Klein Distilled (Q4_K, not Base).
download leejet/flux-3-image-klein-GGUF \
    flux3-image-klein-Q4_K.gguf \
    "$MODEL_DIR/diffusion_models/flux3-image-klein-Q4_K.gguf"

# Qwen3-VL 4B text encoder, as used by stable-diffusion.cpp.
download Qwen/Qwen3-VL-4B-Instruct-GGUF \
    Qwen3VL-4B-Instruct-Q4_K_M.gguf \
    "$MODEL_DIR/text_encoders/Qwen3VL-4B-Instruct-Q4_K_M.gguf"

# Official VAE. Accept the model license at:
# https://huggingface.co/black-forest-labs/flux-3-image-klein
VAE="$MODEL_DIR/vae/flux2_ae.safetensors"
if [[ ! -s "$VAE" ]]; then
    TOKEN_FILE="${HF_HOME:-${XDG_CACHE_HOME:-$HOME/.cache}/huggingface}/token"
    if [[ -z "${HF_TOKEN:-}" && -r "$TOKEN_FILE" ]]; then
        HF_TOKEN="$(cat "$TOKEN_FILE")"
    fi
    if [[ -z "${HF_TOKEN:-}" ]]; then
        echo "Accept the FLUX model license on Hugging Face first."
        read -rsp "Hugging Face read token: " HF_TOKEN
        echo
    fi
    : "${HF_TOKEN:?A Hugging Face read token is required for the official VAE}"

    download black-forest-labs/flux-3-image-klein ae.safetensors "$VAE" \
        --header "Authorization: Bearer $HF_TOKEN"
fi

echo "FLUX 3 Image Klein models ready:"
du -h "$MODEL_DIR/diffusion_models/flux3-image-klein-Q4_K.gguf" \
      "$MODEL_DIR/text_encoders/Qwen3VL-4B-Instruct-Q4_K_M.gguf" "$VAE"
