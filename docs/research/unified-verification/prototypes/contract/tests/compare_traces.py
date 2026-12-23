"""Compare per-step verdicts of the vendored sanitizer and the generated monitor on
identical random traces.

usage: compare_traces.py SANITIZER_BINARY MONITOR_BINARY FIRST_SEED LAST_SEED STEPS
WORKERS
"""

import collections
import concurrent.futures
import json
import re
import subprocess
import sys


def verdicts(binary, first, last, steps):
    text = subprocess.run(
        [binary, str(first), str(last), str(steps)],
        capture_output=True,
        text=True,
        check=True,
    ).stdout
    chunks = re.split(r"(?m)^@", text)[1:]
    return [
        (
            chunk.split("\n", 1)[0].split(" llk::san")[0].strip().split("\u250c")[0],
            "llk::san" in chunk,
        )
        for chunk in chunks
    ]


def compare(job):
    sanitizer, monitor, first, last, steps = job
    left, right = verdicts(sanitizer, first, last, steps), verdicts(
        monitor, first, last, steps
    )
    counts, examples = collections.Counter(), []
    assert len(left) == len(right), (len(left), len(right))
    for (step, reported), (other, predicted) in zip(left, right):
        if step != other:
            raise ValueError(f"the traces differ: {step!r}, {other!r}")
        counts[f"sanitizer={int(reported)} monitor={int(predicted)}"] += 1
        if reported != predicted and len(examples) < 3:
            examples.append([step, reported, predicted])
    return counts, examples


def main():
    sanitizer, monitor = sys.argv[1:3]
    first, last, steps, workers = map(int, sys.argv[3:7])
    width = max(1, (last - first) // workers)
    jobs = [
        (sanitizer, monitor, start, min(start + width, last), steps)
        for start in range(first, last, width)
    ]
    total, examples = collections.Counter(), []
    with concurrent.futures.ThreadPoolExecutor(workers) as pool:
        for counts, found in pool.map(compare, jobs):
            total += counts
            examples += found
    print(
        json.dumps(
            {
                "seeds": last - first,
                "steps_per_seed": steps,
                "verdicts": dict(sorted(total.items())),
                "disagreements": examples[:5],
            },
            indent=1,
        )
    )


main()
