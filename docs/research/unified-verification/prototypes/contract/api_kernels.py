"""Run the correct Compute API kernels of Track A through the static contract backend.

usage: api_kernels.py OUT.json [--uvc PATH] [--jobs N] [--uvc-arg ARG]...

The kernels, operand pairs and buffer descriptors are those of
results/A-tools/run_api_kernels.py, for Wormhole. They have no buffer or DST calls, so
only the clauses that the LLK Sanitizer also has are compared. Every report on a kernel
with a supported shape is a false alarm.
"""

import argparse
import concurrent.futures
import json
import os
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
RESULTS = HERE.parents[1] / "results"
sys.path.insert(0, str(RESULTS / "A-tools"))

import evaluate  # noqa: E402
import run_api_kernels as api  # noqa: E402
import trisc_build  # noqa: E402

CLAUSES = {"seat", "field", "snapshot", "teardown", "live"}


def source(steps):
    includes = [f'#include "api/compute/{header}"' for header in api.HEADERS]
    return "\n".join([*includes, "void kernel_main() {", *steps, "}", ""])


def reports(result):
    return sorted(
        f"{site['clause']}:{site['slot']}:{site['verdict']}"
        for site in result.get("sites", [])
        if site["clause"] in CLAUSES
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument("--uvc", default="/home/user/ttkl-env/uv-build/uvc")
    parser.add_argument("--jobs", type=int, default=24)
    parser.add_argument("--uvc-arg", action="append", default=[])
    args = parser.parse_args()
    probe = evaluate.load(evaluate.ROOT / "docs/probe.py")
    recorded = {
        (row["thread"], row["kernel"], row["operands"]): row["sanitizer"]
        for row in json.loads((RESULTS / "A-api-kernels.json").read_text())
        if row["arch"] == "wormhole"
    }
    jobs, rows = {}, []
    executor = concurrent.futures.ThreadPoolExecutor
    with tempfile.TemporaryDirectory() as directory, executor(args.jobs) as pool:
        for name, steps in api.KERNELS.items():
            for pair, (a, b) in api.PAIRS.items():
                if name in api.SINGLE_INPUT and pair != "same_format":
                    continue
                numbers = {"a": api.CB[a], "b": api.CB[b], "o": api.CB["base"]}
                text = source([step.format(**numbers) for step in steps])
                log = probe.fixture(
                    evaluate.ROOT, Path(directory) / f"{name}-{pair}", text
                )
                for path in log.parent.rglob("chlkc_descriptors.h"):
                    path.write_text(trisc_build.descriptors(False, False))
                for role in evaluate.ROLES:
                    job = pool.submit(
                        evaluate.run_contract, args.uvc, log, role, args.uvc_arg
                    )
                    jobs[job] = (role, name, pair)
        for job in concurrent.futures.as_completed(jobs):
            role, name, pair = jobs[job]
            result = job.result()
            rows.append(
                {
                    "thread": role,
                    "kernel": name,
                    "operands": pair,
                    "static": reports(result),
                    "error": result.get("error"),
                    "sanitizer": recorded[role, name, pair],
                }
            )
    rows.sort(key=lambda row: (row["kernel"], row["operands"], row["thread"]))
    args.out.write_text(json.dumps(rows, indent=1) + "\n")
    print(
        f"{len(rows)} threads, {sum(row['error'] is not None for row in rows)} errors, "
        f"{sum(bool(row['static']) for row in rows)} with static reports, "
        f"{sum(bool(row['sanitizer']) for row in rows)} with sanitizer reports"
    )
    for row in rows:
        if row["static"] or row["sanitizer"] or row["error"]:
            print(json.dumps(row)[:400])


if __name__ == "__main__":
    os.environ.setdefault("TTKL_SFPI_ROOT", "/home/user/ttkl-env/sfpi-7.90.0/sfpi")
    main()
