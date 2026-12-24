#!/usr/bin/env python3
"""Run a backend on labelled kernels and compare its answers with the labels.

usage: run_cases.py --backend NAME --executable PATH [--arch wh|bh]... [--only TEXT]
                    [--out OUT.json] [--keep DIR] [--metal DIR] [--sfpi DIR] [--jobs N]

Each kernel replaces add_compute in a captured compile of tests/fixtures. A label is
"violated" or "ok" for each thread role, and roles without an entry are "ok". An answer
agrees if both or neither are "violated". An "ok" thread that the checker cannot decide
is no difference, but it is counted. A failed analysis always is a difference.

To add a kernel, add an entry to kernels/cases.json:

  "NAME": {"file": "NAME.cpp", "labels": {"math": "violated"}, "evidence": "..."}

"file" is relative to kernels/ and defaults to the add_compute example. "edits" is an
optional list of [old, new] texts, each of which must occur exactly once.
"blackhole_labels" replaces "labels" on Blackhole. Families of generated kernels are
modules in cases/ with LABELS and cases(source).

exceptions.json lists the known differences with a reason. The exit status is 1 if a
difference has no exception or an exception no longer applies, 2 for a usage error, and
0 otherwise.
"""

import argparse
import collections
import concurrent.futures
import importlib
import json
import os
import re
import sys
import tempfile
from pathlib import Path

import backends

HERE = Path(__file__).resolve().parent
EXAMPLE = backends.ROOT / "example_kernel/device/compute/add_compute.cpp"
FIXTURES = {
    arch: backends.ROOT / f"tests/fixtures/{name}_add_compute"
    for arch, name in backends.ARCHITECTURES.items()
}
FAMILIES = ("lifecycle", "windows", "registers")
OUTCOMES = (
    "violated",
    "undecided",
    "incomplete",
    "conditional",
    "satisfied",
    "failed",
)


def complete(labels, name):
    """Return the label of every role."""
    if labels.keys() - set(backends.ROLES) or set(labels.values()) - {"violated", "ok"}:
        raise ValueError(f"{name}: invalid labels {labels}")
    return {role: labels.get(role, "ok") for role in backends.ROLES}


def generated_cases(arch, source):
    for family in FAMILIES:
        module = importlib.import_module(f"cases.{family}")
        labels = module.LABELS
        if arch == "bh":
            labels = labels | getattr(module, "BLACKHOLE_LABELS", {})
        kernels = dict(module.cases(source))
        if labels.keys() - kernels.keys():
            raise ValueError(f"{family}: labels without a kernel")
        for name, text in kernels.items():
            yield f"{family}/{name}", text, labels.get(name, {})


def listed_cases(arch, source):
    directory = HERE / "kernels"
    for name, case in json.loads((directory / "cases.json").read_text()).items():
        text = (directory / case["file"]).read_text() if "file" in case else source
        for old, new in case.get("edits", ()):
            if text.count(old) != 1:
                raise ValueError(f"{name}: {old!r} does not occur exactly once")
            text = text.replace(old, new)
        labels = case["labels"]
        if arch == "bh":
            labels = case.get("blackhole_labels", labels)
        yield f"kernels/{name}", text, labels


def load_cases(arch):
    """Map the name of each kernel to its source and its complete labels."""
    source = EXAMPLE.read_text()
    found = {}
    for load in (generated_cases, listed_cases):
        for name, text, labels in load(arch, source):
            found[name] = text, complete(labels, name)
    return found


def write_capture(arch, directory, text, metal, sfpi):
    """Write the generated files and the JIT log of one kernel. Returns the log."""
    fixture = FIXTURES[arch]
    log = (fixture / "jit.log.in").read_text()
    for placeholder, path in (
        ("@TT_METAL_ROOT@", metal),
        ("@SFPI_ROOT@", sfpi),
        ("@CAPTURE@", directory),
    ):
        log = log.replace(placeholder, str(path))
    lines = [line for line in log.splitlines() if "-DUCK_CHLKC_" in line]
    kernel = Path(re.search(r" -o (\S+)/trisc\d/", lines[0]).group(1))
    pch = Path(re.search(r" -include (\S+)", lines[0]).group(1))
    pch.parent.mkdir(parents=True)
    pch.write_text((metal / "tt_metal/hw/inc/internal/pch.h").read_text())
    for index, role in enumerate(backends.ROLES):
        (kernel / f"trisc{index}").mkdir(parents=True)
        (kernel / f"chlkc_{role}.cpp").write_text(
            f'#define TRISC_{role.upper()}\n#include "defines_generated.h"\n'
            f'void kernel_main();\n#include "{kernel}/add_compute.cpp"\n'
        )
    (kernel / "defines_generated.h").write_text("#pragma once\n#define NOC_MODE 0\n")
    (kernel / "add_compute.cpp").write_text(text)
    descriptors = "chlkc_descriptors.h"
    (kernel / descriptors).write_text((fixture / descriptors).read_text())
    target = directory / "jit.log"
    target.write_text("\n".join(dict.fromkeys(lines)) + "\n")
    return target


