"""Collect reconfig_repro logs into results/C-reconfig-repro.jsonl and compare the card
with the simulator.

usage: collect_reconfig.py OUT.jsonl
"""

import collections
import json
import sys

RUNS = "/home/user/ttkl-env/runs"
CASES = ["upstream-1", "upstream-2", "upstream-3d", "fixed-2", "fixed-3d"]


def rows(path):
    return [json.loads(x) for x in open(path) if x.startswith("{")]


def main():
    table = {}
    with open(sys.argv[1], "w") as out:
        for target, folder in (("wh", "t3"), ("bh", "t3"), ("card", "t3card")):
            for case in CASES:
                data = rows(f"{RUNS}/{folder}/{target}-{case}.log")
                table[target, case] = data
                for row in data:
                    row["run"] = f"{target}-{case}"
                    row["evidence"] = "E-bh" if target == "card" else "E-sim"
                    out.write(json.dumps(row) + "\n")
    for case in CASES:
        for target in ("wh", "bh", "card"):
            data = table[target, case]
            bad = collections.Counter(
                (
                    r["fp32_dest_acc"],
                    tuple(r["out0_cb16"]["mismatched_per_block"]),
                    tuple(r["out1_cb17"]["mismatched_per_block"]),
                )
                for r in data
                if not r["pass"]
            )
            same0 = sum(
                a["out0_cb16"]["fnv"] == b["out0_cb16"]["fnv"]
                for a, b in zip(data, table["bh", case])
            )
            same1 = sum(
                a["out1_cb17"]["fnv"] == b["out1_cb17"]["fnv"]
                for a, b in zip(data, table["bh", case])
            )
            print(
                f"{case:12} {target:5} "
                f"pass {sum(r['pass'] for r in data)}/{len(data)}  "
                "same words as bh sim: "
                f"cb16 {same0}, cb17 {same1}  "
                f"failures (fp32, bad per block cb16, cb17): {dict(bad)}"
            )


if __name__ == "__main__":
    main()
