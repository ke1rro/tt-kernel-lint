#!/usr/bin/env python3
"""Group the ttnn findings of the baseline and look for their cause in the traces.

usage: explain_baseline.py MANIFEST.json FINDINGS.jsonl OUT.json
For each context with findings the trace tells whether the kernel called an LLK init
from outside the compute API (namespace ckernel). tt-init-check models compute API
calls only, so such an init is an effect that it does not see.
"""

import collections
import concurrent.futures
import json
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "simtrace"))
from attribute import attribute  # noqa: E402

LLK_INIT = re.compile(r"(?:^|\s)(llk_\w*init\w*)(<.*>)?\(")
API = re.compile(r"(?:^|\s)ckernel::")
GROUPS = (
    ("A broadcast through chain.inl", re.compile(r"/chain\.inl$")),
    ("B reduce_helpers_compute.inl", re.compile(r"/reduce_helpers_compute\.inl$")),
    (
        "C unary_bcast left initialised, binary_ng",
        re.compile(r"/eltwise_binary\w*bcast\.cpp$"),
    ),
)
ROLES = ("unpack", "math", "pack")


def group_of(finding):
    return next(
        (name for name, path in GROUPS if path.search(finding["file"])), "D other"
    )


def direct_inits(program):
    """Return {(kernel, variant, role): LLK inits called from outside the API}."""
    path = pathlib.Path(f"/home/user/ttkl-env/corpus/wh/{program}.trace")
    result = collections.defaultdict(set)
    if not path.exists():
        return result
    for _, run, stack in attribute(str(path), str(path.with_suffix(".cache"))):
        if run["elf"] is None:
            continue
        kernel, variant = run["elf"].split("/")[-4:-2]
        found = result[kernel, variant, ROLES[run["thread"]]]
        for (inner, _, _), (outer, _, _) in zip(stack, stack[1:]):
            match = LLK_INIT.search(inner)
            if match and "llk_" not in outer and not API.search(outer):
                found.add(match.group(1))
    return result


def main():
    manifest = {
        (entry["kernel"], entry["variant"], entry["role"]): entry
        for entry in json.load(open(sys.argv[1]))
        if entry["arch"] == "wh"
    }
    rows = [json.loads(line) for line in open(sys.argv[2])]
    rows = [row for row in rows if row["findings"] and "ttnn" in row["suite"]]
    programs = sorted(
        {
            pathlib.Path(
                manifest[row["kernel"], row["variant"], row["role"]]["log"]
            ).stem
            for row in rows
        }
    )
    inits = {}
    with concurrent.futures.ProcessPoolExecutor(24) as pool:
        for result in pool.map(direct_inits, programs):
            for key, names in result.items():
                inits.setdefault(key, set()).update(names)
    summary = collections.defaultdict(collections.Counter)
    names = collections.defaultdict(collections.Counter)
    for row in rows:
        key = (row["kernel"], row["variant"], row["role"])
        state = "not executed"
        if key in inits:
            state = "direct LLK init" if inits[key] else "API inits only"
        for finding in row["findings"]:
            group = group_of(finding)
            summary[group]["findings"] += 1
            summary[group][finding["confidence"]] += 1
            summary[group][state] += 1
            names[group].update(inits.get(key, ()))
    total = sum(counts["findings"] for counts in summary.values())
    output = {
        "ttnn_findings": total,
        "groups": {
            name: {
                **counts,
                "share": round(counts["findings"] / total, 3),
                "direct_inits": dict(names[name]),
            }
            for name, counts in sorted(summary.items())
        },
    }
    with open(sys.argv[3], "w", encoding="utf-8") as out:
        json.dump(output, out, indent=1)
        out.write("\n")
    print(json.dumps(output, indent=1))


if __name__ == "__main__":
    main()
