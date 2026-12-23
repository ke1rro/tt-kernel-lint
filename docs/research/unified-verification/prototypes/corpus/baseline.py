#!/usr/bin/env python3
"""Run the unmodified tt-init-check over the corpus, one process per context.

usage: baseline.py MANIFEST.json OUT.jsonl [--arch wh] [--jobs N]
Wall time comes from prototypes/corpus/measure.cpp (steady_clock with a sequentially
consistent fence on both sides of each read) and covers the whole process. With --jobs
above 1 the times include contention and only show the order of magnitude."""

import argparse
import collections
import concurrent.futures
import json
import os
import re
import subprocess
import tempfile

ANALYZER = "/home/user/tt-kernel-lint/build/tt-init-check"
MEASURE = "/home/user/ttkl-env/bin/measure"
SETTINGS = {
    "TTKL_SFPI_ROOT": "/home/user/ttkl-env/sfpi-7.90.0/sfpi",
    "PATH": "/usr/bin:/bin",
}
FINDING = re.compile(
    r"^(?P<file>/[^:\n]+):(?P<line>\d+):(?P<column>\d+): "
    r"(?P<confidence>definite|possible) (?P<text>.*)$",
    re.M,
)
ERROR = re.compile(r"^.*\berror: .*$", re.M)


def check(entry):
    kernel = f"{entry['kernel']}/{entry['variant']}"
    with tempfile.TemporaryDirectory() as folder:
        output = os.path.join(folder, "output")
        result = subprocess.run(
            [
                MEASURE,
                output,
                ANALYZER,
                f"--input-log={entry['log']}",
                f"--kernel={kernel}",
                f"--role={entry['role']}",
            ],
            capture_output=True,
            text=True,
            check=True,
            env=SETTINGS,
        )
        text = open(output, encoding="utf-8", errors="replace").read()
    row = {
        key: entry[key]
        for key in ("arch", "kernel", "variant", "role", "source", "executed")
    }
    row.update(
        suite=sorted({name.split("-")[0] for name in entry["programs"]}),
        **json.loads(result.stdout),
    )
    row["findings"] = [match.groupdict() for match in FINDING.finditer(text)]
    row["errors"] = ERROR.findall(text)[:5]
    return row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest")
    parser.add_argument("out")
    parser.add_argument("--arch", default="wh")
    parser.add_argument("--jobs", type=int, default=24)
    options = parser.parse_args()
    entries = [
        entry
        for entry in json.load(open(options.manifest))
        if entry["arch"] == options.arch
    ]
    with concurrent.futures.ThreadPoolExecutor(options.jobs) as pool, open(
        options.out, "w", encoding="utf-8"
    ) as out:
        rows = list(pool.map(check, entries))
        for row in rows:
            out.write(json.dumps(row) + "\n")
    print(
        len(rows),
        "contexts; exits",
        dict(collections.Counter(row["exit"] for row in rows)),
        "findings",
        sum(len(row["findings"]) for row in rows),
    )


if __name__ == "__main__":
    main()
