#!/usr/bin/env python3
"""Compare the answers of tt-contract-check with an oracle on generated kernels.

usage: fuzz.py --executable PATH [--seeds FIRST-LAST] [--configuration ARCH-MACROS]...
               [--budget SECONDS] [--out OUT.json] [--jobs N] [--metal DIR] [--sfpi DIR]

Every seed gives one valid kernel and one with a broken rule for each configuration.
MACROS is on or off for SFPLOADMACRO. The labels come from oracle.py. The classes are
defined in docs/development/production-readiness/FUZZING_AND_ADVERSARIAL_VALIDATION.md.

The exit status is 1 if an answer is wrong, 2 for a usage error, and 0 otherwise.
"""

import argparse
import collections
import concurrent.futures
import json
import os
import shutil
import sys
import tempfile
import time
from pathlib import Path

import device_check
import device_code
import generate
import oracle

import backends  # isort: skip

CONFIGURATIONS = ("wh-off", "bh-off", "wh-on", "bh-on")
PROPERTIES = ("configuration", "windows", "shared-registers")
TIMEOUT = 60
WRONG = ("false negative", "definite false positive", "tool failure", "timeout")
CLASSES = {
    "broken": {
        "violation": "found",
        "possible-violation": "found",
        "conditional": "not decided",
        "undecided": "not decided",
        "incomplete": "unsupported",
        "satisfied": "false negative",
    },
    "holds": {
        "violation": "definite false positive",
        "possible-violation": "false positive",
        "conditional": "proved",
        "undecided": "not decided",
        "incomplete": "unsupported",
        "satisfied": "proved",
    },
}


class Checker:
    """Runs tt-contract-check on kernels of the generator."""

    def __init__(self, executable, metal, sfpi, work):
        self.metal, self.sfpi, self.work = Path(metal).resolve(), sfpi, work
        self.backend = backends.Backend(
            "contract", executable, self.metal, work, timeout=TIMEOUT
        )

    def answer(self, text, configuration, roles=oracle.ROLES):
        """Return the Answer for each role of a kernel."""
        arch, macros = configuration.split("-")
        directory = Path(tempfile.mkdtemp(dir=self.work))
        try:
            log = device_code.write_context(
                arch,
                directory,
                text,
                self.metal,
                self.sfpi,
                macros == "on",
                oracle.FORMATS,
            )
            return {role: self.backend.check(arch, log, role) for role in roles}
        finally:
            shutil.rmtree(directory)


def classify(statements, configuration, answers):
    """Yield (role, property, label, verdict, class) for each judged property.

    "assertions" is only judged if a rule about it is broken, or if the tool reports a
    violation. Such a report in a thread without a broken rule is an "assertion".
    """
    labels = oracle.judge(statements, configuration)
    _, lines = generate.render(statements)
    broken = describe(statements, configuration, lines)
    for role, answer in answers.items():
        if answer.outcome == "failed":
            timeout = answer.error.startswith("timeout")
            yield role, "", "", "", "timeout" if timeout else "tool failure"
            continue
        verdicts = answer.result["properties"]
        for name in PROPERTIES:
            label = labels.label(role, name)
            found = CLASSES.get(label, {}).get(verdicts[name], "unknown")
            if found == "false negative" and reported_elsewhere(answer):
                found = "found by another property"
            elif found.endswith("false positive"):
                others = {entry[3] for entry in broken if entry[0] != role}
                if violated_lines(answer, name) <= others:
                    found = "found in another thread"
            yield role, name, label, verdicts[name], found
        label = labels.label(role, "assertions")
        if label == "broken":
            verdict = verdicts["assertions"]
            yield role, "assertions", label, verdict, CLASSES[label][verdict]
        elif "violation" in verdicts["assertions"]:
            whole = all(labels.label(role, name) == "holds" for name in PROPERTIES)
            if whole:
                yield role, "assertions", label, verdicts["assertions"], "assertion"


def violated_lines(answer, name):
    """Return the kernel lines of the violations of a property."""
    return {
        site["location"]["line"] if isinstance(site["location"], dict) else 0
        for site in answer.result["sites"]
        if site["property"] == name and site["verdict"].startswith("violated")
    }


