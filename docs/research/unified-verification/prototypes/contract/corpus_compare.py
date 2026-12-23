"""Compare static verdicts with the reports of the upstream sanitizer on the corpus
programs it can run.

usage: corpus_compare.py OUT.json STATIC.jsonl...

Only clauses that the sanitizer has are compared: operation identity, operand fields and
snapshots. The sanitizer stops
reporting on a thread at a mismatch of one call, so the comparison is per program,
thread role and field.
"""

import collections
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
CORPUS = Path("/home/user/ttkl-env/corpus")
ROLES = ("unpack", "math", "pack")
CLAUSES = {"field", "snapshot", "seat"}
REPORT = re.compile(r"(?=┌─\[ llk::san \])")
SNAPSHOT = "snapshot"


def sanitizer_reports(text):
    """Return the set of (role, field) that the log reports."""
    found = set()
    for block in REPORT.split(text)[1:]:
        thread = re.search(r"^\S*TR(\d):", block, re.MULTILINE)
        field = re.search(r"Mismatched field.*\n.*└── (\S+)", block)
        role = ROLES[int(thread.group(1))] if thread else "unknown"
        if field:
            found.add((role, field.group(1).rsplit("::", 1)[-1]))
        elif "Operand state changed since init" in block:
            found.add((role, SNAPSHOT))
        else:
            found.add((role, "operation"))
    return found


def static_reports(result):
    """Return the violated and undecided field names of one context."""
    violated, undecided = set(), set()
    for site in result["sites"]:
        names = [entry.split(":", 1) for entry in site["failed"]] or [
            (site["clause"], site["slot"])
        ]
        for clause, slot in names:
            if clause in CLAUSES:
                name = {"snapshot": SNAPSHOT, "seat": "operation"}.get(clause, slot)
                (
                    violated if site["verdict"].startswith("violated-on") else undecided
                ).add(name)
    return violated, undecided


def main():
    out, *paths = sys.argv[1:]
    manifest = json.loads((HERE.parent / "corpus/manifest.json").read_text())
    programs = {
        (e["arch"], e["kernel"], e["variant"], e["role"]): e["programs"]
        for e in manifest
        if e["executed"]
    }
    violated, undecided = collections.defaultdict(set), collections.defaultdict(set)
    analyzed, failed = collections.Counter(), set()
    for path in paths:
        for line in Path(path).read_text().splitlines():
            row = json.loads(line)
            for program in programs.get(
                (row["arch"], row["kernel"], row["variant"], row["role"]), ()
            ):
                key = row["arch"], program
                analyzed[key] += 1
                if "error" in row:
                    failed.add(key)
                    continue
                definite, open_sites = static_reports(row["result"])
                violated[key] |= {(row["role"], name) for name in definite}
                undecided[key] |= {(row["role"], name) for name in open_sites}
    rows, totals = [], collections.defaultdict(collections.Counter)
    for arch in ("wh", "bh"):
        for record in sorted((CORPUS / f"{arch}-sanitizer").glob("*.json")):
            key = arch, record.stem
            text = record.with_suffix(".log").read_text(errors="replace")
            if (
                "error:" in text
                or json.loads(record.read_text())["exit"] != 0
                or not analyzed[key]
            ):
                totals[arch]["not comparable"] += 1
                continue
            dynamic = sanitizer_reports(text)
            both, only_dynamic = dynamic & violated[key], dynamic - violated[key]
            only_static = violated[key] - dynamic
            totals[arch]["programs"] += 1
            totals[arch]["both"] += len(both)
            totals[arch]["sanitizer only, statically undecided"] += len(
                only_dynamic & undecided[key]
            )
            totals[arch]["sanitizer only, statically cleared"] += len(
                only_dynamic - undecided[key]
            )
            totals[arch]["static only"] += len(only_static)
            totals[arch]["programs with an analysis failure"] += key in failed
            if dynamic or only_static:
                rows.append(
                    {
                        "arch": arch,
                        "program": record.stem,
                        "failed": key in failed,
                        **{
                            name: sorted(value)
                            for name, value in (
                                ("both", both),
                                ("sanitizer_only", only_dynamic),
                                ("static_only", only_static),
                                ("undecided", undecided[key]),
                            )
                        },
                    }
                )
    Path(out).write_text(
        json.dumps({"totals": totals, "programs": rows}, indent=1) + "\n"
    )
    print(json.dumps(totals, indent=1))
    for row in rows:
        print(row)


if __name__ == "__main__":
    sys.exit(main())
