#!/bin/bash
# Dev run: incremental build in build/ and launch the binary straight from there.
# Does not touch the installed app (use ./install-local.sh for that).
#
#   ./start.sh             build (incremental) and run
#   ./start.sh --no-build  just run the existing build/plumterm
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="$ROOT/build"

if [[ "${1:-}" != "--no-build" ]]; then
    [[ -f "$BUILD_DIR/build.ninja" ]] || cmake -S "$ROOT" -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Debug
    cmake --build "$BUILD_DIR" --target plumterm
fi

exec "$BUILD_DIR/plumterm"
