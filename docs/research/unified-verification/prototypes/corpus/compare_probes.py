"""Compare logs of docs/probe.py with the outcome table in docs/08-experimental-
results.md.

usage: compare_probes.py OUT.json LOG [LOG ...]
"""

import json
import re
import statistics
import sys

# (definite, possible, incomplete) expected per case, transcribed by hand from docs/08,
# section B.
CLEAN = (0, 0, 0)
EXPECTED = {
    "base math": CLEAN,
    "omit math": (1, 0, 0),
    "wrong math": (1, 0, 0),
    "destructor math": CLEAN,
    "direct math": CLEAN,
    "dialect math": CLEAN,
    "no_wait unpack": CLEAN,
    "no_release pack": (1, 0, 0),
    "indirect math": (0, 0, 1),
    "same math": (0, 2, 0),
    "inverted math": (0, 2, 0),
    "sametrue math": CLEAN,
    "samefalse math": CLEAN,
    "invertedtrue math": (1, 0, 0),
    "invertedfalse math": (1, 0, 0),
    "rowROWmath math": CLEAN,
    "rowCOLmath math": CLEAN,
    "rowROWunpack unpack": CLEAN,
    "rowCOLunpack unpack": CLEAN,
    "rawROWmath math": (1, 0, 0),
    "rawCOLmath math": (1, 0, 0),
    "rawROWunpack unpack": (1, 0, 0),
    "rawCOLunpack unpack": (1, 0, 0),
    "loop1 math": (0, 1, 0),
    "expanded1 math": CLEAN,
    "loop2 math": (0, 1, 0),
    "expanded2 math": (1, 0, 0),
    "ema_clear_previous_output math": (1, 0, 0),
    "ema_tile math": (1, 0, 0),
    "singlemath math": CLEAN,
    "singleunpack unpack": CLEAN,
    "callbackmath math": (2, 0, 0),
    "callbackunpack unpack": (2, 0, 0),
}
# Reported active state, where the table names one.
EXPECTED_ACTIVE = {
    "omit math": ["idle"],
    "wrong math": ["mul"],
    "no_release pack": ["held"],
    "rawROWmath math": ["idle"],
    "rawCOLmath math": ["idle"],
    "rawROWunpack unpack": ["idle"],
    "rawCOLunpack unpack": ["idle"],
    "ema_clear_previous_output math": ["free"],
    "ema_tile math": ["free"],
}
HEADER = re.compile(r"^(\w+) (math|unpack|pack) (-?\d+) ([\d.]+) (\d+) ?(.*)$")


def parse(path):
    cases, current = {}, None
    for line in open(path, errors="replace"):
        match = HEADER.match(line)
        if match and f"{match[1]} {match[2]}" in EXPECTED:
            current = {
                "exit": int(match[3]),
                "seconds": float(match[4]),
                "rss_kib": int(match[5]),
                "messages": [],
            }
            cases[f"{match[1]} {match[2]}"] = current
        if current is not None and re.search(
            r"initializer violation:|incomplete analysis:|\berror:", line
        ):
            current["messages"].append(
                re.sub(r"^.*?/(?=[\w.]+:\d+:\d+: )", "", line.strip())
            )
    return cases


def main():
    runs = [parse(p) for p in sys.argv[2:]]
    report, bad = {}, 0
    for case, want in EXPECTED.items():
        seen = [r.get(case) for r in runs]
        if None in seen:
            report[case] = {"match": False, "reason": "case missing"}
            bad += 1
            continue
        got = []
        for run in seen:
            m = run["messages"]
            got.append(
                tuple(
                    sum(k in x for x in m)
                    for k in (
                        "definite initializer",
                        "possible initializer",
                        "incomplete analysis",
                    )
                )
            )
        active = re.findall(
            r"active: ([^)]*?), rejected", " ".join(seen[0]["messages"])
        )
        ok = all(g == want for g in got) and all(
            r["messages"] == seen[0]["messages"] for r in seen
        )
        if case in EXPECTED_ACTIVE:
            ok = ok and active == EXPECTED_ACTIVE[case]
        bad += not ok
        report[case] = {
            "match": ok,
            "expected_definite_possible_incomplete": want,
            "got": got[0],
            "active": active,
            "exit": seen[0]["exit"],
            "median_seconds": statistics.median(r["seconds"] for r in seen),
            "max_rss_mib": round(max(r["rss_kib"] for r in seen) / 1024, 1),
            "messages": seen[0]["messages"],
        }
    totals = [round(sum(c["seconds"] for c in r.values()), 3) for r in runs]
    errors = sum(
        " error:" in m for r in runs for c in r.values() for m in c["messages"]
    )
    summary = {
        "cases": len(EXPECTED),
        "mismatches": bad,
        "run_total_seconds": totals,
        "compiler_errors": errors,
        "violation_lines_per_run": [
            sum("violation:" in m for c in r.values() for m in c["messages"])
            for r in runs
        ],
    }
    json.dump({"summary": summary, "cases": report}, open(sys.argv[1], "w"), indent=1)
    print(json.dumps(summary, indent=1))
    for case, row in report.items():
        print(
            f"{'ok  ' if row['match'] else 'DIFF'} {case:34} {row.get('got')} "
            f"{row.get('median_seconds')}s {row.get('max_rss_mib')}MiB "
            f"{row.get('active')}"
        )


if __name__ == "__main__":
    main()
