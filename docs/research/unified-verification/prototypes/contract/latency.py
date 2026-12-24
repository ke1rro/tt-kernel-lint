"""Time the static contract backend and the current checker on single contexts.

usage: latency.py OUT.json [--contexts N]

Takes Wormhole TTNN programs with one compute kernel variant, one process at a time.
Times come from ../corpus/measure.cpp (fenced steady_clock around fork and wait4).
"""

import argparse
import collections
import json
import os
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ENVIRONMENT = Path("/home/user/ttkl-env")
ROOT = HERE.parents[4]


def measure(command):
    with tempfile.NamedTemporaryFile() as log:
        child = subprocess.run(
            [ENVIRONMENT / "bin/measure", log.name, *map(str, command)],
            capture_output=True,
            text=True,
            check=True,
        )
    result = json.loads(child.stdout)
    return {
        "seconds": result["seconds"],
        "mebibytes": result["max_rss_kib"] / 1024,
        "exit": result["exit"],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument("--contexts", type=int, default=24)
    args = parser.parse_args()
    groups = collections.defaultdict(list)
    for entry in json.loads((HERE.parent / "corpus/manifest.json").read_text()):
        if entry["arch"] == "wh" and "ttnn-" in entry["log"]:
            groups[entry["log"], entry["role"]].append(entry["kernel"])
    single = sorted(key for key, kernels in groups.items() if len(kernels) == 1)
    chosen = single[:: max(1, len(single) // args.contexts)][: args.contexts]
    overlay = ENVIRONMENT / "overlay-run/wormhole/overlay.tsv"
    rows = []
    for log, role in chosen:
        contract = [
            ENVIRONMENT / "uv-build/uvc",
            "--jit-log",
            log,
            "--role",
            role,
            f"-I{HERE / 'lowering'}",
            f"-I{HERE / 'include'}",
            f"--overlay={overlay}",
        ]
        current = [ROOT / "build/tt-init-check", "--input-log", log, "--role", role]
        rows.append(
            {
                "log": Path(log).stem,
                "role": role,
                "contract": measure(contract),
                "current": measure(current),
            }
        )
    args.out.write_text(json.dumps(rows, indent=1) + "\n")
    for tool in ("contract", "current"):
        for unit in ("seconds", "mebibytes"):
            values = [row[tool][unit] for row in rows]
            print(
                f"{tool:9} {unit:10} n={len(values)} "
                f"median {statistics.median(values):.2f} max {max(values):.2f}"
            )


if __name__ == "__main__":
    os.environ.setdefault("TTKL_SFPI_ROOT", str(ENVIRONMENT / "sfpi-7.90.0/sfpi"))
    sys.exit(main())
