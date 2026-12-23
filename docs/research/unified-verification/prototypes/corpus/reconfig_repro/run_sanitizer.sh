#!/usr/bin/env bash
# Runs the reconfiguration cases with the existing LLK Sanitizer. usage: run_sanitizer.sh wh|bh|card
#   print   sanitizer reporting through device print, all 32 configurations
#   assert  sanitizer reporting through LLK_ASSERT, configuration 0
#   plain   LLK_ASSERT without the sanitizer, configuration 0 (control: other asserts must stay silent)
set -u
here=$(cd "$(dirname "$0")" && pwd)
env=/home/user/ttkl-env
out=$env/runs/t3san
arch=$1
launch() { # name kernel blocks configuration settings...
    local name=$arch-$1 kernel=$2 blocks=$3 config=$4
    shift 4
    rm -f "$out/$name.dprint"
    python3 "$here/../run.py" "$name" "$arch" --timeout 600 --out "$out" "$@" -- \
        "$env/bin/reconfig_repro_v2" "$here/kernels" "reconfig_$kernel.cpp" "$blocks" "$config"
}
san=(--set TT_METAL_LLK_SANITIZER=1)
background() { if [ "$arch" = card ]; then "$@"; else "$@" & fi; }
for case in "upstream 1" "upstream 2" "fixed 2" "unpack_fixed 2" "both_fixed 2"; do
    read -r kernel blocks <<<"$case"
    background launch "print-$kernel-$blocks" "$kernel" "$blocks" all "${san[@]}" --set TT_METAL_DPRINT_CORES=all \
        --set "TT_METAL_DPRINT_FILE=$out/$arch-print-$kernel-$blocks.dprint"
    if [ "$arch" != card ]; then
        launch "assert-$kernel-$blocks" "$kernel" "$blocks" 0 "${san[@]}" --set TT_METAL_LLK_ASSERTS=1 &
        launch "plain-$kernel-$blocks" "$kernel" "$blocks" 0 --set TT_METAL_LLK_ASSERTS=1 &
    fi
done
wait