def reported_elsewhere(answer):
    return any(
        "violation" in verdict for verdict in answer.result["properties"].values()
    )


def kernels(seed, configuration):
    """Yield (kind, statements) for one seed."""
    yield "valid", generate.valid_kernel(seed, configuration)
    broken = generate.broken_kernel(seed, configuration)
    if broken:
        yield f"broken by {broken[0]}", broken[1]


def check(checker, configuration, seed, deadline):
    """Return the records of the kernels of one seed, or None after the deadline."""
    if time.monotonic() > deadline:
        return None
    records = []
    for kind, statements in kernels(seed, configuration):
        text, lines = generate.render(statements)
        answers = checker.answer(text, configuration)
        records.append(
            {
                "seed": seed,
                "configuration": configuration,
                "kind": kind,
                "classes": list(classify(statements, configuration, answers)),
                "rules": describe(statements, configuration, lines),
                "findings": {role: a.findings for role, a in answers.items()},
                "errors": {role: a.error for role, a in answers.items() if a.error},
            }
        )
    return records


def describe(statements, configuration, lines):
    """List the broken rules with their source lines."""
    verdicts = oracle.judge(statements, configuration)
    return [
        [role, name, rule, lines[path], every]
        for (role, name), entries in verdicts.broken.items()
        for (path, rule), every in sorted(entries.items())
    ]


def summarize(records):
    """Count classes by property and broken rule."""
    counts = collections.Counter()
    for record in records:
        for role, name, label, _, found in record["classes"]:
            rules = {r[2] for r in record["rules"] if r[:2] == [role, name]}
            counts[name, role, label, " ".join(sorted(rules)), found] += 1
    return counts


def confirm(checker, record):
    """Drop a tool failure if SFPI GCC rejects the kernel, too."""
    if not record["errors"]:
        return
    kind = "valid" if record["kind"] == "valid" else "broken"
    statements = next(
        kernel
        for name, kernel in kernels(record["seed"], record["configuration"])
        if name.startswith(kind)
    )
    role = next(iter(record["errors"]))
    options = checker.metal, checker.sfpi, checker.work
    if not device_check.compiles(statements, record["configuration"], role, *options):
        record["classes"] = [[role, "", "", "", "invalid input"]]


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("--executable", type=Path, required=True)
    parser.add_argument("--metal", type=Path, default=os.getenv("TTKL_TT_METAL_ROOT"))
    parser.add_argument("--sfpi", type=Path, default=os.getenv("TTKL_SFPI_ROOT"))
    parser.add_argument("--jobs", type=int, default=min(16, os.cpu_count() or 1))
    parser.add_argument("--seeds", default="1-8")
    parser.add_argument("--budget", type=float, default=60.0)
    parser.add_argument("--configuration", action="append", choices=CONFIGURATIONS)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if args.metal is None or args.sfpi is None:
        parser.error(
            "use --metal and --sfpi, or set TTKL_TT_METAL_ROOT, TTKL_SFPI_ROOT"
        )
    first, last = map(int, args.seeds.split("-"))
    deadline = time.monotonic() + args.budget
    with tempfile.TemporaryDirectory() as work:
        checker = Checker(args.executable, args.metal, args.sfpi, work)
        jobs = [
            (configuration, seed)
            for seed in range(first, last + 1)
            for configuration in args.configuration or CONFIGURATIONS
        ]
        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            parts = list(pool.map(lambda job: check(checker, *job, deadline), jobs))
        records = [record for part in parts if part for record in part]
        for record in records:
            confirm(checker, record)
    counts = summarize(records)
    print(f"{len(records)} kernels, {sum(p is None for p in parts)} jobs left out")
    for key, count in sorted(counts.items()):
        print(f"{count:6} {' | '.join(key)}")
    if args.out:
        args.out.write_text(json.dumps(records, indent=1) + "\n")
    return int(any(key[-1] in WRONG for key in counts))


if __name__ == "__main__":
    sys.exit(main())
