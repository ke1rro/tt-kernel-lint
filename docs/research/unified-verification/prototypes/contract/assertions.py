#!/usr/bin/env python3
"""Compare static verdicts about LLK_ASSERT with runs that have the assertions enabled.

usage: assertions.py OUT.json EXECUTED.json STATIC_WH.jsonl STATIC_BH.jsonl

EXECUTED.json comes from executed.py and the static results from corpus_eval.py. The
runs come from `../corpus/capture.py ARCH --suite ttnn --no-trace
--out CORPUS/ARCH-assert --set TT_METAL_LLK_ASSERTS=1`. A program counts as stopped by
an assertion if it fails with assertions and not without them.
"""

import collections
import json
import sys
from pathlib import Path

CORPUS = Path("/home/user/ttkl-env/corpus")
ALL_STATES = "violated-on-all-states"


def exit_codes(folder):
    results = map(json.loads, (path.read_text() for path in folder.glob("ttnn-*.json")))
    return {result["name"]: result["exit"] for result in results}


def assertion_verdicts(path):
    contexts = {}
    for line in path.read_text().splitlines():
        row = json.loads(line)
        contexts[row["kernel"], row["variant"], row["role"]] = [
            site["verdict"]
            for site in row.get("result", {}).get("sites", [])
            if site["clause"] == "assertion"
        ]
    return contexts


def compare(architecture, programs, static):
    plain = exit_codes(CORPUS / architecture)
    checked = exit_codes(CORPUS / f"{architecture}-assert")
    finished = {name for name, code in checked.items() if code == 0}
    ran = {
        tuple(context)
        for name, contexts in programs.items()
        if name in finished
        for context in contexts
    }
    sites = collections.Counter(
        verdict for context in ran for verdict in static.get(context, [])
    )
    return {
        "programs": len(checked),
        "finished": len(finished),
        "stopped by an assertion": sorted(
            name for name in checked if checked[name] != 0 and plain[name] == 0
        ),
        "contexts that ran": len(ran),
        "reported assertion sites in contexts that ran": dict(sites),
        "contexts that did not run and violate an assertion on all states": sum(
            context not in ran and ALL_STATES in verdicts
            for context, verdicts in static.items()
        ),
    }


def main():
    output, executed, *static = map(Path, sys.argv[1:])
    programs = json.loads(executed.read_text())
    result = {
        architecture: compare(
            architecture, programs[architecture]["programs"], assertion_verdicts(path)
        )
        for architecture, path in zip(("wh", "bh"), static)
    }
    output.write_text(json.dumps(result, indent=1) + "\n")
    print(output.read_text())


if __name__ == "__main__":
    main()
