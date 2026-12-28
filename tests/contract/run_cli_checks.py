#!/usr/bin/env python3
"""Check severities, exit statuses and output formats of tt-kernel-lint.

usage: run_cli_checks.py --executable PATH [--metal DIR] [--sfpi DIR]

The exit status is 1 if a check fails, 2 for a usage error, and 0 otherwise.
"""

import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import analyzer
import run_cases

REGRESSIONS = Path(__file__).resolve().parent / "fuzz" / "regressions"
FP32 = "ckernel::ReciprocalDestAcc::FP32, ckernel::ReciprocalApproxMode::"


def other_variant():
    """A reciprocal after the init of another variant that loads the same constants."""
    text = (REGRESSIONS / "equal_constants.cpp").read_text()
    calls = f"recip_tile_init<{FP32}Approximate>(); recip_tile<{FP32}Precise>(0);"
    text = text.replace("trigonometry.h", "recip.h")
    return re.sub(r"expm1_tile_init.*expm1_tile\(0\);", calls, text, flags=re.S)


def error_beside_warning():
    """A copy with a wrong zero flag everywhere and a wrong init on one path only."""
    text = (REGRESSIONS / "zero_flag_same_format.cpp").read_text()
    branch = "if (get_arg_val<uint32_t>(0) == 7) { add_init(0, 1); }\n    copy_tile("
    text = text.replace("copy_tile(", branch)
    return '#include "api/compute/eltwise_binary.h"\n' + text


def kernels():
    cases = run_cases.load_cases("wh")
    return {
        "right": cases["lifecycle/base"][0],
        "error": cases["lifecycle/omit"][0],
        "variant": other_variant(),
        "zero": (REGRESSIONS / "zero_flag_same_format.cpp").read_text(),
        "mixed": error_beside_warning(),
        "broken": "#error broken\n",
    }


# Kernel, options, exit status, texts that the output has, and texts that it lacks.
CHECKS = (
    ("right", (), 0, ["satisfied"], ["error:", "warning:"]),
    ("error", (), 1, ["error: ", "[operation-not-initialized]", "^"], ["warning:"]),
    (
        "error",
        ("--checks=-*",),
        3,
        ["the list of checks hides", ": violation ("],
        ["error: "],
    ),
    ("error", ("--verbose",), 1, ["  in add_tiles ("], []),
    ("variant", (), 3, ["warning: ", "LReg[12], LReg[13], LReg[14]"], ["error: "]),
    ("variant", ("--warnings-as-errors=*",), 1, [",-warnings-as-errors]"], []),
    ("variant", ("--warnings-as-errors=window-*",), 3, ["warning: "], ["error: "]),
    ("zero", (), 3, ["warning: ", "only the sign of -0.0"], ["error: "]),
    (
        "mixed",
        (),
        1,
        [
            "error: ",
            "found on the path where",
            "also a warning here about KeepsZeroSign",
        ],
        ["may be harmless"],
    ),
    ("error", ("--use-color",), 1, ["\x1b["], []),
    ("error", ("--format=sarif", "--checks=-*"), 3, ["findings are hidden"], []),
    ("broken", (), 2, [], ["satisfied"]),
    ("broken", ("--format=json",), 2, ['"verdict":"not-analyzed"', '"error":"'], []),
    ("broken", ("--checks=-*",), 2, [], ["satisfied"]),
    ("broken", ("--format=sarif",), 2, ['"executionSuccessful":false'], []),
    ("right", ("--parse-only", "--print-translation"), 0, ["parsed: 0 errors"], []),
    ("right", ("--checks=typo",), 2, [], ["satisfied"]),
)


def check_reports(run):
    """Yield what is wrong with the structured output for the error."""
    result = json.loads(run("error", "--format=json").stdout)
    site = result["sites"][0]
    if (result["verdict"], site["severity"], site["category"]) != (
        "violation",
        "error",
        "protocol",
    ):
        yield f"json: {result['verdict']} {site['severity']} {site['category']}"
    log = json.loads(run("error", "--format=sarif").stdout)["runs"][0]
    found = {entry["ruleId"] for entry in log["results"]}
    known = {rule["id"] for rule in log["tool"]["driver"]["rules"]}
    if "operation-not-initialized" not in found or not found <= known:
        yield f"sarif: rules {sorted(found)}"
    place = log["results"][0]["locations"][0]["physicalLocation"]
    if (
        log["results"][0]["level"] != "error"
        or "/a%23b/" not in place["artifactLocation"]["uri"]
        or place["region"]["startLine"] < 1
    ):
        yield f"sarif: {place}"
    site = json.loads(run("mixed", "--format=json").stdout)["sites"][0]
    found = {(entry["severity"], entry["everywhere"]) for entry in site["failures"]}
    if (
        site["severity"] != "error"
        or not {("warning", True), ("error", False)} <= found
    ):
        yield f"json: {site['severity']} {found}"
    if run("error").stdout != run("error").stdout:
        yield "text: two runs differ"


# Configuration file, options and exit status for a thread that has only warnings.
CONFIGURATIONS = (
    ("WarningsAsErrors: '*'", (), 1),
    ("WarningsAsErrors: '*'", ("--warnings-as-errors=",), 3),
    ("WarningsAsErrors: '*'", ("--no-config",), 3),
    ("WarningsAsErrors: 'window-*'", (), 3),
    ("Checks: '-*'\nWarningsAsErrors: '*'", (), 3),
    ("Checks: 'typo'", (), 2),
    ("Check: '*'", (), 2),
)


def check_configurations(run, directory):
    """Yield what is wrong when a parent directory has a configuration file."""
    nested = directory / "project" / "nested"
    nested.mkdir(parents=True)
    for text, options, status in CONFIGURATIONS:
        path = nested.parent / ".tt-kernel-lint.yaml"
        path.write_text(text + "\n")
        child = run("variant", *options, cwd=nested)
        is_named = status != 2 or path.name in child.stderr
        if child.returncode != status or not is_named:
            yield f"{text} {options}: status {child.returncode} {child.stderr[-200:]}"
    path.write_text("Checks: '-window-*'\n")
    dump = run("variant", "--dump-config", "--warnings-as-errors=*", cwd=nested).stdout
    path.write_text(dump)
    if "-window-*" not in dump or run("variant", cwd=nested).returncode != 1:
        yield f"--dump-config: {dump}"


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    analyzer.add_arguments(parser)
    parser.add_argument("--sfpi", type=Path, default=os.environ.get("TTKL_SFPI_ROOT"))
    args = parser.parse_args()
    if args.sfpi is None:
        parser.error("use --sfpi or set TTKL_SFPI_ROOT")
    problems = []
    with tempfile.TemporaryDirectory() as directory:
        logs = {
            name: run_cases.write_capture(
                "wh",
                Path(directory) / "a#b" / name,
                text,
                args.metal.resolve(),
                args.sfpi,
            )
            for name, text in kernels().items()
        }

        def run(name, *options, cwd=None):
            command = [
                args.executable.resolve(),
                "--input-log",
                logs[name],
                "--role=math",
            ]
            return subprocess.run(
                [*command, *options], capture_output=True, text=True, cwd=cwd
            )

        for name, options, status, present, absent in CHECKS:
            child = run(name, *options)
            wrong = [text for text in present if text not in child.stdout]
            wrong += [f"not {text}" for text in absent if text in child.stdout]
            if child.returncode != status or wrong:
                call = " ".join((name, *options))
                problems.append(f"{call}: status {child.returncode}, expected {wrong}")
        problems += check_reports(run)
        problems += check_configurations(run, Path(directory))
    print(*problems, f"{len(problems)} problems", sep="\n")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
