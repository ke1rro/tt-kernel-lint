#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "$0")" && pwd -P)
captures="$root/tt-kernel-lint-captures"
discover=true
case ${1:-} in
    -h|--help)
        echo "Usage: ./check_kernels.sh [capture-directory|log] [--kernel NAME[/VARIANT]] [--role unpack|math|pack] [-j N]"
        echo "Without an input, replay local pytest and CLI captures. No hardware required."
        echo "Exit codes: 0 clean, 1 findings, 2 failed or no matching contexts."
        exit 0
        ;;
    -*|"")
        shopt -s nullglob
        inputs=("$captures"/pytest.*/capture.log "$captures"/{pytest,cli}.*/compile_commands.json)
        ;;
    *)
        inputs=("$1")
        discover=false
        shift
        ;;
esac

if [[ ! -x "$root/build/ttkl" ]]; then
    echo "Missing build/ttkl. Run cmake --build build --target ttkl" >&2
    exit 2
fi

unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH
mkdir -p "$captures"
results=$(mktemp -d "$captures/replay.XXXXXXXX")
echo "Replay output: $results"
matched=0
status=0
for index in "${!inputs[@]}"; do
    input=${inputs[index]}
    if [[ -d $input || ${input##*/} == compile_commands.json ]]; then
        args=(-p "$input")
    else
        if "$discover" && [[ -r $input ]] && ! grep -Fq 'g++ compile cmd: ' "$input"; then
            echo "Skipping log without compiler commands: $input" >&2
            continue
        fi
        args=(--jit-log "$input")
    fi

    echo
    echo "Input $index: $input"
    prefix="$results/$index"
    printf '%s\n' "$input" >"$prefix.input"
    rc=0
    "$root/build/ttkl" check "${args[@]}" --format=text --warnings-as-errors='' "$@" \
        >"$prefix.out" 2>"$prefix.err" || rc=$?
    if "$discover" && [[ $(<"$prefix.err") == 'error: no compute kernel context matches the input and the filters' ]]; then
        echo "No matching compute contexts"
        continue
    fi

    matched=$((matched + 1))
    cat "$prefix.err" >&2
    cat "$prefix.out"
    if (( rc != 0 )); then
        status=2
    elif (( status == 0 )) && [[ -s $prefix.out ]]; then
        status=1
    fi
done

if (( matched == 0 )); then
    echo "No matching captures. Check the filters or run ./capture_pytest.sh first." >&2
    exit 2
fi
exit "$status"
