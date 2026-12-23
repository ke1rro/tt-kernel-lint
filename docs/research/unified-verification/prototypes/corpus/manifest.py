#!/usr/bin/env python3
"""List every TRISC compilation context of the captured corpus.

usage: manifest.py OUT.json
A context is one (architecture, kernel, variant, role). Programs that compile the same
context are listed together; `log` names the first of them, preferring one that
finished."""

import collections
import json
import pathlib
import re
import sys

CORPUS = pathlib.Path("/home/user/ttkl-env/corpus")
ROLES = ("unpack", "math", "pack")
COMPILE = re.compile(
    r"g\+\+ compile cmd: .*-DCOMPILE_FOR_TRISC=(\d)"
    r'.*-DFULL_KERNEL_NAME="([^/"]+)/(\d+)/"'
)
OUTPUT = re.compile(r" -o (\S+)/trisc\d/")
SOURCE = re.compile(r'^#include "(/[^"]+\.(?:cpp|cc|h|hpp))"', re.M)
ENVIRONMENT = (
    "slow dispatch, TT_METAL_DISABLE_SFPLOADMACRO=1, TT-Metal 07fac6de536, SFPI 7.90.0"
)


def source_of(directory):
    wrapper = pathlib.Path(directory, "chlkc_math.cpp")
    found = SOURCE.findall(wrapper.read_text()) if wrapper.exists() else []
    return (
        found[-1].replace("/home/user/ttkl-env/tt-metal/", "")
        if found
        else "generated from a source string"
    )


def contexts(arch):
    table = collections.OrderedDict()
    for record_path in sorted((CORPUS / arch).glob("*.json")):
        record = json.loads(record_path.read_text())
        log = record_path.with_suffix(".log")
        for line in open(log, encoding="utf-8", errors="replace"):
            match = COMPILE.search(line)
            if not match:
                continue
            thread, kernel, variant = match.groups()
            key = (kernel, variant, ROLES[int(thread)])
            entry = table.setdefault(
                key,
                {
                    "arch": arch,
                    "kernel": kernel,
                    "variant": variant,
                    "role": key[2],
                    "source": None,
                    "log": str(log),
                    "executed": False,
                    "programs": [],
                    "produced_by": f"ttsim {arch}, {ENVIRONMENT}",
                },
            )
            if entry["source"] is None:
                entry["source"] = source_of(OUTPUT.search(line).group(1))
            if record["name"] not in entry["programs"]:
                entry["programs"].append(record["name"])
            if record["exit"] == 0 and not entry["executed"]:
                entry["executed"], entry["log"] = True, str(log)
    return list(table.values())


def main():
    entries = contexts("wh") + contexts("bh")
    with open(sys.argv[1], "w", encoding="utf-8") as out:
        out.write("[\n" + ",\n".join(json.dumps(entry) for entry in entries) + "\n]\n")
    for arch in ("wh", "bh"):
        rows = [entry for entry in entries if entry["arch"] == arch]
        runs = [json.loads(path.read_text()) for path in (CORPUS / arch).glob("*.json")]
        for suite in ("ttnn", "llk"):
            part = [
                row
                for row in rows
                if any(name.startswith(suite) for name in row["programs"])
            ]
            programs = [run for run in runs if run["name"].startswith(suite)]
            print(
                f"{arch} {suite}: {len(programs)} programs, "
                f"{sum(run['exit'] == 0 for run in programs)} finished; "
                f"{len(part)} contexts, "
                f"{len({(row['kernel'], row['variant']) for row in part})} variants, "
                f"{len({row['source'] for row in part})} sources, "
                f"{sum(row['executed'] for row in part)} executed"
            )


if __name__ == "__main__":
    main()
