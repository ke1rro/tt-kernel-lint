#!/usr/bin/env python3
"""Run a backend on unpacked corpus contexts, one process for each context.

usage: run_corpus.py MANIFEST OUT.jsonl --backend NAME --executable PATH
                     [--expect REFERENCE] [--exact] [--subset] [--measure PATH]
                     [--arch wh|bh] [--suite NAME] [--metal DIR] [--jobs N]

MANIFEST is written by tests/corpus/unpack.py. Each line of OUT.jsonl holds the identity
of a context, the outcome (see backends.py), the findings, the full result of the
backend and, with --measure, the wall time, CPU time and peak memory of the process. The
summary on the standard output has the time of each stage that the backend reports.

--expect compares with an earlier OUT.jsonl, plain or as .xz, or with a file of
tests/baseline. Contexts that are in only one of the two are differences, unless --arch
or --suite leaves them out. With --subset, contexts that the manifest lacks are no
differences, which suits a corpus that was unpacked with --part or --split. The
comparison covers the outcome, the violated and the undecided checks. With --exact it
covers the full result except its times.

The exit status is 1 if a context differs from the reference, 2 for a usage error, and
0 otherwise. Without --expect it is 1 if the backend failed on a context.
"""

import argparse
import collections
import concurrent.futures
import json
import lzma
import statistics
import sys
import tempfile
from pathlib import Path

import backends

IDENTITY = ("arch", "suite", "kernel", "variant", "role")


def key_of(entry):
    return tuple(entry[name] for name in IDENTITY)


def read_rows(path):
    """Read a result file as a dictionary from context identities to rows."""
    opener = lzma.open if path.suffix == ".xz" else open
    with opener(path, "rt", encoding="utf-8") as stream:
        return {key_of(row): row for row in map(json.loads, stream)}


def comparable(row, exact):
    """Return the part of a row that must not change."""
    kept = {name: row[name] for name in ("outcome", "findings", "undecided")}
    if exact:
        kept["result"] = {k: v for k, v in row["result"].items() if k != "seconds"}
    return kept


def compare(rows, reference, exact):
    """Describe every context whose row differs from the reference."""
    differences = []
    for key in sorted(rows.keys() | reference.keys()):
        name = " ".join(key)
        if key not in rows or key not in reference:
            where = "the reference" if key in reference else "this run"
            differences.append(f"{name}: only in {where}")
            continue
        new, old = comparable(rows[key], exact), comparable(reference[key], exact)
        if new != old:
            changed = [field for field in new if new[field] != old[field]]
            differences.append(
                f"{name}: {old['outcome']} -> {new['outcome']}, "
                f"changed: {', '.join(changed)}"
            )
    return differences


def describe_seconds(seconds):
    seconds = sorted(seconds)
    return {
        "median": statistics.median(seconds),
        "p95": seconds[int(0.95 * (len(seconds) - 1))],
        "max": seconds[-1],
        "sum": round(sum(seconds), 3),
    }


def summarize(rows):
    """Count the outcomes and describe the cost for each architecture and suite."""
    summary = {}
    for group in sorted({(row["arch"], row["suite"]) for row in rows}):
        part = [row for row in rows if (row["arch"], row["suite"]) == group]
        entry = {
            "contexts": len(part),
            "outcomes": dict(collections.Counter(row["outcome"] for row in part)),
            "violated_checks": sum(len(row["findings"]) for row in part),
            "undecided_checks": sum(len(row["undecided"]) for row in part),
        }
        if all(row["cost"] for row in part):
            memory = sorted(row["cost"]["max_rss_kib"] for row in part)
            entry["seconds"] = describe_seconds(row["cost"]["seconds"] for row in part)
            entry["max_rss_kib"] = {
                "median": statistics.median(memory),
                "max": memory[-1],
            }
        stages = [
            row["result"]["seconds"]
            for row in part
            if "seconds" in (row["result"] or {})
        ]
        if stages:
            entry["stages"] = {
                stage: describe_seconds(seconds[stage] for seconds in stages)
                for stage in stages[0]
            }
        summary["-".join(group)] = entry
    return summary


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("manifest", type=Path)
    parser.add_argument("out", type=Path)
    backends.add_arguments(parser)
    parser.add_argument("--expect", type=Path)
    parser.add_argument("--exact", action="store_true")
    parser.add_argument("--subset", action="store_true")
    parser.add_argument("--measure", type=Path, help="the ttkl_measure executable")
    parser.add_argument("--arch", choices=tuple(backends.ARCHITECTURES))
    parser.add_argument("--suite")
    args = parser.parse_args()

    def is_selected(entry):
        return args.arch in (None, entry["arch"]) and args.suite in (
            None,
            entry["suite"],
        )

    entries = list(filter(is_selected, json.loads(args.manifest.read_text())))
    if not entries:
        parser.error("the manifest has no such context")
    with tempfile.TemporaryDirectory() as work:
        backend = backends.open_backend(args, work, args.measure)
        entries = [e for e in entries if e["arch"] in backend.architectures]

        def analyze(entry):
            kernel = f"{entry['kernel']}/{entry['variant']}"
            answer = backend.check(entry["arch"], entry["log"], entry["role"], kernel)
            row = {k: v for k, v in entry.items() if k not in ("log", "programs")}
            return json.loads(json.dumps(row | vars(answer)))

        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            rows = list(pool.map(analyze, entries))
    with args.out.open("w", encoding="utf-8") as out:
        out.writelines(json.dumps(row, sort_keys=True) + "\n" for row in rows)
    print(json.dumps(summarize(rows), indent=1))
    if args.expect is None:
        return 1 if any(row["outcome"] == "failed" for row in rows) else 0
    current = {key_of(row): row for row in rows}
    reference = {
        key: row
        for key, row in read_rows(args.expect).items()
        if is_selected(row) and (key in current or not args.subset)
    }
    differences = compare(current, reference, args.exact)
    print("\n".join(differences))
    print(f"{len(rows)} contexts, {len(differences)} differ from {args.expect}")
    return 1 if differences else 0


if __name__ == "__main__":
    sys.exit(main())
