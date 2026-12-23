#!/usr/bin/env bash
# Runs both case files on both simulators in the given modes, two suites at a time. Usage: run_campaigns.sh OUT_DIR MODE...
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
out="$1"
mkdir -p "$out"
for mode in "${@:2}"; do
    for target in wh bh; do
        python3 "$here/campaign.py" "$here/../cases/windows.py" "$out/windows-$target-$mode.json" "$target" "$mode" --keep "$out/windows-$target-$mode" &
        python3 "$here/campaign.py" "$here/../cases/lifecycle.py" "$out/lifecycle-$target-$mode.json" "$target" "$mode" --keep "$out/lifecycle-$target-$mode" &
    done
    wait
done
