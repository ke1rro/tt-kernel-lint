#!/usr/bin/env python3
"""Condense A-hook-experiments.json into the counts and grouped rows used by the audit.

Usage: summarize_hook_experiments.py EXPERIMENTS.json OUT.json
"""

import collections
import json
import sys
from pathlib import Path


def parameter_rows(report):
    for arch, sections in report.items():
        for operation, result in sections["parameters"].items():
            for row in result["rows"]:
                for scenario in ("stale_init", "stale_config"):
                    if scenario in row:
                        yield arch, operation, row, scenario, row[scenario]


def grouped(rows):
    """Merge rows that differ only in architecture."""
    merged = collections.OrderedDict()
    for arch, key, value in rows:
        merged.setdefault((key, json.dumps(value)), []).append(arch)
    return [
        {"arch": archs, **dict(key), **json.loads(value)}
        for (key, value), archs in merged.items()
    ]


def main():
    report = json.loads(Path(sys.argv[1]).read_text())
    counts = collections.Counter()
    silent, spurious, consistent = [], [], []
    for arch, operation, row, scenario, outcome in parameter_rows(report):
        for monitor, verdict in (
            ("sanitizer", outcome["verdict"]),
            ("llk_assert", outcome["assert_verdict"]),
        ):
            counts[arch, scenario, monitor, verdict] += 1
        key = (
            ("operation", operation),
            ("scenario", scenario),
            ("parameter", row["parameter"]),
            ("from", row["from"]),
            ("to", row["to"]),
        )
        if outcome["verdict"] == "missed":
            silent.append(
                (
                    arch,
                    key,
                    {
                        "execute_call_names_parameter": row[
                            "execute_call_names_parameter"
                        ],
                        "observable": outcome["observable_state"],
                    },
                )
            )
        if outcome["verdict"] == "spurious":
            spurious.append(
                (
                    arch,
                    key,
                    {
                        "issued_instructions_depend_on_parameter": row[
                            "issued_instructions_depend_on_parameter"
                        ],
                        "sanitizer": outcome["sanitizer"],
                    },
                )
            )
    for arch, sections in report.items():
        for operation, result in sections["parameters"].items():
            for row in result["rows"]:
                if row["consistent_reports"] or row["consistent_asserts"]:
                    consistent.append(
                        (
                            arch,
                            (
                                ("operation", operation),
                                ("parameter", row["parameter"]),
                                ("to", row["to"]),
                            ),
                            {
                                "sanitizer": row["consistent_reports"],
                                "llk_assert": row["consistent_asserts"],
                            },
                        )
                    )
    reconfigure = collections.Counter()
    reconfigure_rows = []
    for arch, sections in report.items():
        for rows in sections["reconfigure"].values():
            for row in rows:
                reconfigure[
                    arch, row["reconfigure"], row["scenario"], row["verdict"]
                ] += 1
                reconfigure_rows.append(
                    (
                        arch,
                        (
                            ("operation", row["operation"]),
                            ("reconfigure", row["reconfigure"]),
                            ("scenario", row["scenario"]),
                            ("to", row["to"]),
                        ),
                        {
                            "verdict": row["verdict"],
                            "sanitizer": row["sanitizer"],
                            "observable": row["observable_state"],
                            "stale": row["stale_state"],
                        },
                    )
                )
    residue = []
    for arch, sections in report.items():
        for rows in sections["residue"].values():
            for row in rows:
                if row["observable_residue"]:
                    residue.append(
                        (
                            arch,
                            (
                                ("before", row["before"]),
                                ("after", row["after"]),
                                ("scenario", row["scenario"]),
                            ),
                            {
                                "observable": row["observable_residue"],
                                "sanitizer": row["sanitizer"],
                            },
                        )
                    )
    summary = {
        "parameter_counts": [
            dict(zip(("arch", "scenario", "monitor", "verdict"), key), count=count)
            for key, count in sorted(counts.items())
        ],
        "missed": grouped(silent),
        "spurious": grouped(spurious),
        "consistent_kernels_reported": grouped(consistent),
        "reconfigure_counts": [
            dict(zip(("arch", "reconfigure", "scenario", "verdict"), key), count=count)
            for key, count in sorted(reconfigure.items())
        ],
        "reconfigure_rows": grouped(reconfigure_rows),
        "residue": grouped(residue),
    }
    Path(sys.argv[2]).write_text(json.dumps(summary, indent=1) + "\n")


if __name__ == "__main__":
    main()
