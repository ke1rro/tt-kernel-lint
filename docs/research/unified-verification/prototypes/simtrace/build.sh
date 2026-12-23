#!/usr/bin/env bash
# Builds the unpatched and the tracing simulator from a clean checkout of the pinned ttsim revision.
# usage: build.sh     results: /home/user/ttkl-env/simbuild/{plain,trace}/src/_out/{wh,bh}/libttsim.so
# Each tree is built aside and replaces the previous one only after a successful build.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
env=/home/user/ttkl-env
revision=3006b5c085b6d09e825ff8bacde4085e3cd61676
descriptors=$env/tt-metal/tt_metal/soc_descriptors
for kind in plain trace; do
    tree=$env/simbuild/clean-$kind
    rm -rf "$tree"
    git clone -q "$env/ttsim-src" "$tree"
    git -C "$tree" checkout -q "$revision"
    if [ "$kind" = trace ]; then git -C "$tree" apply "$here/ttsim-trace.patch"; fi
    (cd "$tree" && python3 make.py src/_out/wh/libttsim.so src/_out/bh/libttsim.so) >"$env/log/ttsim-$kind.log" 2>&1 ||
        { tail -20 "$env/log/ttsim-$kind.log"; echo "build of $kind failed"; exit 1; }
    cp "$descriptors/wormhole_b0_80_arch.yaml" "$tree/src/_out/wh/soc_descriptor.yaml"
    cp "$descriptors/blackhole_140_arch.yaml" "$tree/src/_out/bh/soc_descriptor.yaml"
    if [ -d "$env/simbuild/$kind" ]; then
        rm -rf "$env/simbuild/previous-$kind"
        mv "$env/simbuild/$kind" "$env/simbuild/previous-$kind"
    fi
    mv "$tree" "$env/simbuild/$kind"
    sha256sum "$env/simbuild/$kind"/src/_out/{wh,bh}/libttsim.so
done
