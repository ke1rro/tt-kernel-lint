#!/bin/sh
# Rebuild the annotated headers. usage: derive.sh [JOBS]
# With JOBS, the SFPU contracts are first derived again from the corpus, starting from headers without them.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../../.." && pwd)
environment=/home/user/ttkl-env
export TTKL_SFPI_ROOT="${TTKL_SFPI_ROOT:-$environment/sfpi-7.90.0/sfpi}"
cd "$here"
attach() {
    python3 attach.py "$environment/tt-metal" "$1" "$environment/overlay-run/$1" ${2:+"$2"}
}
rebuild() {
    contracts="contracts/sfpu_$1.json"
    if [ -n "${3:-}" ]; then
        attach "$2"
        python3 constants.py "$environment/tmp/constants-$1.json" "$1" --jobs "$3"
        python3 derive.py "$environment/tmp/constants-$1.json" "$1" "$contracts"
    fi
    attach "$2" "$contracts"
    python3 attach.py "$root/tt-metal" "$2" "$environment/overlay/$2" "$contracts"
    python3 attach.py "$environment/tt-metal" "$2" "$environment/overlay-published/$2" "$contracts" --as-published
}
rebuild wh wormhole "${1:-}" &
first=$!
rebuild bh blackhole "${1:-}"
wait "$first"
