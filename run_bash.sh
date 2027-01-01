#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$(realpath "${BASH_SOURCE[0]}")")"

export LD_LIBRARY_PATH="$PWD/third_party/install/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

APP=./image_generation_cpp
if [[ "${DEBUG:-0}" == "1" ]]; then
    APP=./image_generation_cpp_debug
fi

if [[ ! -x "$APP" ]]; then
    echo "Build the application first: $APP" >&2
    exit 1
fi

ulimit -c unlimited || true
exec "$APP" "$@"
