#!/usr/bin/env bash
# Remaining sanitizer jobs, in an order that keeps the timing step alone on the machine.
# usage: run_rest.sh       needs the finished corpus runs of capture.py and sanitize.sh
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
corpus=/home/user/ttkl-env/corpus
while pgrep -f "corpus/capture.py bh" >/dev/null; do sleep 2; done
"$here/reconfig_repro/run_sanitizer.sh" card &
card=$!
python3 "$here/capture.py" wh --suite llk --no-trace --timeout 1200 --out "$corpus/wh-sanitizer" \
    --only llk-LLKMeshDeviceSingleCardFixture-TensixComputeReduceW \
    --only llk-LLKMeshDeviceSingleCardFixture-TensixComputeReduceWMathOnly \
    --set TT_METAL_LLK_SANITIZER=1 --set TT_METAL_DPRINT_CORES=all &
"$here/reconfig_repro/run_sanitizer.sh" wh
"$here/reconfig_repro/run_sanitizer.sh" bh
python3 "$here/overhead.py" run
python3 "$here/overhead.py" report "$root/results/C-sanitizer-overhead.json"
wait $card
wait
python3 "$here/sanitizer_summary.py" "$root/results/C-sanitizer-corpus.json"
echo "load before timing: $(cat /proc/loadavg)"
python3 "$here/rebuild.py" cost "$root/prototypes/corpus/manifest.json" "$root/results/C-sanitizer-build-cost.jsonl"
echo "load after timing: $(cat /proc/loadavg)"
