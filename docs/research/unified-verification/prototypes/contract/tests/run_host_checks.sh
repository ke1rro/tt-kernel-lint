#!/usr/bin/env bash
# Builds and runs the host checks. Usage: run_host_checks.sh RESULTS_DIR [SEEDS]
#   parity     upstream sanitizer against the monitor with the upstream policy
#   exact      static domain against the monitor on constants
#   abstract   the same with random loss of information; every decided verdict must hold
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
environment="${TTKL_ENV:-/home/user/ttkl-env}"
sanitizer="$environment/tt-metal/tt_metal/tt-llk/tools/include"
format="$environment/tt-metal/build_Release/include"
out="$environment/uv-build/host"
mkdir -p "$1"
results="$(realpath "$1")"
seeds="${2:-6400}"
mkdir -p "$out"
cd "$here/.."
kernel=(clang++-20 -std=c++17 -O2 -DLLK_SAN_ENABLE -DCOMPILE_FOR_TRISC=0)
"${kernel[@]}" -DDEBUG_PRINT_ENABLED -DLLK_SAN_SETTING_HOST_DEPS=1 -I"$sanitizer" -isystem "$format" tests/lifecycle_trace.cpp -o "$out/trace_san" &
"${kernel[@]}" -DTTC_MONITOR -DTTC_CLAUSE_MASK=0x1a -Imonitor -Iinclude -I"$sanitizer" tests/lifecycle_trace.cpp -o "$out/trace_mon" &
"${kernel[@]}" -DTTC_MONITOR -DTTC_EXTENDED -Imonitor -Iinclude -I"$sanitizer" tests/lifecycle_trace.cpp -o "$out/trace_ext" &
read -ra flags <<< "$(llvm-config-20 --cxxflags --ldflags --libs | tr '\n' ' ' | sed 's/-std=[^ ]*//;s/-fno-exceptions//')"
clang++-20 -std=c++20 -O2 -Iinclude -I"$sanitizer" tests/static_trace.cpp static/domain.cpp -o "$out/static_trace" "${flags[@]}" &
for job in $(jobs -p); do wait "$job"; done
python3 tests/compare_traces.py "$out/trace_san" "$out/trace_mon" 0 "$seeds" 60 24 > "$results/P-lifecycle-parity.json" &
for mode in exact abstract; do
    "$out/trace_ext" 0 "$seeds" 80 | "$out/static_trace" "$mode" > "$results/P-domain-$mode.json" &
done
for job in $(jobs -p); do wait "$job"; done
cat "$results/P-lifecycle-parity.json" "$results/P-domain-exact.json" "$results/P-domain-abstract.json"
