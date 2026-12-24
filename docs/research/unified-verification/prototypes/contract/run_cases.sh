#!/usr/bin/env bash
# Evaluates every case file with the window overlay. Usage: run_cases.sh OUT_DIR
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
environment="${TTKL_ENV:-/home/user/ttkl-env}"
export TTKL_SFPI_ROOT="${TTKL_SFPI_ROOT:-$environment/sfpi-7.90.0/sfpi}"
overlay="--uvc-arg=--overlay=$environment/overlay/wormhole/overlay.tsv"
mkdir -p "$1"
for cases in "$here"/cases/{lifecycle,windows,registers}.py; do
    name="$(basename "$cases" .py)"
    python3 "$here/evaluate.py" "$cases" "$1/$name.json" --jobs 32 "$overlay" > "$1/$name.txt" &
done
wait
tail -n 1 "$1"/*.txt