def load_exceptions(backend, keys):
    """Map (arch, case, role) to the excused outcome and the reason."""
    found = {}
    for entry in json.loads((HERE / "exceptions.json").read_text()):
        if backend not in entry["backends"]:
            continue
        for arch in entry["archs"]:
            for case in entry["cases"]:
                key = arch, case, entry["role"]
                if key in found:
                    raise ValueError(f"exceptions.json: {key} is listed twice")
                found[key] = entry["outcomes"], entry["reason"]
    return {key: value for key, value in found.items() if key in keys}


def judge(rows, exceptions):
    """Split the differences from the labels into explained and unexplained ones.

    Also returns the exceptions that no longer describe a difference.
    """
    explained, unexplained, used = [], [], set()
    for key, (label, answer) in rows.items():
        agrees = answer.outcome != "failed" and (
            (label == "violated") == (answer.outcome == "violated")
        )
        if agrees:
            continue
        text = f"{' '.join(key)}: label {label}, outcome {answer.outcome}"
        outcomes, reason = exceptions.get(key, ((), ""))
        if answer.outcome in outcomes:
            used.add(key)
            explained.append(f"{text} ({reason})")
        else:
            detail = answer.error or "; ".join(answer.findings) or "no violated check"
            unexplained.append(f"{text}: {detail[-600:]}")
    return explained, unexplained, sorted(exceptions.keys() - used)


def confusion(rows):
    """Count label and outcome pairs for each architecture."""
    counts = collections.Counter(
        (key[0], label, answer.outcome) for key, (label, answer) in rows.items()
    )
    return {
        arch: {
            label: {outcome: counts[arch, label, outcome] for outcome in OUTCOMES}
            for label in ("violated", "ok")
        }
        for arch in sorted({key[0] for key in rows})
    }


def print_matrix(matrix):
    for arch, table in matrix.items():
        print(f"\n{arch}: label by outcome")
        print(" " * 10 + "".join(f"{outcome:>12}" for outcome in OUTCOMES))
        for label, row in table.items():
            print(f"{label:10}" + "".join(f"{row[name]:12}" for name in OUTCOMES))


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    backends.add_arguments(parser)
    parser.add_argument("--sfpi", type=Path, default=os.environ.get("TTKL_SFPI_ROOT"))
    parser.add_argument("--arch", choices=tuple(FIXTURES), action="append")
    parser.add_argument("--only", default="", help="part of FAMILY/NAME")
    parser.add_argument("--out", type=Path)
    parser.add_argument("--keep", type=Path, help="new directory for the captures")
    args = parser.parse_args()
    if args.sfpi is None:
        parser.error("use --sfpi or set TTKL_SFPI_ROOT")
    if args.keep and args.keep.exists():
        parser.error(f"{args.keep} exists")

    with tempfile.TemporaryDirectory() as temporary:
        work = (args.keep or Path(temporary)).resolve()
        work.mkdir(exist_ok=True, parents=True)
        backend = backends.open_backend(args, work)
        archs = [
            arch
            for arch in args.arch or tuple(FIXTURES)
            if arch in backend.architectures
        ]
        jobs = {}
        for arch in archs:
            for name, (text, labels) in load_cases(arch).items():
                if args.only not in name:
                    continue
                log = write_capture(
                    arch, work / arch / name, text, args.metal.resolve(), args.sfpi
                )
                for role, label in labels.items():
                    jobs[arch, name, role] = label, log
        if not jobs:
            parser.error("no case matches")
        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            answers = pool.map(
                lambda item: backend.check(item[0][0], item[1][1], item[0][2]),
                jobs.items(),
            )
            rows = {
                key: (label, answer)
                for (key, (label, _)), answer in zip(jobs.items(), answers)
            }

    exceptions = load_exceptions(args.backend, rows)
    explained, unexplained, stale = judge(rows, exceptions)
    matrix = confusion(rows)
    print_matrix(matrix)
    for title, lines in (
        ("known differences", explained),
        ("UNEXPLAINED DIFFERENCES", unexplained),
        ("EXCEPTIONS THAT NO LONGER APPLY", [" ".join(key) for key in stale]),
    ):
        print(f"\n{len(lines)} {title}", *lines, sep="\n  ")
    if args.out:
        threads = [
            dict(zip(("arch", "case", "role"), key), label=label, outcome=a.outcome)
            | {"findings": a.findings, "undecided_checks": len(a.undecided)}
            for key, (label, a) in rows.items()
        ]
        document = {
            "backend": args.backend,
            "matrix": matrix,
            "known_differences": explained,
            "unexplained_differences": unexplained,
            "threads": threads,
        }
        args.out.write_text(json.dumps(document, indent=1) + "\n")
    return 1 if unexplained or stale else 0


if __name__ == "__main__":
    sys.exit(main())
