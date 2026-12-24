"""Summarize the reports that the contract monitor posted while the corpus ran.

usage: monitor_corpus.py OUT.json

Reads the traces under corpus/ARCH-monitor. A trace holds the words that each TRISC
posted to its mailbox: four per report and four when the kernel ends. Reports are
resolved to source lines through the ELF file that ran.
"""

import collections
import concurrent.futures
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "simtrace"))
sys.path.insert(0, str(HERE / "device"))
from attribute import read_trace, select_elf, split_runs, symbolize  # noqa: E402
from decode import CLAUSES, EVENTS, UNITS  # noqa: E402

CORPUS = Path("/home/user/ttkl-env/corpus")
ROLES = ("unpack", "math", "pack")
END_OF_KERNEL = 0xFFFFFFFF
WORDS = 4


def posts(records):
    words = [(record["new"], record) for record in records if record["kind"] == "MRK"]
    if len(words) % WORDS:
        raise ValueError("incomplete post")
    for start in range(0, len(words), WORDS):
        yield [word for word, _ in words[start : start + WORDS]], words[start][1]


def describe(tag, expected, actual):
    return {
        "event": EVENTS[tag >> 24],
        "clause": CLAUSES[tag >> 16 & 0xFF],
        "unit": UNITS[tag >> 8 & 0xFF],
        "slot": tag & 0xFF,
        "expected": expected,
        "actual": actual,
    }


def summarize(trace, cache):
    """Return the totals of a program and its distinct reports with their counts."""
    totals, found = collections.Counter(), collections.Counter()
    for thread, entry, records in split_runs(read_trace(trace)):
        pending = []
        for (tag, first, second, third), record in posts(records):
            if tag == END_OF_KERNEL:
                totals["kernels"] += 1
                totals["events"] += first
                totals["undecided"] += second
                totals["reports"] += third
                continue
            pending.append((first, tag, second, third))
        if not pending:
            continue
        elf, _, _ = select_elf(cache, thread, entry, records)
        calls = tuple(sorted({site - 2 - entry + elf.entry for site, *_ in pending}))
        stacks = symbolize(str(elf.path), calls)
        for site, tag, expected, actual in pending:
            frames = stacks[site - 2 - entry + elf.entry]
            places = [
                f"{name.split('(')[0]}@{Path(f).name}:{n}" for name, f, n in frames
            ]
            report = describe(tag, expected, actual)
            report |= {"kernel": elf.path.parts[-4], "role": ROLES[thread]}
            found[json.dumps(report | {"stack": places}, sort_keys=True)] += 1
    return totals, found


def program(path):
    outcome = json.loads(path.read_text())
    trace = path.with_suffix(".trace")
    if outcome["exit"] != 0 or not trace.exists():
        return path.stem, None
    totals, found = summarize(trace, path.with_suffix(".cache"))
    reports = [json.loads(text) | {"count": n} for text, n in found.items()]
    return path.stem, {"totals": totals, "reports": reports}


def main():
    out, jobs = Path(sys.argv[1]), 24
    result = {}
    for target in ("wh", "bh"):
        paths = sorted((CORPUS / f"{target}-monitor").glob("*.json"))
        with concurrent.futures.ProcessPoolExecutor(jobs) as pool:
            programs = dict(pool.map(program, paths))
        ran = {name: entry for name, entry in programs.items() if entry}
        totals = sum(
            (collections.Counter(e["totals"]) for e in ran.values()),
            collections.Counter(),
        )
        reporting = {name: e["reports"] for name, e in ran.items() if e["reports"]}
        result[target] = {
            "programs": len(programs),
            "finished": len(ran),
            "finished_programs": sorted(ran),
            "totals": totals,
            "reporting_programs": len(reporting),
            "reports": reporting,
        }
        print(target, len(programs), len(ran), dict(totals), len(reporting))
    out.write_text(json.dumps(result, indent=1) + "\n")


if __name__ == "__main__":
    main()
