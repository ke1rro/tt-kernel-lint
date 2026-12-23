#!/usr/bin/env python3
"""Run the corpus programs on a simulator, one process and one empty JIT cache per
program.

usage: capture.py wh|bh [--suite ttnn|llk]... [--jobs N] [--only NAME]... [--set
       VAR=VALUE]... [--out DIR] [--no-trace]
Results go to DIR (default /home/user/ttkl-env/corpus/ARCH): NAME.log holds the JIT
compile commands, NAME.trace the configuration writes, NAME.cache the ELF files, and
NAME.json the exit status, wall time and peak memory."""

import argparse
import concurrent.futures
import json
import os
import pathlib
import re
import shutil
import subprocess

HERE = pathlib.Path(__file__).resolve().parent
ENV = "/home/user/ttkl-env"
PYTHON = "/home/user/tt-metal/python_env/bin/python3.10"
LLK_BINARY = f"{ENV}/tt-metal/build_Release/test/tt_metal/unit_tests_llk"
LLK_TESTS = f"{ENV}/runs/llk-tests.txt"
SAMPLES_PER_SUITE = 12  # parameterized suites repeat one kernel with other values


def ttnn_cases():
    paths = f"{ENV}/tt-metal/ttnn:{ENV}/tt-metal"
    listing = subprocess.run(
        [PYTHON, str(HERE / "ttnn_cases.py"), "--list"],
        capture_output=True,
        text=True,
        check=True,
        env={
            "PYTHONPATH": paths,
            "TT_METAL_HOME": f"{ENV}/tt-metal",
            "PATH": os.environ["PATH"],
            "HOME": os.environ["HOME"],
            "PYTHONDONTWRITEBYTECODE": "1",
        },
    )
    names = [
        line
        for line in listing.stdout.splitlines()
        if re.fullmatch(r"[a-z0-9_]+", line)
    ]
    settings = [f"PYTHONPATH={paths}", "PYTHONDONTWRITEBYTECODE=1"]
    return {
        f"ttnn-{name}": (settings, [PYTHON, str(HERE / "ttnn_cases.py"), name])
        for name in names
    }


def llk_cases():
    cases, suite, parameters = {}, "", {}
    for line in open(LLK_TESTS, encoding="utf-8"):
        text = line.split("#")[0].rstrip()
        if not text.startswith(" "):
            suite = text
            continue
        test = suite + text.strip()
        if "Quasar" in test or "DISABLED" in test:
            continue
        if "/" in test:
            parameters.setdefault(re.sub(r"/[^/]*$", "", test), []).append(test)
        else:
            cases["llk-" + test.replace(".", "-")] = (
                [],
                [LLK_BINARY, f"--gtest_filter={test}"],
            )
    for prefix, tests in parameters.items():
        step = max(1, len(tests) // SAMPLES_PER_SUITE)
        for test in tests[::step][:SAMPLES_PER_SUITE]:
            cases["llk-" + re.sub(r"[/.]", "-", test)] = (
                [],
                [LLK_BINARY, f"--gtest_filter={test}"],
            )
    return cases


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arch", choices=["wh", "bh"])
    parser.add_argument("--suite", action="append", choices=["ttnn", "llk"])
    parser.add_argument("--jobs", type=int, default=22)
    parser.add_argument("--only", action="append")
    parser.add_argument("--set", action="append", default=[])
    parser.add_argument("--timeout", type=float, default=240)
    parser.add_argument("--out")
    parser.add_argument("--no-trace", action="store_true")
    parser.add_argument("--list", action="store_true")
    options = parser.parse_args()
    out = options.out or f"{ENV}/corpus/{options.arch}"
    cases = {}
    for suite in options.suite or ["ttnn", "llk"]:
        cases.update(ttnn_cases() if suite == "ttnn" else llk_cases())
    if options.only:
        cases = {name: value for name, value in cases.items() if name in options.only}
    if options.list:
        print("\n".join(cases))
        return

    def run(item):
        name, (settings, command) = item
        arguments = [
            "python3",
            str(HERE / "run.py"),
            name,
            options.arch,
            "--timeout",
            str(options.timeout),
            "--out",
            out,
        ]
        if not options.no_trace:
            arguments += ["--trace", "--set", "TTSIM_TRACE_SKIP=GPR"]
        for setting in settings + options.set:
            arguments += ["--set", setting]
        line = subprocess.run(
            [*arguments, "--", *command], capture_output=True, text=True
        ).stdout.strip()
        for firmware in pathlib.Path(out, f"{name}.cache").glob(
            "*/firmware"
        ):  # 100 MB, the same for every program
            shutil.rmtree(firmware)
        return line

    with concurrent.futures.ThreadPoolExecutor(options.jobs) as pool:
        for line in pool.map(run, cases.items()):
            if "exit=0" not in line:
                print(line, flush=True)
    records = [
        json.load(open(f"{out}/{name}.json"))
        for name in cases
        if os.path.exists(f"{out}/{name}.json")
    ]
    print(
        f"{options.arch}: {len(records)} programs, "
        f"{sum(record['exit'] == 0 for record in records)} exited with 0"
    )


if __name__ == "__main__":
    main()
