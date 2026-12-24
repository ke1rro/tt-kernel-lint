#!/usr/bin/env bash
# Builds the device runner against the pinned TT-Metal build, and the tool that prints the layout of the monitor region.
# Usage: build_runner.sh OUTPUT_DIR
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
metal="${TTKL_ENV:-/home/user/ttkl-env}/tt-metal"
python3 -I "$here/../../corpus/build_host.py" "$here/runner.cpp" "$1/runner" "-I$metal/tt_metal" "-I$metal/tt_metal/hw/inc" \
    "-I$metal/build_Release/tt_metal/llrt/hal/codegen" "-I$metal/build_Release/tt_metal/impl"
g++ -std=c++20 "-I$here/../include" "-I$metal/tt_metal/tt-llk/tools/include" "$here/layout.cpp" -o "$1/layout"
