#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "$0")" && pwd -P)
captures="$root/tt-kernel-lint-captures"
shopt -s nullglob
logs=("$captures"/pytest.*/capture.log)
discover=true
case ${1:-} in
    -h|--help)
        echo "Usage: ./check_kernels.sh [capture.log] [--kernel NAME[/VARIANT]] [--role unpack|math|pack]"
        echo "Without a log, replay all matching local pytest captures. No hardware required."
        echo "Exit codes: 0 clean, 1 findings, 2 failed or no matching contexts."
        exit 0
        ;;
    --*|"") ;;
    *)
        logs=("$1")
        discover=false
        shift
        ;;
esac

for tool in tt-kernel-lint tt-init-check; do
    if [[ ! -x "$root/build/$tool" ]]; then
        echo "Missing build/$tool. Run cmake --build build --target tt-kernel-lint tt-init-check" >&2
        exit 2
    fi
done

unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH
mkdir -p "$captures"
results=$(mktemp -d "$captures/replay.XXXXXXXX")
echo "Replay output: $results"
matched=0
status=0
for index in "${!logs[@]}"; do
    log=${logs[index]}
    if "$discover" && [[ -r $log ]] && ! grep -Fq 'g++ compile cmd: ' "$log"; then
        echo "Skipping log without compiler commands: $log" >&2
        continue
    fi

    echo
    echo "Input $index: $log"
    prefix="$results/$index"
    printf '%s\n' "$log" >"$prefix.input"
    if ! "$root/build/tt-kernel-lint" --jit-log "$log" "$@" 2>"$prefix.frontend.err" | tee "$prefix.frontend.out"; then
        if "$discover" && [[ $(<"$prefix.frontend.err") == 'error: no compute kernel context matches the input and the filters' ]]; then
            echo "No matching compute contexts"
            continue
        fi
        cat "$prefix.frontend.err" >&2
        status=2
    fi

    matched=$((matched + 1))
    rc=0
    "$root/build/tt-init-check" --input-log "$log" "$@" >"$prefix.out" 2>"$prefix.err" || rc=$?
    cat "$prefix.out"
    errors='^tt-init-check:|(^|: )(fatal )?error:'
    if (( rc == 0 )); then
        echo "No initialization findings"
    elif (( rc == 1 )) && grep -q 'initializer violation:' "$prefix.out" &&
        ! grep -Eq "$errors" "$prefix.err"; then
        if (( status == 0 )); then
            status=1
        fi
    else
        echo "Analysis failed for $log" >&2
        grep -E "$errors" "$prefix.err" >&2 || cat "$prefix.err" >&2
        status=2
    fi
done

if (( matched == 0 )); then
    echo "No matching captures. Check the filters or run ./capture_pytest.sh first." >&2
    exit 2
fi
exit "$status"
