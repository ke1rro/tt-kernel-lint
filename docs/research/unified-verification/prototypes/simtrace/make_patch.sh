#!/usr/bin/env bash
# Writes ttsim-trace.patch from the working tree of the tracing simulator. New files are included.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
tree=/home/user/ttkl-env/simbuild/trace
git -C "$tree" add --intent-to-add src/trace.cpp src/trace.h
git -C "$tree" diff >"$here/ttsim-trace.patch"
grep -q '^+++ b/src/trace.cpp' "$here/ttsim-trace.patch"
wc -l "$here/ttsim-trace.patch"
