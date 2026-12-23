#!/usr/bin/env bash
# Checks that the tracing simulator behaves like the unpatched one. usage: verify_sim.sh
#   example_kernel must pass on both, and reconfig_repro (32 configurations, distinct values) must print the same
#   JSON, which contains a hash of every output word. The simulated clock at exit must also be equal.
set -u
here=$(cd "$(dirname "$0")" && pwd)
env=/home/user/ttkl-env
out=$env/runs/t2
kernels=$here/../corpus/reconfig_repro/kernels
for arch in wh bh; do
    for kind in plain trace; do
        flag=(); if [ "$kind" = trace ]; then flag=(--trace); fi
        python3 "$here/../corpus/run.py" "$arch-$kind-example" "$arch" "${flag[@]}" --out "$out" -- "$env/bin/example_kernel" &
        python3 "$here/../corpus/run.py" "$arch-$kind-repro" "$arch" "${flag[@]}" --out "$out" -- \
            "$env/bin/reconfig_repro_v2" "$kernels" reconfig_upstream.cpp 2 all distinct &
    done
done
wait
json() { grep '^{' "$out/$1.log"; }
clock() { grep -oE '^\[[0-9]+\] [0-9.]+ seconds' "$out/$1.log" | tail -1 | grep -oE '^\[[0-9]+\]'; }
status=0
for arch in wh bh; do
    for kind in plain trace; do
        grep -q 'Passed!' "$out/$arch-$kind-example.log" || { echo "$arch $kind example_kernel FAILED"; status=1; }
    done
    if [ "$(json $arch-plain-repro)" = "$(json $arch-trace-repro)" ] && [ "$(json $arch-plain-repro | wc -l)" = 32 ]; then
        echo "$arch: 32 configurations identical"
    else
        echo "$arch: OUTPUTS DIFFER"; status=1
    fi
    for program in example repro; do
        echo "$arch $program clock: plain $(clock $arch-plain-$program) trace $(clock $arch-trace-$program)"
        [ "$(clock $arch-plain-$program)" = "$(clock $arch-trace-$program)" ] || status=1
    done
done
exit $status
