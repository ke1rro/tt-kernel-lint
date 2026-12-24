#!/usr/bin/env python3
"""Confusion matrices of all tools on the labelled kernels.

usage: metrics.py OUT.json JOIN.json REGISTER_JOIN.json...

JOIN.json comes from device/join.py and the others from cases/registers_join.py. The
truth is the label of a thread for JOIN.json, and the observed output for the register
cases. A thread or run counts as detected only if the tool reports a violation. An
undecided check is a miss on a wrong kernel and no false alarm on a right one.
"""

import argparse
import collections
import json
from pathlib import Path

TOOLS = ("static", "monitor", "sanitizer", "checker")
NOT_RUN = ("build failure", "failure")


def summarize(outcomes):
    counts = collections.Counter()
    for is_wrong, verdict in outcomes:
        if verdict in NOT_RUN:
            counts["not run, wrong" if is_wrong else "not run, right"] += 1
        elif verdict == "violated":
            counts["true positive" if is_wrong else "false positive"] += 1
        else:
            counts["false negative" if is_wrong else "true negative"] += 1
            counts["undecided"] += verdict == "undecided"
    found, alarms = counts["true positive"], counts["false positive"]
    missed = counts["false negative"] + counts["not run, wrong"]
    row = dict(sorted(counts.items()))
    row["precision"] = round(found / (found + alarms), 3) if found + alarms else None
    row["recall"] = round(found / (found + missed), 3) if found + missed else None
    row["f1"] = (
        round(2 * found / (2 * found + alarms + missed), 3) if found + missed else None
    )
    return row


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("output", type=Path)
    parser.add_argument("join", type=Path)
    parser.add_argument("registers", type=Path, nargs="+")
    args = parser.parse_args()
    outcomes = collections.defaultdict(list)
    for row in json.loads(args.join.read_text())["rows"]:
        for tool in TOOLS:
            if row[tool] != "unsupported":
                outcomes[f"{row['suite']}/{row['target']}/{tool}"].append(
                    (row["label"] == "violated", row[tool])
                )
    for path in args.registers:
        campaign = json.loads(path.read_text())
        for case in campaign["cases"].values():
            is_wrong = case["observed"] != "ok"
            outcomes[f"registers/{campaign['target']}/static"].append(
                (is_wrong, "violated" if case["static"] == "violated" else "ok")
            )
            outcomes[f"registers/{campaign['target']}/monitor"].append(
                (is_wrong, "violated" if case["monitor"] else "ok")
            )
    summary = {key: summarize(rows) for key, rows in outcomes.items()}
    args.output.write_text(json.dumps(summary, indent=1) + "\n")
    for key, row in summary.items():
        print(f"{key:28} {row}")


if __name__ == "__main__":
    main()
