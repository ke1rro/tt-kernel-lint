#!/usr/bin/env bash
# Runs the corpus with the LLK Sanitizer reporting through device print. usage: sanitize.sh wh|bh
# Reports go to each program's log (TT_METAL_DPRINT_FILE is left unset, so they go to stdout).
set -u
here=$(cd "$(dirname "$0")" && pwd)
python3 "$here/capture.py" "$1" --out "/home/user/ttkl-env/corpus/$1-sanitizer" --no-trace --timeout 1200 \
    --set TT_METAL_LLK_SANITIZER=1 --set TT_METAL_DPRINT_CORES=all
