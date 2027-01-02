#!/usr/bin/env bash
# Install only the new optional motion dependencies. Does not rebuild FLUX.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DIR="$ROOT/third_party/motion"
PYTHON="${MOTION_PYTHON_BIN:-python3}"
DEVICE="${IMAGE_ENGINE_RAFT_DEVICE:-cuda}"
case "$DEVICE" in
    cuda) INDEX="https://download.pytorch.org/whl/cu124" ;;
    cpu) INDEX="https://download.pytorch.org/whl/cpu" ;;
    *) echo "IMAGE_ENGINE_RAFT_DEVICE must be cuda or cpu" >&2; exit 1 ;;
esac
command -v git >/dev/null
command -v g++ >/dev/null
mkdir -p "$DIR"
if [[ ! -x "$DIR/ebsynth/bin/ebsynth" ]]; then
    echo "[Installing] Upstream EbSynth CPU"
    if [[ ! -d "$DIR/ebsynth/.git" ]]; then
        git clone --depth 1 https://github.com/jamriska/ebsynth.git "$DIR/ebsynth"
    fi
    (cd "$DIR/ebsynth" && mkdir -p bin && bash build-linux-cpu_only.sh)
else
    echo "[OK] EbSynth already installed."
fi
test -x "$DIR/ebsynth/bin/ebsynth"
git -C "$DIR/ebsynth" rev-parse HEAD
if [[ ! -x "$DIR/venv/bin/python" ]]; then
    "$PYTHON" -c 'import sys; assert (3,8) <= sys.version_info[:2] <= (3,12), "Use Python 3.8–3.12 (MOTION_PYTHON_BIN)"'
    "$PYTHON" -m venv "$DIR/venv" || { echo "Please install python3-venv or use a Python 3.8–3.12 installation with venv." >&2; exit 1; }
fi
VENV="$DIR/venv/bin/python"
if ! "$VENV" -c 'import numpy,torch,torchvision; assert torch.__version__.split("+")[0]=="2.4.1"; assert torchvision.__version__.split("+")[0]=="0.19.1"; from torchvision.models.optical_flow import raft_small' >/dev/null 2>&1; then
    echo "[Installing] PyTorch / Torchvision RAFT-Small ($DEVICE)"
    "$VENV" -m pip install --no-cache-dir "numpy<2"
    "$VENV" -m pip install --no-cache-dir --index-url "$INDEX" torch==2.4.1 torchvision==0.19.1
else
    echo "[OK] RAFT dependencies already installed."
fi
# If existing wheels are CPU-only but user explicitly requests CUDA, tell them
# rather than silently using CPU or uninstalling their environment.
"$VENV" "$ROOT/tools/raft_worker.py" --device "$DEVICE" --cache "$DIR/torch_cache" --check
echo "RAFT and EbSynth ready."
