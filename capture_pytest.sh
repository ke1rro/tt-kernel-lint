#!/usr/bin/env bash
set -euo pipefail

module='^(tests|models|tt-train|tt_metal|ttnn)/.+[.]py'
node="${module}::.+"
if [[ $# == 2 && $1 == --collect-only && $2 =~ ${module}$ ]]; then
    collect=true
elif [[ $# == 1 && $1 =~ $node ]]; then
    collect=false
    mode=(capture)
elif [[ $# == 2 && $1 == --check && $2 =~ $node ]]; then
    collect=false
    mode=()
    shift
else
    echo "Usage: [TTKL_METAL_ROOT=path] ./capture_pytest.sh --collect-only tests/.../test_file.py" >&2
    echo "       [TTKL_METAL_ROOT=path] ./capture_pytest.sh [--check] 'tests/.../test_file.py::test_name[parameters]'" >&2
    exit 2
fi

root=$(cd "$(dirname "$0")" && pwd -P)
cd "${TTKL_METAL_ROOT:-$root/tt-metal}"
export TT_METAL_HOME="$PWD" TT_METAL_RUNTIME_ROOT="$PWD"
export PYTHONPATH="$PWD/ttnn:$PWD${PYTHONPATH:+:$PYTHONPATH}"
unset LD_LIBRARY_PATH TT_METAL_SIMULATOR CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH

pytest=(python3 -B -m pytest -o 'addopts=--import-mode=importlib' -p no:cacheprovider)
if "$collect"; then
    exec "${pytest[@]}" --collect-only -q "$2"
fi

if [[ ! -x "$root/build/ttkl" ]]; then
    echo "Missing build/ttkl. Run cmake --build build --target ttkl" >&2
    exit 2
fi
python3 "$root/scripts/check_sfpi.py" --metal-root "$PWD"
mkdir -p "$root/tt-kernel-lint-captures"
capture=$(mktemp -d "$root/tt-kernel-lint-captures/pytest.XXXXXXXX")
echo "Capture: $capture"
printf '%s\n' "$1" > "$capture/nodeid"
git rev-parse HEAD > "$capture/revision"
exec "$root/build/ttkl" "${mode[@]}" -o "$capture" -- "${pytest[@]}" -s -v -ra "$1"
