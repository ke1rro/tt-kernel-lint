#!/usr/bin/env bash
# Runs the five cases of the reconfiguration defect. usage: run_matrix.sh sim|card
# Simulator cases run in parallel. Card cases run one after another; run.py takes the device lock.
set -u
here=$(cd "$(dirname "$0")" && pwd)
env=/home/user/ttkl-env
cases=("upstream-1 upstream 1" "upstream-2 upstream 2" "upstream-3d upstream 3 distinct" "fixed-2 fixed 2" "fixed-3d fixed 3 distinct")
launch() { # target output-folder case kernel blocks [distinct]
    python3 "$here/../run.py" "$1-$3" "$1" --timeout 150 --out "$env/runs/$2" -- \
        "$env/bin/reconfig_repro_v2" "$here/kernels" "reconfig_$4.cpp" "$5" all ${6:-}
}
for spec in "${cases[@]}"; do
    read -r -a words <<<"$spec"
    if [ "$1" = card ]; then
        launch card t3card "${words[@]}"
    else
        for arch in wh bh; do launch "$arch" t3 "${words[@]}" & done
    fi
done
wait
