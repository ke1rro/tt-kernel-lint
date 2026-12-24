"""Compare solver, monitor and a model of the shared registers on r_registers.cpp.

usage: r_registers.py [--prototype DIR] [--out FILE]

A kernel is unsound when the solver reports nothing although a run reads a register that
another operation loaded.
"""

import argparse
import json
from pathlib import Path

from r_build import HERE, PROTOTYPE, analyze

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--prototype", type=Path, default=PROTOTYPE)
parser.add_argument("--out", type=Path)
args = parser.parse_args()
static, monitor = analyze(HERE / "r_registers.cpp", args.prototype.resolve())
result = {}
for kernel, observed in monitor.items():
    sites = static[kernel]["sites"]
    result[kernel] = {
        "solver_reports": sum(s["violated"] + s["undecided"] > 0 for s in sites),
        "gaps": static[kernel]["gaps"],
        "opaque_calls": static[kernel]["opaque_calls"],
        **observed,
    }
    print(kernel, json.dumps(result[kernel]))
if args.out:
    args.out.write_text(json.dumps(result, indent=1) + "\n")
