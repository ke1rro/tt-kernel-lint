"""Run tt-kernel-lint on one compilation context and normalize its answer.

The outcome of a thread is "violated", "undecided", "incomplete", "conditional",
"satisfied" or "failed". It is "failed" if the tool gave no answer for the context,
whatever the reason. Otherwise it is the semantic verdict of the thread, which does not
depend on the severity of the diagnostics or on the exit status. The undecided checks of
an answer include those that depend on data that the thread receives.
"""

import json
import os
import re
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ARCHITECTURES = {"wh": "wormhole", "bh": "blackhole"}
ROLES = ("unpack", "math", "pack")
OUTCOME_OF_VERDICT = {
    "violation": "violated",
    "possible-violation": "violated",
    "undecided": "undecided",
    "incomplete": "incomplete",
    "conditional": "conditional",
    "satisfied": "satisfied",
}


@dataclass(frozen=True)
class Answer:
    """What the tool said about one thread, and what the run cost."""

    outcome: str
    findings: tuple = ()
    undecided: tuple = ()
    error: str = ""
    result: dict = field(default_factory=dict)
    cost: dict = field(default_factory=dict)


def summarize_error(text, code):
    """Keep the lines that name an error, without directories."""
    lines = [line for line in text.splitlines() if "error:" in line]
    chosen = "\n".join(lines) or text.strip()[-1500:] or f"exit status {code}"
    return re.sub(r"/[^\s:'\"]*/", "", chosen)[:1500]


def describe(site):
    """Name a site without source lines, which differ between library revisions."""
    parts = [site["kind"], site.get("operation"), site["verdict"]]
    if "clause" in site:
        parts.append(f"{site['clause']}:{site['slot']}")
        parts.append(f"expected={site['expected']} actual={site['actual']}")
    return " ".join(part for part in parts if part)


def parse(text, code, kernel):
    """Interpret the JSON object that the tool prints for a context."""
    results = [json.loads(line) for line in text.splitlines() if line.startswith("{")]
    results = [result for result in results if result["verdict"] != "not-analyzed"]
    if kernel:
        results = [r for r in results if f"{r['kernel']}/{r['variant']}" == kernel]
    if len(results) != 1:
        messages = [line for line in text.splitlines() if not line.startswith("{")]
        return Answer("failed", error=summarize_error("\n".join(messages), code))
    sites = results[0]["sites"]
    violated = [s for s in sites if s["verdict"].startswith("violated")]
    undecided = [s for s in sites if s["verdict"] in ("undecided", "depends-on-input")]
    return Answer(
        OUTCOME_OF_VERDICT[results[0]["verdict"]],
        findings=tuple(sorted(map(describe, violated))),
        undecided=tuple(sorted(map(describe, undecided))),
        result=results[0],
    )


class Analyzer:
    """The tt-kernel-lint executable. Safe to use from several threads.

    A check that takes longer than `timeout` seconds fails, except if `measure`, the
    ttkl_measure executable, is set.
    """

    def __init__(self, executable, measure=None, extra=(), timeout=None):
        self.executable = Path(executable).resolve()
        self.measure = measure
        self.extra = list(extra)
        self.timeout = timeout

    def check(self, log, role, kernel=""):
        """Analyze one thread. `kernel` is NAME/VARIANT, needed if the log has more."""
        command = [self.executable, "--input-log", log, "--role", role]
        command += [f"--kernel={kernel}"] if kernel else []
        command += ["--format=json", *self.extra]
        if self.measure is None:
            try:
                child = subprocess.run(
                    command,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    timeout=self.timeout,
                )
            except subprocess.TimeoutExpired:
                return Answer("failed", error=f"timeout after {self.timeout} s")
            return parse(decode(child.stdout), child.returncode, kernel)
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory, "output")
            child = subprocess.run(
                [self.measure, output, *command], check=True, capture_output=True
            )
            cost = json.loads(child.stdout)
            answer = parse(decode(output.read_bytes()), cost.pop("exit"), kernel)
        return Answer(**{**vars(answer), "cost": cost})


def decode(data):
    return data.decode("utf-8", errors="replace")


def add_arguments(parser):
    """Add the options that name the executable and the tree it works on."""
    parser.add_argument("--executable", type=Path, required=True)
    parser.add_argument(
        "--option", action="append", default=[], help="passed on, repeatable"
    )
    parser.add_argument(
        "--metal",
        type=Path,
        default=Path(os.environ.get("TTKL_TT_METAL_ROOT") or ROOT / "tt-metal"),
        help="TT-Metal tree, default $TTKL_TT_METAL_ROOT or the submodule",
    )
    parser.add_argument("--jobs", type=int, default=min(16, os.cpu_count() or 1))


def open_analyzer(args, measure=None):
    """Create the Analyzer that the options of add_arguments name."""
    if not os.access(args.executable, os.X_OK) or not args.executable.is_file():
        print(f"{args.executable}: not an executable file", file=sys.stderr)
        sys.exit(2)
    return Analyzer(args.executable, measure, args.option)
