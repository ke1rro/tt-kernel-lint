#!/usr/bin/env bash
set -euo pipefail

if [[ $# == 2 && $1 == --collect-only && $2 == tests/*.py ]]; then
    collect=true
elif [[ $# == 1 && $1 == tests/*.py::?* ]]; then
    collect=false
else
    echo "Usage: [TTKL_METAL_ROOT=path] ./capture_pytest.sh --collect-only tests/.../test_file.py" >&2
    echo "       [TTKL_METAL_ROOT=path] ./capture_pytest.sh 'tests/.../test_file.py::test_name[parameters]'" >&2
    exit 2
fi

root=$(cd "$(dirname "$0")" && pwd -P)
cd "${TTKL_METAL_ROOT:-$root/tt-metal}"
export TT_METAL_HOME="$PWD" TT_METAL_RUNTIME_ROOT="$PWD"
export PYTHONPATH="$PWD/ttnn:$PWD${PYTHONPATH:+:$PYTHONPATH}"
unset LD_LIBRARY_PATH TT_METAL_SIMULATOR TT_METAL_JIT_SERVER_ENABLE TT_METAL_CCACHE_KERNEL_SUPPORT
export TT_METAL_FORCE_JIT_COMPILE=1 TT_METAL_LOG_KERNELS_COMPILE_COMMANDS=1
export TT_LOGGER_LEVEL=info CCACHE_DISABLE=1

pytest=(python3 -B -m pytest -o 'addopts=--import-mode=importlib' -p no:cacheprovider)
if "$collect"; then
    exec "${pytest[@]}" --collect-only -q "$2"
fi

python3 "$root/scripts/check_sfpi.py" --metal-root "$PWD"
mkdir -p "$root/tt-kernel-lint-captures"
capture=$(mktemp -d "$root/tt-kernel-lint-captures/pytest.XXXXXXXX")
export TT_METAL_CACHE="$capture/cache"
mkdir "$TT_METAL_CACHE"
echo "Capture: $capture/capture.log"
printf '%s\n' "$1" > "$capture/nodeid"
git rev-parse HEAD > "$capture/revision"
"${pytest[@]}" -s -v -ra "$1" 2>&1 |
    tee "$capture/capture.log" || {
        status=("${PIPESTATUS[@]}")
        exit "$(( status[0] != 0 ? status[0] : status[1] ))"
    }
