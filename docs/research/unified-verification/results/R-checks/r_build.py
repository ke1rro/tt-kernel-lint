"""Build and run one kernel file with the unmodified solver and monitor of a prototype.

usage: r_build.py KERNELS.cpp [--prototype DIR] [--opt=-O2] [--role N] [--out FILE]
       [--check]

Every hook is compared by source line. A line is unsound when the monitor reports it on
some input although the solver has no open or violated state there. --prototype selects
another copy of prototypes/contract than the one in this tree. With --check the exit
status is 1 if any line is unsound.
"""

import argparse
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROTOTYPE = HERE.parents[1] / "prototypes/contract"
SANITIZER = Path("/home/user/ttkl-env/tt-metal/tt_metal/tt-llk/tools/include")
SCRATCH = Path("/home/user/ttkl-env/tmp/review")
FRONTEND = ("main", "lowering", "profiles")


def run(*command):
    return subprocess.run(
        [str(part) for part in command], check=True, capture_output=True, text=True
    ).stdout


def llvm_flags(*options):
    flags = run("llvm-config-20", *options).split()
    return [flag for flag in flags if not re.match(r"-std=|-fno-exceptions", flag)]


def scratch(prototype, name):
    """Path of a temporary file that runs with another prototype do not touch."""
    key = hashlib.sha256(str(prototype).encode()).hexdigest()[:8]
    directory = SCRATCH / key
    directory.mkdir(parents=True, exist_ok=True)
    return directory / name


def probe(prototype):
    binary = scratch(prototype, "r_probe")
    sources = [
        HERE / "r_probe.cpp",
        *(f for f in prototype.glob("static/*.cpp") if f.stem not in FRONTEND),
    ]
    newest = max(f.stat().st_mtime for f in [*sources, *prototype.rglob("*.hpp")])
    if not binary.exists() or binary.stat().st_mtime < newest:
        run(
            "clang++-20",
            "-std=c++20",
            "-O2",
            f"-I{prototype / 'static'}",
            f"-I{prototype / 'include'}",
            f"-I{SANITIZER}",
            *sources,
            "-o",
            binary,
            *llvm_flags("--cxxflags"),
            *llvm_flags("--ldflags", "--libs"),
        )
    return binary


def analyze(source, prototype=PROTOTYPE, opt="-O2", role=1):
    stem = scratch(prototype, f"{source.stem}{opt}")
    flags = ["-std=c++20", opt, "-g", "-w", f"-DCOMPILE_FOR_TRISC={role}", f"-I{HERE}"]
    includes = [f"-I{prototype / 'include'}", f"-I{SANITIZER}"]
    run(
        "clang++-20",
        *flags,
        f"-I{prototype / 'lowering'}",
        *includes,
        "-S",
        "-emit-llvm",
        source,
        "-o",
        f"{stem}.ll",
    )
    run(
        "clang++-20",
        *flags,
        "-DLLK_SAN_ENABLE",
        f"-I{prototype / 'monitor'}",
        *includes,
        source,
        "-o",
        f"{stem}.monitor",
    )
    static = json.loads(run(probe(prototype), f"{stem}.ll"))
    monitor = json.loads(run(f"{stem}.monitor"))
    return static, monitor


def compare(static, monitor):
    """Return per kernel the lines on which the two backends contradict each other."""
    result = {}
    for kernel, entry in static.items():
        lines = {}
        for site in entry["sites"]:
            total = lines.setdefault(site["line"], [0, 0, 0])
            for i, key in enumerate(("satisfied", "violated", "undecided")):
                total[i] += site[key]
        observed = monitor.get(kernel, {"reported": {}, "undecided": {}})
        unsound = {
            line: {"static": lines.get(int(line), [0, 0, 0]), "monitor": count}
            for line, count in observed["reported"].items()
            if sum(lines.get(int(line), [0, 0, 0])[1:]) == 0
        }
        alarms = {
            line: {"static": total}
            for line, total in lines.items()
            if total[1] and not total[0] and not total[2]
            if str(line) not in observed["reported"]
        }
        result[kernel] = {"unsound": unsound, "definite_but_not_observed": alarms}
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--prototype", type=Path, default=PROTOTYPE)
    parser.add_argument("--opt", default="-O2")
    parser.add_argument("--role", type=int, default=1)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    static, monitor = analyze(
        args.source.resolve(), args.prototype.resolve(), args.opt, args.role
    )
    verdict = compare(static, monitor)
    if args.out:
        output = {"comparison": verdict, "static": static, "monitor": monitor}
        args.out.write_text(json.dumps(output, indent=1) + "\n")
    for kernel, entry in verdict.items():
        extra = {k: static[kernel][k] for k in ("gaps", "opaque_calls", "transfers")}
        extra["ms"] = round(static[kernel]["seconds"] * 1e3, 1)
        print(kernel, json.dumps(entry), json.dumps(extra))
    return int(args.check and any(entry["unsound"] for entry in verdict.values()))


if __name__ == "__main__":
    sys.exit(main())
