"""Run kernel source variants through the static contract backend and the current
checker.

usage: evaluate.py CASES.py OUT.json [--uvc PATH] [--jobs N] [--only SUBSTRING]

CASES.py defines `cases(source)`, which yields (name, kernel source) pairs derived from
the add_compute example.
TTKL_SFPI_ROOT must name the pinned SFPI installation.
"""

import argparse
import concurrent.futures
import importlib.util
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[4]
ROLES = ("unpack", "math", "pack")


def load(path):
    spec = importlib.util.spec_from_file_location(path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def run_contract(uvc, log, role, extra):
    includes = [f"-I{HERE / name}" for name in ("lowering", "include")]
    command = [uvc, "--jit-log", log, "--role", role, *includes, *extra]
    child = subprocess.run(command, capture_output=True, text=True)
    if child.returncode != 0:
        return {"error": child.stderr.strip()[-600:]}
    return json.loads(child.stdout)


def run_current(log, role):
    command = [ROOT / "build/tt-init-check", "--input-log", log, "--role", role]
    child = subprocess.run(command, capture_output=True, text=True)
    lines = (child.stdout + child.stderr).splitlines()
    kinds = (
        "definite initializer violation",
        "possible initializer violation",
        "incomplete analysis",
    )
    return {
        "exit": child.returncode,
        "counts": {kind: sum(kind in line for line in lines) for kind in kinds},
        "messages": [
            re.sub(r"^.*/", "", line)
            for line in lines
            if any(kind in line for kind in kinds)
        ],
    }


def describe(site):
    return (
        f"{site['kind']} {site.get('operation', '')} {site['verdict']} "
        f"{site['clause']}:{site['slot']} "
        f"expected={site['expected']} actual={site['actual']}"
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cases", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--uvc", default="/home/user/ttkl-env/uv-build/uvc")
    parser.add_argument("--jobs", type=int, default=24)
    parser.add_argument("--only", default="")
    parser.add_argument("--uvc-arg", action="append", default=[])
    args = parser.parse_args()

    probe = load(ROOT / "docs/probe.py")
    source = (ROOT / "example_kernel/device/compute/add_compute.cpp").read_text()
    results = {}
    executor = concurrent.futures.ThreadPoolExecutor
    with tempfile.TemporaryDirectory() as directory, executor(args.jobs) as pool:
        futures = {}
        for name, text in load(args.cases).cases(source):
            if args.only not in name:
                continue
            log = probe.fixture(ROOT, Path(directory) / name, text)
            for role in ROLES:
                futures[
                    pool.submit(run_contract, args.uvc, log, role, args.uvc_arg)
                ] = (name, role, "contract")
                futures[pool.submit(run_current, log, role)] = (name, role, "current")
        for future in concurrent.futures.as_completed(futures):
            name, role, tool = futures[future]
            results.setdefault(name, {}).setdefault(role, {})[tool] = future.result()
    ordered = {
        name: {role: results[name][role] for role in ROLES} for name in sorted(results)
    }
    args.out.write_text(json.dumps(ordered, indent=1) + "\n")
    labels = getattr(load(args.cases), "LABELS", {})
    wrong, open_threads = 0, 0
    for name, roles in ordered.items():
        for role, tools in roles.items():
            contract, current = tools["contract"], tools["current"]
            sites = contract.get("sites", [])
            violated = [
                describe(site)
                for site in sites
                if site["verdict"].startswith("violated")
            ]
            verdict = "violated" if violated else "ok"
            expected = labels.get(name, {}).get(role, "ok")
            agrees = not labels or ("error" not in contract and verdict == expected)
            wrong += not agrees
            undecided = sum(site["verdict"] == "undecided" for site in sites)
            open_threads += verdict == "ok" and undecided != 0
            counts = list(current["counts"].values())
            if violated or any(counts) or "error" in contract or not agrees:
                print(
                    f"{'  ' if agrees else '!!'} {name:26} {role:6} "
                    f"current(def,pos,inc)={counts} "
                    f"undecided={undecided} {contract.get('error', violated)}"
                )
    if labels:
        print(
            f"{len(ordered) * len(ROLES)} threads, {wrong} differ from the labels, "
            f"{open_threads} without a violation have undecided checks"
        )


if __name__ == "__main__":
    sys.exit(main())
