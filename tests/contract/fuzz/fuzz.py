#!/usr/bin/env python3
"""Compare the answers of tt-contract-check with an oracle on generated kernels.

usage: fuzz.py --executable PATH [--seeds FIRST-LAST] [--configuration ARCH-MACROS]...
               [--budget SECONDS] [--out OUT.json] [--jobs N] [--metal DIR] [--sfpi DIR]

Every seed gives one valid kernel and one with a broken rule for each configuration.
MACROS is on or off for SFPLOADMACRO. The labels come from oracle.py. The classes are
defined in docs/development/production-readiness/FUZZING_AND_ADVERSARIAL_VALIDATION.md.

With --regressions, the kernels of regressions/cases.json are checked first. An entry
with "open" is a known defect of the tool. One with "limit" is a wrong answer that the
tool keeps for now, with "reason". It is still counted as wrong. "formats" gives buffers
other formats, as [format, tile size] or [format in memory, tile size, format in the
registers]. "wide" selects 32-bit datums in the destination
register. "architectures" limits an entry to "wh" or "bh". "open" and "limit" describe
the answers that they cause in generated kernels, by class and by a broken rule or a
part of a finding, so that a new cause stands out. Remove "open" or "limit" when it is
fixed.

The exit status is 1 if an answer is wrong and does not belong to such an issue, if a
regression kernel has another verdict than its entry says, or if an issue is fixed. It
is 2 for a usage error, 3 if the budget ended before all seeds were checked and nothing
is wrong so far, and 0 otherwise.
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

REGRESSIONS = Path(__file__).resolve().parent / "regressions"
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

    def answer(self, text, configuration, roles=oracle.ROLES, formats=None, wide=False):
        """Return the Answer for each role. `formats` adds to the default ones.

        `wide` selects 32-bit datums in the destination register.
        """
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
                oracle.FORMATS | (formats or {}),
                wide,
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
        (site["location"] or {}).get("line", 0)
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


def cause_of(case):
    """Return the answers that a known defect or limit causes, or None."""
    return case.get("open") or case.get("limit")


def known_issue(record, entry, cases):
    """Return the known issue that explains an entry of record["classes"], or ""."""
    role, name, _, _, found = entry
    rules = {r[2] for r in record["rules"] if r[:2] == [role, name]}
    for case in cases:
        cause = cause_of(case)
        if not cause or (case["role"], case["property"]) != (role, name):
            continue
        if not found.endswith(cause["class"]):
            continue
        findings = record["findings"][role]
        if cause.get("rule") in rules or any(
            cause.get("finding", "\n") in text for text in findings
        ):
            return case["issue"]
    return ""


def summarize(records, cases):
    """Count classes by property, broken rules and open issue."""
    counts = collections.Counter()
    for record in records:
        for entry in record["classes"]:
            role, name, label, _, found = entry
            rules = {r[2] for r in record["rules"] if r[:2] == [role, name]}
            issue = known_issue(record, entry, cases)
            counts[name, role, label, " ".join(sorted(rules)), found, issue] += 1
    return counts


def complaint(case, answer):
    """Return what is wrong with the answer for a regression kernel, or "".

    A kernel that cannot be analyzed is always wrong, because a known defect or limit
    explains a verdict and not a missing one.
    """
    if answer.outcome == "failed":
        return f"cannot be checked: {answer.error.splitlines()[0]}"
    verdict = answer.result["properties"][case["property"]]
    right = verdict in case["expected"]
    if right == (cause_of(case) is None):
        return ""
    reason = "is fixed, change its entry" if right else "has a wrong verdict"
    return f"{reason}: {verdict}"


def check_regressions(checker, pool, cases, configurations):
    """Print the kernels with an unexpected answer and return their number."""

    def run(job):
        case, configuration = job
        text = (REGRESSIONS / f"{case['kernel']}.cpp").read_text()
        role = case["role"]
        formats = {int(buffer): use for buffer, use in case.get("formats", {}).items()}
        wide = case.get("wide", False)
        return complaint(
            case, checker.answer(text, configuration, (role,), formats, wide)[role]
        )

    jobs = [
        (case, name)
        for case in cases
        for name in configurations
        if name.split("-")[0] in case.get("architectures", ("wh", "bh"))
    ]
    unexpected = 0
    for (case, configuration), problem in zip(jobs, pool.map(run, jobs)):
        if problem:
            unexpected += 1
            print(f"{case['issue']} {case['kernel']} {configuration} {problem}")
    return unexpected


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


def add_tool_arguments(parser):
    """Add the options that every program with a Checker needs."""
    parser.add_argument("--executable", type=Path, required=True)
    parser.add_argument("--metal", type=Path, default=os.getenv("TTKL_TT_METAL_ROOT"))
    parser.add_argument("--sfpi", type=Path, default=os.getenv("TTKL_SFPI_ROOT"))
    parser.add_argument("--jobs", type=int, default=min(16, os.cpu_count() or 1))
    parser.add_argument("--out", type=Path)


def add_arguments(parser):
    """Add the options that a campaign on generated kernels needs."""
    add_tool_arguments(parser)
    parser.add_argument("--seeds", default="1-8")
    parser.add_argument("--budget", type=float, default=60.0)
    parser.add_argument("--configuration", action="append", choices=CONFIGURATIONS)


def parse_arguments(parser):
    """Parse the options and check that the trees of the libraries are known."""
    args = parser.parse_args()
    if args.metal is None or args.sfpi is None:
        parser.error("set TTKL_SFPI_ROOT and TTKL_TT_METAL_ROOT, or --sfpi and --metal")
    return args


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    add_arguments(parser)
    parser.add_argument("--regressions", action="store_true")
    args = parse_arguments(parser)
    first, last = map(int, args.seeds.split("-"))
    configurations = args.configuration or CONFIGURATIONS
    cases = json.loads((REGRESSIONS / "cases.json").read_text())
    deadline = time.monotonic() + args.budget
    unexpected = 0
    with tempfile.TemporaryDirectory() as work:
        checker = Checker(args.executable, args.metal, args.sfpi, work)
        jobs = [
            (configuration, seed)
            for seed in range(first, last + 1)
            for configuration in configurations
        ]
        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            if args.regressions:
                unexpected = check_regressions(checker, pool, cases, configurations)
            parts = list(pool.map(lambda job: check(checker, *job, deadline), jobs))
        records = [record for part in parts if part for record in part]
        for record in records:
            confirm(checker, record)
    counts = summarize(records, cases)
    left_out = sum(part is None for part in parts)
    print(f"{len(records)} kernels, {left_out} jobs left out")
    for key, count in sorted(counts.items()):
        print(f"{count:6} {' | '.join(key)}")
    if args.out:
        args.out.write_text(json.dumps(records, indent=1) + "\n")
    wrong = any(key[-2] in WRONG and not key[-1] for key in counts)
    return 1 if wrong or unexpected else 3 if left_out else 0


if __name__ == "__main__":
    sys.exit(main())
