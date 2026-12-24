#!/usr/bin/env python3
"""Record what the tests and checkers of this checkout do, as a baseline.

usage: record.py BUILD_DIR UNPACKED_CORPUS SAMPLE --prototype UVC [--jobs N]

BUILD_DIR is configured with TTKL_BUILD_TESTS=ON and built. UNPACKED_CORPUS and SAMPLE
are output directories of tests/corpus/unpack.py with TTNN contexts. TTKL_SFPI_ROOT and
TTKL_TT_METAL_ROOT must be set. The script writes to its own directory:

  baseline.json                versions, test results, verdict counts, time and memory
  BACKEND-ttnn.jsonl.xz        the answer for each context, for run_corpus.py --expect

The contexts of UNPACKED_CORPUS run N at a time, so their times include contention.
Those of SAMPLE run one at a time.
"""

import argparse
import json
import lzma
import os
import platform
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ElementTree
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
CONTRACT = ROOT / "tests/contract"


def first_line(*command):
    child = subprocess.run(command, capture_output=True, text=True)
    lines = (child.stdout + child.stderr).splitlines()
    return next((line.strip() for line in lines if "ersion" in line), lines[0])


def versions():
    metal, sfpi = os.environ["TTKL_TT_METAL_ROOT"], os.environ["TTKL_SFPI_ROOT"]
    return {
        "tt_kernel_lint": first_line("git", "-C", ROOT, "rev-parse", "HEAD"),
        "tt_metal": first_line("git", "-C", metal, "rev-parse", "HEAD"),
        "sfpi": first_line(f"{sfpi}/compiler/bin/riscv-tt-elf-g++", "--version"),
        "clang": first_line("clang++-20", "--version"),
        "llvm": first_line("llvm-config-20", "--version"),
        "cmake": first_line("cmake", "--version"),
        "ninja": first_line("ninja", "--version"),
        "python": platform.python_version(),
        "system": platform.platform(),
        "hardware_threads": os.cpu_count(),
    }


def ctest(build, directory):
    """Run the registered tests and count the GoogleTest cases in them."""
    report = directory / "junit.xml"
    subprocess.run(
        ["ctest", "--test-dir", build, "--output-junit", report],
        stdout=subprocess.DEVNULL,
    )
    suite = ElementTree.parse(report).getroot()
    result = {
        "registered": {
            test.get("name"): "passed" if test.get("status") == "run" else "failed"
            for test in suite.iter("testcase")
        },
        "googletest": {},
    }
    for path in sorted((build / "tests").glob("tt_kernel_lint_*_tests")) + [
        build / "tests/tt_kernel_lint_tests"
    ]:
        output = directory / f"{path.name}.json"
        subprocess.run(
            [path, f"--gtest_output=json:{output}"], stdout=subprocess.DEVNULL
        )
        cases = [
            case
            for group in json.loads(output.read_text())["testsuites"]
            for case in group["testsuite"]
        ]
        result["googletest"][path.name] = {
            "tests": len(cases),
            "failed": sum("failures" in case for case in cases),
            "skipped": sum(case["result"] == "SKIPPED" for case in cases),
        }
    return result


def run(script, *arguments):
    """Run a script of tests/contract. Returns its exit status and output."""
    child = subprocess.run(
        [sys.executable, CONTRACT / script, *map(str, arguments)],
        stdout=subprocess.PIPE,
        text=True,
    )
    return child.returncode, child.stdout


def store_answers(rows, target):
    """Keep what run_corpus.py compares, without times."""
    lines = []
    for row in map(json.loads, rows.read_text().splitlines()):
        del row["cost"]
        row["result"].pop("seconds", None)
        lines.append(json.dumps(row, sort_keys=True))
    text = "\n".join(sorted(lines)) + "\n"
    target.write_bytes(lzma.compress(text.encode(), preset=9 | lzma.PRESET_EXTREME))


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("build", type=Path)
    parser.add_argument("corpus", type=Path)
    parser.add_argument("sample", type=Path)
    parser.add_argument("--prototype", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=16)
    args = parser.parse_args()
    document = {"versions": versions(), "load_at_start": os.getloadavg()}
    tools = {"init-check": args.build / "tt-init-check", "prototype": args.prototype}
    with tempfile.TemporaryDirectory() as temporary:
        directory = Path(temporary)
        document["tests"] = ctest(args.build.resolve(), directory)
        for name, executable in tools.items():
            backend = ["--backend", name, "--executable", executable]
            measure = ["--measure", args.build / "tests/ttkl_measure"]
            entry = document[name] = {}
            for key, corpus, jobs in (
                ("corpus", args.corpus, args.jobs),
                ("sample", args.sample, 1),
            ):
                rows = directory / f"{name}-{key}.jsonl"
                code, output = run(
                    "run_corpus.py",
                    corpus / "manifest.json",
                    rows,
                    *backend,
                    *measure,
                    *("--suite", "ttnn", "--jobs", jobs),
                )
                if code not in (0, 1):
                    raise SystemExit(f"{name}: run_corpus.py failed")
                entry[key] = {"jobs": jobs} | json.loads(output)
            failed = [
                {k: row[k] for k in ("arch", "kernel", "variant", "role", "error")}
                for row in map(json.loads, open(directory / f"{name}-corpus.jsonl"))
                if row["outcome"] == "failed"
            ]
            entry["failures"] = failed
            store_answers(
                directory / f"{name}-corpus.jsonl", HERE / f"{name}-ttnn.jsonl.xz"
            )
            cases = directory / f"{name}-cases.json"
            code, _ = run("run_cases.py", *backend, "--jobs", args.jobs, "--out", cases)
            labelled = json.loads(cases.read_text())
            entry["labelled_kernels"] = {
                "exit": code,
                "label_by_outcome": labelled["matrix"],
                "known_differences": len(labelled["known_differences"]),
                "unexplained_differences": labelled["unexplained_differences"],
            }
    (HERE / "baseline.json").write_text(json.dumps(document, indent=1) + "\n")
    print(json.dumps(document, indent=1))


if __name__ == "__main__":
    main()
